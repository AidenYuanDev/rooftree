import { describe, expect, test } from 'vitest'
import { absoluteLinks, postMarkdown } from './export'
import type { Post } from './schemas'

const origin = 'https://blog.example'

describe('absoluteLinks', () => {
  test('completes the site addresses of images, links and definitions', () => {
    expect(absoluteLinks('![a](/uploads/a.webp "/uploads") [b](/zh/about)\n\n[c]\n\n[c]: /zh/c', origin)).toBe(
      `![a](${origin}/uploads/a.webp "/uploads") [b](${origin}/zh/about)\n\n[c]\n\n[c]: ${origin}/zh/c`,
    )
    expect(absoluteLinks('[![a](/uploads/a.webp)](/uploads/a.webp)', origin)).toBe(
      `[![a](${origin}/uploads/a.webp)](${origin}/uploads/a.webp)`,
    )
    expect(absoluteLinks('[/zh](/zh)', origin)).toBe(`[/zh](${origin}/zh)`)
  })

  test('leaves other addresses and code alone', () => {
    const text = '[a](https://x.example/a) [b](//x.example) [c](#c)\n\n`![a](/a)`\n\n```md\n![a](/uploads/a.webp)\n```'
    expect(absoluteLinks(text, origin)).toBe(text)
  })
})

test('postMarkdown puts what the page says about a post before its text', () => {
  const post: Post = {
    id: 1,
    slug: 'hello',
    lang: 'zh',
    fallback: false,
    originalLang: 'zh',
    translations: ['zh'],
    title: '你好: "世界"',
    summary: '',
    body: '正文\n',
    cover: '/uploads/cover.webp',
    author: 'Aiden',
    tags: [{ slug: 'cpp', name: 'C++' }],
    commentsEnabled: true,
    commentCount: 0,
    publishedAt: '2026-10-28T12:56:04Z',
    updatedAt: '2026-11-08T11:58:04Z',
    previous: null,
    next: null,
    people: [],
  }
  expect(postMarkdown(post, origin)).toBe(`---
title: "你好: \\"世界\\""
author: "Aiden"
date: "2026-10-28T12:56:04Z"
updated: "2026-11-08T11:58:04Z"
tags: ["C++"]
lang: "zh"
cover: "${origin}/uploads/cover.webp"
url: "${origin}/zh/posts/hello"
---

正文
`)
})
