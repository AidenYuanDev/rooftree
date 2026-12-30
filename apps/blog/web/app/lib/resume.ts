import type { Element, ElementContent, Root } from 'hast'
import { SKIP, visit } from 'unist-util-visit'
import type { Lang } from './schemas'

// What a resume's Markdown has on top of a post's:
//   ### Company - Job | 2024.05 - now    what comes after the last | stands at the right of the line
//   ---                                  a new page in the PDF

const headings = new Set(['h2', 'h3', 'h4'])

export function rehypeResume() {
  return (tree: Root) => {
    visit(tree, 'element', (node: Element) => {
      if (!headings.has(node.tagName)) return
      const last = node.children.at(-1)
      if (last?.type !== 'text') return SKIP
      const at = Math.max(last.value.lastIndexOf('|'), last.value.lastIndexOf('｜'))
      const aside = at < 0 ? '' : last.value.slice(at + 1).trim()
      if (!aside) return SKIP
      const title: ElementContent[] = [...node.children.slice(0, -1), { type: 'text', value: last.value.slice(0, at).trimEnd() }]
      const span = (name: string, children: ElementContent[]): Element => ({
        type: 'element',
        tagName: 'span',
        properties: { className: [name] },
        children,
      })
      // The space is for whoever copies the text or reads the PDF by program
      node.children = [span('resume-title', title), { type: 'text', value: ' ' }, span('resume-aside', [{ type: 'text', value: aside }])]
      return SKIP
    })
  }
}

// The size of a photo on a resume (3:4), twice what the PDF shows
export const photoWidth = 600
export const photoHeight = 800
export const maxPhotoBytes = 300 * 1024

// The middle of the picture, upper part first (a face is rarely at the bottom). Drawn again, which
// drops what the file carried along, like where it was taken
export async function resumePhoto(file: Blob): Promise<Blob> {
  const bitmap = await createImageBitmap(file)
  const scale = Math.min(bitmap.width / photoWidth, bitmap.height / photoHeight)
  const width = photoWidth * scale
  const height = photoHeight * scale
  // Never larger than it is
  const shrink = Math.min(1, scale)
  const canvas = document.createElement('canvas')
  canvas.width = Math.max(1, Math.round(photoWidth * shrink))
  canvas.height = Math.max(1, Math.round(photoHeight * shrink))
  const context = canvas.getContext('2d')
  if (!context) throw new Error('no 2d canvas')
  // JPEG has no transparency: white under it
  context.fillStyle = '#fff'
  context.fillRect(0, 0, canvas.width, canvas.height)
  context.imageSmoothingQuality = 'high'
  context.drawImage(bitmap, (bitmap.width - width) / 2, (bitmap.height - height) / 4, width, height, 0, 0, canvas.width, canvas.height)
  bitmap.close()
  for (const quality of [0.9, 0.75, 0.6]) {
    const blob = await new Promise<Blob | null>((resolve) => canvas.toBlob(resolve, 'image/jpeg', quality))
    if (blob && blob.size <= maxPhotoBytes) return blob
  }
  throw new Error('the canvas made no picture')
}

// Something to start from
export const resumeStarter: Record<Lang, string> = {
  zh: `## 专业技能

- **编程语言**：熟悉……
- **数据库**：熟悉……

## 工作经历

### 公司名称 - 职位 | 2024.05 - 至今

- 做了什么，用了什么方法，结果怎样（最好有数字）

## 项目经历

### 项目名称 - [github.com/you/project](https://github.com/you/project) | 2023.09 - 2024.03

- **简介**：一句话说清楚它是什么
- 你负责的部分和难点

## 教育经历

### 学校 - 专业 - 本科 | 2020.09 - 2024.06
`,
  en: `## Skills

- **Languages**: …
- **Databases**: …

## Experience

### Company - Job title | May 2024 - Present

- What you did, how, and what came of it (numbers help)

## Projects

### Project - [github.com/you/project](https://github.com/you/project) | Sep 2023 - Mar 2024

- **Overview**: what it is, in a sentence
- Your part in it, and what was hard

## Education

### University - Major - Bachelor | Sep 2020 - Jun 2024
`,
}
