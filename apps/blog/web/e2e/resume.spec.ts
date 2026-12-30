import { writeFileSync } from 'node:fs'
import { join } from 'node:path'
import { type Browser, expect, type Page, test } from '@playwright/test'
import { loginAsAdmin, settled } from './helpers'

// Resumes (routes/resume.tsx, resume-view.tsx, admin/resumes.tsx): written, published, shown to
// everyone or by link, printed, taken down. EVIDENCE_DIR: where the screenshots and PDFs are kept

test.describe.configure({ mode: 'serial' })

const body = `## 专业技能

- **编程语言**：熟悉 C++20，了解 Python、TypeScript
- **数据库**：熟悉 PostgreSQL 的索引、事务和查询计划

## 工作经历

### 青山软件有限公司 - 服务端工程师 | 2024.05 - 至今

- 设计并实现消息网关，单机承载 12 万长连接，P99 延迟从 80 ms 降到 15 ms
- 把部署从手工改成流水线，发布时间从 40 分钟降到 6 分钟

### 白云网络科技 - 实习生 | 2023.07 - 2023.12

- 维护内部监控面板，补了 60 多个单元测试

## 项目经历

### 小型键值数据库 - [example.com/minikv](https://example.com/minikv) | 2023.01 - 2023.06

- **简介**：基于 LSM 树的单机存储引擎
- 实现了 WAL、布隆过滤器和分层压缩

---

## 教育经历

### 某某大学 - 计算机科学与技术 - 本科 | 2020.09 - 2024.06
`

const evidencePath = (name: string) => process.env.EVIDENCE_DIR && join(process.env.EVIDENCE_DIR, `resume-${name}`)

async function evidence(page: Page, name: string) {
  const path = evidencePath(`${name}.png`)
  if (path) await page.screenshot({ path, fullPage: true })
}

// Headless Chrome has no print dialog: what it would print
async function pdf(page: Page, name: string) {
  await page.evaluate(() => (window.print = () => {}))
  await page.getByRole('button', { name: '存为 PDF' }).click()
  await expect(page.locator('html[data-export=resume]')).toHaveCount(1)
  await page.emulateMedia({ media: 'print' })
  await expect(page.locator('header nav').first()).toBeHidden()
  await expect(page.locator('[data-resume] h1')).toBeVisible()
  const file = await page.pdf({ preferCSSPageSize: true, printBackground: true })
  const path = evidencePath(`${name}.pdf`)
  if (path) writeFileSync(path, file)
  await page.emulateMedia({ media: null })
  await page.evaluate(() => window.dispatchEvent(new Event('afterprint')))
  await expect(page.locator('html[data-export]')).toHaveCount(0)
  // The page objects of the file
  return file.toString('latin1').match(/\/Type\s*\/Page\b(?!s)/g)?.length ?? 0
}

async function newAuthor(browser: Browser, admin: Page) {
  const made = await admin.evaluate(async () => {
    const me = (await (await fetch('/api/auth/me')).json()) as { csrfToken: string }
    const response = await fetch('/api/admin/users', {
      method: 'POST',
      headers: { 'Content-Type': 'application/json', 'X-CSRF-Token': me.csrfToken },
      body: JSON.stringify({
        username: 'linxiao',
        displayName: '林小满',
        email: 'linxiao@example.com',
        password: 'password1234',
        emailVerified: true,
      }),
    })
    return response.status
  })
  expect(made).toBeLessThan(300)
  const page = await (await browser.newContext({ viewport: { width: 1360, height: 900 } })).newPage()
  await page.goto('/zh/login')
  await page.getByLabel('用户名或邮箱').fill('linxiao')
  await page.getByLabel('密码', { exact: true }).fill('password1234')
  await page.getByRole('button', { name: '登录' }).click()
  await expect(page.getByRole('button', { name: '林小满' })).toBeVisible()
  return page
}

let author: Page
let link = ''

