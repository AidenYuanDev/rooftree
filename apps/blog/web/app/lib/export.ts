import remarkGfm from 'remark-gfm'
import remarkParse from 'remark-parse'
import { unified } from 'unified'
import { visit } from 'unist-util-visit'
import { paginate } from './resume-pages'
import type { Post } from './schemas'

// A post taken out of the site: its Markdown as a file, or its page printed (to paper, or to a PDF by the
// browser). Loaded when needed

// The site's own addresses ("/uploads/a.webp") in full, for where the file goes. Found by parsing: the
// same text in code stays as it is
export function absoluteLinks(markdown: string, origin: string): string {
  const starts: number[] = []
  visit(unified().use(remarkParse).use(remarkGfm).parse(markdown), (node) => {
    if (node.type !== 'link' && node.type !== 'image' && node.type !== 'definition') return
    const { url, position } = node
    const from = position?.start.offset
    const to = position?.end.offset
    if (!/^\/(?!\/)/.test(url) || from === undefined || to === undefined) return
    // The address comes after the text, which may hold the same words
    const at = markdown.slice(from, to).lastIndexOf(url)
    if (at >= 0) starts.push(from + at)
  })
  return starts.sort((a, b) => b - a).reduce((text, at) => text.slice(0, at) + origin + text.slice(at), markdown)
}

// JSON's strings are YAML's too
const yaml = (value: string | string[]) => JSON.stringify(value)

export function postMarkdown(post: Post, origin: string): string {
  const fields: [string, string | string[] | null][] = [
    ['title', post.title],
    ['summary', post.summary],
    ['author', post.people.length > 0 ? post.people.map((person) => person.displayName) : post.author],
    ['date', post.publishedAt],
    ['updated', post.updatedAt],
    ['tags', post.tags.map((tag) => tag.name)],
    ['lang', post.lang],
    ['cover', post.cover && new URL(post.cover, origin).href],
    ['url', `${origin}/${post.lang}/posts/${post.slug}`],
  ]
  const head = fields.flatMap(([key, value]) => (value?.length ? [`${key}: ${yaml(value)}`] : []))
  return `---\n${head.join('\n')}\n---\n\n${absoluteLinks(post.body, origin).trim()}\n`
}

export function downloadMarkdown(post: Post) {
  const url = URL.createObjectURL(new Blob([postMarkdown(post, location.origin)], { type: 'text/markdown;charset=utf-8' }))
  const link = document.createElement('a')
  link.href = url
  link.download = `${post.slug}.md`
  link.click()
  // Not at once: Safari reads it after the click
  setTimeout(() => URL.revokeObjectURL(url), 60_000)
}

const imageWait = 5000

// What every sheet carries at its top and bottom, if asked for: the title and the site's name, and the
// post's address. The page numbers would need the browser: Firefox has none for a page to place
export interface Running {
  site: string
  url: string
}

function runningLines(title: string, { site, url }: Running): HTMLElement[] {
  const line = (edge: 'top' | 'bottom', ...parts: HTMLElement[]) => {
    const element = document.createElement('div')
    element.dataset.running = edge
    element.append(...parts)
    return element
  }
  const text = (value: string) => Object.assign(document.createElement('span'), { textContent: value })
  return [line('top', text(title), text(site)), line('bottom', Object.assign(document.createElement('a'), { href: url, textContent: url }))]
}

// The browser's print dialog with the post alone (app.css, [data-export]), in the theme the site is in; the
// title is the file name it offers
export function printPost(title: string, running: Running | null) {
  return printAlone('[data-post]', 'post', title, running ? runningLines(title, running) : [])
}

// The same with a resume (resume.css), always as by day
export async function printResume(title: string) {
  // The fonts come in many small files, each asked for when a character of it shows; the editor's
  // preview may never have. Without them the dialog would open on another font
  const sheet = document.querySelector<HTMLElement>('[data-resume]')
  if (sheet) {
    const families = new Set([sheet, ...sheet.querySelectorAll('h1, h2, h3, h4')].map((element) => getComputedStyle(element).fontFamily))
    const loads = [...families].flatMap((family) =>
      [400, 700].map((weight) => document.fonts.load(`${weight} 16px ${family}`, sheet.textContent)),
    )
    // And the painting, if it stands at the top
    const painting = /url\("([^"]+)"\)/.exec(getComputedStyle(sheet.querySelector('header') ?? sheet).backgroundImage)?.[1]
    if (painting)
      loads.push(
        Object.assign(new Image(), { src: painting })
          .decode()
          .then(() => []),
      )
    await Promise.race([Promise.allSettled(loads), new Promise((resolve) => setTimeout(resolve, imageWait))])
    paginate(sheet)
  }
  return printAlone('[data-resume]', 'resume', title, [])
}

async function printAlone(selector: string, kind: 'post' | 'resume', title: string, lines: HTMLElement[]) {
  // Images further down load only when scrolled to
  const images = [...document.querySelectorAll<HTMLImageElement>(`${selector} img`)]
  for (const image of images) image.loading = 'eager'
  await Promise.race([Promise.allSettled(images.map((image) => image.decode())), new Promise((resolve) => setTimeout(resolve, imageWait))])

  const root = document.documentElement
  const pageTitle = document.title
  // No margins of the page: browsers print the address and the date there, and leave them white. The
  // article has its own
  const page = document.createElement('style')
  page.textContent = kind === 'resume' ? '@page { size: A4; margin: 0 }' : '@page { margin: 0 }'
  window.addEventListener(
    'afterprint',
    () => {
      page.remove()
      for (const line of lines) line.remove()
      delete root.dataset.export
      document.title = pageTitle
    },
    { once: true },
  )
  document.head.append(page)
  document.body.append(...lines)
  root.dataset.export = kind
  document.title = title
  window.print()
}
