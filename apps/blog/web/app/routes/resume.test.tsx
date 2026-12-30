import { screen, waitFor } from '@testing-library/react'
import userEvent from '@testing-library/user-event'
import { http, HttpResponse } from 'msw'
import { server } from '../../tests/msw'
import { renderPage } from '../../tests/render'
import Resume from './resume'

const me = {
  user: { id: 1, username: 'ann', displayName: 'Ann', role: 'user', emailVerified: true, locale: 'zh', denied: [] as string[] },
  csrfToken: 'csrf',
}
const settings = {
  template: 'classic',
  font: 'blog',
  public: false,
  link: null,
  phone: '123',
  email: '',
  showPhone: 'link',
  showEmail: 'never',
  showPhoto: 'never',
}
const text = {
  lang: 'zh',
  name: '安',
  headline: '',
  body: '正文',
  version: 3,
  updatedAt: '2026-12-30T00:00:00Z',
  publishedAt: null as string | null,
  changed: true,
}

function open({ denied = [] as string[] } = {}) {
  server.use(
    http.get('*/api/auth/me', () => HttpResponse.json({ ...me, user: { ...me.user, denied } })),
    http.get('*/api/resume', () => HttpResponse.json({ settings, texts: [text], photo: null })),
  )
  renderPage('/zh/resume', [{ path: '/:lang/resume', Component: Resume }])
}

test('publishing saves what was just typed first, from the version it knows', async () => {
  const calls: unknown[] = []
  server.use(
    http.put('*/api/resume/texts/zh', async ({ request }) => {
      const body = (await request.json()) as { version: number }
      calls.push(['save', body])
      return HttpResponse.json({ ...text, ...body, version: body.version + 1 })
    }),
    http.post('*/api/resume/texts/zh/publish', async ({ request }) => {
      calls.push(['publish', await request.json()])
      return HttpResponse.json({ ...text, name: '安安', version: 4, publishedAt: '2026-12-30T00:00:00Z', changed: false })
    }),
  )
  open()
  const user = userEvent.setup()
  await user.type(await screen.findByLabelText('姓名'), '安')
  await user.click(screen.getByRole('button', { name: '发布' }))
  expect(await screen.findByText('别人看到的就是最新版')).toBeVisible()
  expect(calls).toEqual([
    ['save', { name: '安安', headline: '', body: '正文', version: 3 }],
    ['publish', { version: 4 }],
  ])
})

test('changed on another page: says so and offers to load it again', async () => {
  server.use(http.put('*/api/resume/texts/zh', () => HttpResponse.json({ error: { code: 'resume_changed' } }, { status: 409 })))
  open()
  const user = userEvent.setup()
  await user.type(await screen.findByLabelText('姓名'), '！')
  expect(await screen.findByRole('button', { name: '重新载入' }, { timeout: 3000 })).toBeVisible()
  await user.click(screen.getByRole('button', { name: '重新载入' }))
  await waitFor(() => expect(screen.getByLabelText('姓名')).toHaveValue('安'))
})

test('public only after a warning', async () => {
  const sent: unknown[] = []
  server.use(
    http.patch('*/api/resume', async ({ request }) => {
      sent.push(await request.json())
      return HttpResponse.json({ settings: { ...settings, public: true }, texts: [text], photo: null })
    }),
  )
  open()
  const user = userEvent.setup()
  await user.click(await screen.findByRole('switch', { name: '公开' }))
  expect(sent).toEqual([])
  await user.click(screen.getByRole('button', { name: '公开' }))
  await waitFor(() => expect(sent).toEqual([{ public: true }]))
  expect(await screen.findByDisplayValue(/\/zh\/u\/ann\/resume$/)).toBeVisible()
})

test('taken down: to read and delete, not to change', async () => {
  open({ denied: ['resume'] })
  expect(await screen.findByText(/管理员关闭了你的简历功能/)).toBeVisible()
  expect(screen.getByLabelText('姓名')).toBeDisabled()
  expect(screen.getByRole('button', { name: '发布' })).toBeDisabled()
  expect(screen.getByRole('button', { name: '删除整份简历' })).toBeEnabled()
})