test('writes one, with a photo, in either style, and prints it', async ({ page, browser }) => {
  test.slow()
  await loginAsAdmin(page, 'zh')
  author = await newAuthor(browser, page)

  await author.getByRole('button', { name: '林小满' }).click()
  await author.getByRole('menuitem', { name: '简历' }).click()
  await expect(author.getByRole('heading', { level: 1, name: '我的简历' })).toBeVisible()
  await settled(author)
  await author.getByLabel('姓名').fill('林小满')
  await author.getByLabel('一句话介绍').fill('C++ 服务端开发')
  await author.getByRole('button', { name: '从示例开始' }).click()
  await expect(author.locator('.cm-content')).toContainText('公司名称')
  await author.locator('.cm-content').fill(body)
  await expect(author.getByRole('status').filter({ hasText: '草稿已保存' })).toBeVisible()
  await evidence(author, 'editor')

  await author.getByLabel('电话', { exact: true }).fill('138 0000 0000')
  await author.getByLabel('邮箱', { exact: true }).fill('linxiao@example.com')
  await author.getByLabel('邮箱', { exact: true }).blur()
  // A picture drawn here: a real one would be somebody's
  const drawn = await author.evaluate(async () => {
    const canvas = document.createElement('canvas')
    canvas.width = 1200
    canvas.height = 1200
    const context = canvas.getContext('2d')!
    context.fillStyle = '#9db8d6'
    context.fillRect(0, 0, 1200, 1200)
    context.fillStyle = '#f0d4bd'
    context.beginPath()
    context.arc(600, 480, 200, 0, 7)
    context.fill()
    context.fillStyle = '#34495e'
    context.beginPath()
    context.arc(600, 1150, 420, 0, 7)
    context.fill()
    return canvas.toDataURL('image/png').split(',')[1]!
  })
  await author.getByTestId('resume-photo').setInputFiles({ name: 'me.png', mimeType: 'image/png', buffer: Buffer.from(drawn, 'base64') })
  await expect(author.getByRole('img', { name: '照片' })).toBeVisible()

  await author.reload()
  await settled(author)
  await expect(author.getByLabel('姓名')).toHaveValue('林小满')
  await expect(author.getByLabel('电话', { exact: true })).toHaveValue('138 0000 0000')
  await author.getByRole('tab', { name: '预览' }).click()
  const sheet = author.locator('[data-resume]')
  await expect(sheet).toContainText('138 0000 0000')
  await expect(sheet.locator('.resume-photo')).toBeVisible()
  await expect(sheet.locator('.resume-aside').first()).toHaveText('2024.05 - 至今')
  const right = await sheet
    .locator('h3')
    .first()
    .evaluate((heading) => {
      const aside = heading.querySelector('.resume-aside')!
      return heading.getBoundingClientRect().right - aside.getBoundingClientRect().right
    })
  expect(Math.abs(right)).toBeLessThan(1)
  await evidence(author, 'preview-classic')
  // --- starts the second page
  await expect(sheet.locator('.resume-paper')).toHaveCount(2)
  expect(await pdf(author, 'classic')).toBe(2)

  await author.getByRole('button', { name: '现代' }).click()
  await expect(author.locator('[data-resume][data-template=modern]')).toBeVisible()
  await author.emulateMedia({ colorScheme: 'dark' })
  await expect(author.locator('html.dark')).toHaveCount(1)
  // White paper at night too
  await expect(sheet.locator('.resume-paper').first()).toHaveCSS('background-color', 'rgb(255, 255, 255)')
  await author.waitForTimeout(600) // the colours fade over
  await evidence(author, 'preview-modern-dark')
  expect(await pdf(author, 'modern')).toBe(2)
  await author.emulateMedia({ colorScheme: 'light' })

  // Straight from the writing side, where the preview was never shown: the PDF has WenKai all the same
  const face = (selector: string) =>
    sheet
      .locator(selector)
      .first()
      .evaluate((element) => getComputedStyle(element).fontFamily)
  const wenkai = async () => [await face('h2'), await face('p')].map((family) => family.includes('WenKai'))
  // A new resume's font
  await expect(sheet).toHaveAttribute('data-font', 'sans')
  expect(await wenkai()).toEqual([false, false])
  expect(await face('p')).toContain('Noto Sans SC')
  await author.getByRole('button', { name: '文楷 + Geist' }).click()
  await expect(sheet).toHaveAttribute('data-font', 'blog')
  expect(await wenkai()).toEqual([true, true])
  await evidence(author, 'preview-blog')
  await author.getByRole('button', { name: '文楷', exact: true }).click()
  await expect(sheet).toHaveAttribute('data-font', 'kai')
  await author.reload()
  await settled(author)
  await expect(sheet).toHaveAttribute('data-font', 'kai')
  expect(await face('p')).toContain('WenKai')
  await pdf(author, 'modern-kai')
  await author.getByRole('button', { name: '黑体' }).click()
  await expect(sheet).toHaveAttribute('data-font', 'sans')
  expect(await face('h2')).not.toContain('WenKai')
  await author.getByRole('tab', { name: '预览' }).click()
  await evidence(author, 'preview-sans')

  await author.getByRole('button', { name: '博客主题' }).click()
  await expect(author.locator('[data-resume][data-template=blog]')).toBeVisible()
  await evidence(author, 'preview-blog-theme')
  expect(await pdf(author, 'blog-theme')).toBe(2)

  await author.getByRole('switch', { name: '带照片' }).click()
  await expect(sheet.locator('.resume-photo')).toHaveCount(0)
  await pdf(author, 'modern-no-photo')
  await author.getByRole('switch', { name: '带照片' }).click()
  // The draft alone is nobody else's
  expect((await author.request.get('/api/people/linxiao/resume?lang=zh')).status()).toBe(404)
})

