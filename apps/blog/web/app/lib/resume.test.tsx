import { render, screen } from '@testing-library/react'
import { ResumeSheet } from '~/components/resume/resume-sheet'
import { reportedPath } from './lang'
import { pageStarts } from './resume-pages'

const sheet = (body: string) =>
  render(
    <ResumeSheet
      resume={{
        lang: 'zh',
        template: 'classic',
        font: 'blog',
        name: '安',
        headline: '',
        body,
        phone: null,
        email: 'a@example.com',
        photo: null,
      }}
    />,
  )

test('what follows the last | of a heading stands at its right', () => {
  sheet('### 某公司 - 工程师 | 2024 - 至今\n\n### [项目](https://example.com) | A | 2023\n\n### 没有时间\n\n### 空的 |')
  const headings = screen.getAllByRole('heading', { level: 3 })
  expect(headings.map((heading) => heading.querySelector('.resume-aside')?.textContent)).toEqual([
    '2024 - 至今',
    '2023',
    undefined,
    undefined,
  ])
  expect(headings[0]).toHaveTextContent('某公司 - 工程师 2024 - 至今')
  expect(headings[1]?.querySelector('.resume-title')).toHaveTextContent('项目 | A')
})

test('links vouch for nobody, pictures and HTML stay out', () => {
  sheet(
    '[站点](https://example.com) [坏的](javascript:alert(1))\n\n![图](https://example.com/spy.png)\n\n<script>alert(1)</script><b>粗</b>',
  )
  expect(screen.getByRole('link', { name: '站点' })).toHaveAttribute('rel', 'nofollow ugc noopener noreferrer')
  expect(document.querySelector('[href^="javascript"]')).toBeNull()
  expect(document.querySelector('article img, article script, article b')).toBeNull()
  expect(screen.getByRole('link', { name: 'a@example.com' })).toHaveAttribute('href', 'mailto:a@example.com')
})

test('a link is not told to the server with the page', () => {
  expect(reportedPath('/zh/r/abcDEF_-123')).toBe('/zh/r')
  expect(reportedPath('/en/u/ann/resume')).toBe('/en/u/ann/resume')
  expect(reportedPath('/zh/posts/r')).toBe('/zh/posts/r')
})

// Blocks one under the other, by their heights
const blocks = (...heights: number[]) => {
  let top = 0
  return heights.map((height) => ({ top, bottom: (top += height) }))
}

test('a sheet starts with what no longer fits on the one before', () => {
  expect(pageStarts(blocks(40, 40, 40, 40, 40), 0, 100)).toEqual([2, 4])
  expect(pageStarts(blocks(40, 60), 0, 100)).toEqual([])
})

test('a heading goes with what follows it, a --- starts a sheet', () => {
  const page = blocks(60, 10, 10, 40, 10)
  expect(
    pageStarts(
      page.map((block, index) => ({ ...block, heading: index === 1 || index === 2 })),
      0,
      100,
    ),
  ).toEqual([1])
  expect(
    pageStarts(
      page.map((block, index) => ({ ...block, forced: index === 1 })),
      0,
      100,
    ),
  ).toEqual([1])
})

test('what is higher than a sheet goes on over the next ones', () => {
  expect(pageStarts(blocks(20, 250, 40, 40), 0, 100)).toEqual([1, 3])
})