test('the PDF turns its pages where the preview does', async () => {
  test.slow()
  const job = (index: number) =>
    `### 第 ${index} 家公司 - 工程师 | 20${index + 10}.01 - 20${index + 11}.01\n\n一段说明，${'写得长一点，要占好几行才行，'.repeat(index % 4)}就这样。\n\n` +
    `- 第一件事，${'细节'.repeat((index * 7) % 40)}\n  - 其中一部分\n  - 另一部分\n- 第二件事\n`
  const long = `## 工作经历\n\n${Array.from({ length: 14 }, (_, index) => job(index + 1)).join('\n')}\n## 技能\n\n| 语言 | 年数 |\n| - | - |\n| C++ | 6 |\n`
  await author.getByRole('tab', { name: '编辑' }).click()
  await author.locator('.cm-content').fill(long)
  await expect(author.getByRole('status').filter({ hasText: '草稿已保存' })).toBeVisible()
  await author.getByRole('tab', { name: '预览' }).click()
  const sheet = author.locator('[data-resume]')
  for (const [template, font] of [
    ['经典', '黑体'],
    ['现代', '文楷'],
    ['博客主题', '文楷 + Geist'],
  ] as const) {
    await author.getByRole('button', { name: template, exact: true }).click()
    await expect(author.getByRole('button', { name: template, exact: true })).toHaveAttribute('aria-pressed', 'true')
    await author.getByRole('button', { name: font, exact: true }).click()
    await expect(author.getByRole('button', { name: font, exact: true })).toHaveAttribute('aria-pressed', 'true')
    await settled(author)
    const papers = await sheet.locator('.resume-paper').count()
    expect(papers).toBeGreaterThan(2)
    expect(await sheet.locator('[data-page-start]').count()).toBe(papers - 1)
    // Nothing of the text is between two sheets
    const between = await sheet.evaluate((article) => {
      const papers = [...article.querySelectorAll('.resume-paper')].map((paper) => paper.getBoundingClientRect())
      return [...article.querySelectorAll('.resume-body :is(h2, h3, p, li > ul > li, table)')].filter((element) => {
        const { top, bottom } = element.getBoundingClientRect()
        return !papers.some((paper) => top >= paper.top + 30 && bottom <= paper.bottom - 30)
      }).length
    })
    expect(between).toBe(0)
    expect(await pdf(author, `long-${template}`)).toBe(papers)
    await evidence(author, `long-${template}`)
  }
  await author.getByRole('tab', { name: '编辑' }).click()
  await author.locator('.cm-content').fill(body)
  await expect(author.getByRole('status').filter({ hasText: '草稿已保存' })).toBeVisible()
})

test('others see what was published, and as much of the contacts as they may', async ({ browser }) => {
  await author.getByRole('button', { name: '发布', exact: true }).click()
  await expect(author.getByText('别人看到的就是最新版')).toBeVisible()
  await author.getByRole('switch', { name: '公开' }).click()
  await author.getByRole('alertdialog').getByRole('button', { name: '公开' }).click()
  await expect(author.getByRole('textbox', { name: '公开' })).toHaveValue(/\/zh\/u\/linxiao\/resume$/)
  await author.getByRole('switch', { name: '分享链接' }).click()
  link = await author.getByRole('textbox', { name: '分享链接' }).inputValue()
  await author.getByRole('combobox', { name: '谁能看到电话' }).click()
  await author.getByRole('option', { name: '链接可见' }).click()
  await author.getByRole('combobox', { name: '谁能看到照片' }).click()
  await author.getByRole('option', { name: '所有人' }).click()
  await expect(author.getByRole('combobox', { name: '谁能看到照片' })).toHaveText('所有人')

  const visitor = await (await browser.newContext()).newPage()
  await visitor.goto('/zh/u/linxiao')
  await settled(visitor)
  await visitor.getByRole('link', { name: '简历' }).click()
  const sheet = visitor.locator('[data-resume]')
  await expect(sheet.getByRole('heading', { level: 1, name: '林小满' })).toBeVisible()
  await expect(sheet.locator('.resume-photo')).toBeVisible()
  await expect(sheet).not.toContainText('138 0000 0000')
  await expect(sheet).not.toContainText('linxiao@example.com')
  await expect(visitor.locator('meta[name=robots]')).toHaveAttribute('content', /noindex/)
  // A4, at 96 pixels an inch
  const paper = (await sheet.locator('.resume-paper').first().boundingBox())!
  expect([Math.round(paper.width), Math.round(paper.height)]).toEqual([794, 1123])
  await evidence(visitor, 'public')

  // The link's page has the phone number too; the server hears of neither the link nor who follows it
  const told: string[] = []
  visitor.on('request', (request) => {
    if (request.url().endsWith('/api/views')) told.push(request.postData() ?? '')
  })
  await visitor.goto(link)
  await expect(sheet).toContainText('138 0000 0000')
  await expect(sheet).not.toContainText('linxiao@example.com')
  await expect.poll(() => told.length).toBeGreaterThan(0)
  expect(told.join()).not.toContain(link.split('/').at(-1))
  await visitor.setViewportSize({ width: 390, height: 844 })
  // The sheet follows the window a frame later
  await expect.poll(() => visitor.evaluate(() => document.documentElement.scrollWidth)).toBeLessThanOrEqual(390)
  await evidence(visitor, 'link-phone')

  // Not in English
  await visitor.goto('/en/u/linxiao/resume')
  await expect(visitor.getByText('This resume has no version in this language.')).toBeVisible()

  // A new link ends the old one
  await author.getByRole('button', { name: '换一个链接' }).click()
  await expect(author.getByRole('textbox', { name: '分享链接' })).not.toHaveValue(link)
  await visitor.goto(link)
  await expect(visitor.getByText('页面不存在')).toBeVisible()
  await visitor.context().close()
})

test('goes back to a version published before', async () => {
  await author.getByRole('tab', { name: '编辑' }).click()
  await author.getByLabel('一句话介绍').fill('改过的介绍')
  await author.getByRole('button', { name: '发布', exact: true }).click()
  await expect(author.getByText('别人看到的就是最新版')).toBeVisible()
  await author.getByRole('button', { name: '发布记录' }).click()
  const versions = author.getByRole('dialog').getByRole('listitem')
  await expect(versions).toHaveCount(2)
  await evidence(author, 'history')
  await versions.last().getByRole('button', { name: '载入编辑器' }).click()
  await expect(author.getByLabel('一句话介绍')).toHaveValue('C++ 服务端开发')
  await expect(author.getByText('有改动还没发布，别人看到的是旧版')).toBeVisible()
})

test('the admin takes one down and puts it back; deleted, nothing is left', async ({ page }) => {
  await loginAsAdmin(page, 'zh')
  await page.goto('/zh/admin/resumes')
  await settled(page)
  await expect(page.getByRole('link', { name: /林小满 \(/ })).toBeVisible()
  await evidence(page, 'admin')
  await page.getByRole('switch', { name: '对外显示' }).click()
  await expect(page.getByRole('switch', { name: '已下架' })).toBeVisible()
  expect((await page.request.get('/api/people/linxiao/resume?lang=zh')).status()).toBe(404)
  await author.reload()
  await expect(author.getByText(/管理员关闭了你的简历功能/)).toBeVisible()
  await page.getByRole('switch', { name: '已下架' }).click()
  await expect(page.getByRole('switch', { name: '对外显示' })).toBeVisible()
  expect((await page.request.get('/api/people/linxiao/resume?lang=zh')).status()).toBe(200)

  await author.reload()
  await settled(author)
  await author.getByRole('button', { name: '删除整份简历' }).click()
  await author.getByRole('alertdialog').getByRole('button', { name: '删除' }).click()
  await expect(author.getByLabel('姓名')).toHaveValue('')
  expect((await page.request.get('/api/people/linxiao/resume?lang=zh')).status()).toBe(404)
  await author.context().close()
})
