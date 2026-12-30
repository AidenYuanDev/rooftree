import { useQueryClient } from '@tanstack/react-query'
import { useCallback, useEffect, useRef, useState } from 'react'
import { publishResumeText, type ResumeDraft, saveResumeText } from './resume-queries'
import type { Lang, ResumeText } from './schemas'

const saveDelay = 1200

export type SaveState = 'saved' | 'waiting' | 'incomplete' | 'failed'

const same = (a: ResumeDraft, b: ResumeDraft) => a.name === b.name && a.headline === b.headline && a.body === b.body
const complete = (draft: ResumeDraft) => draft.name.trim() !== '' && draft.body.trim() !== ''

// A resume's text being written: saved a moment after the last change, one save at a time, each from
// the version the last one made. A save refused (another page saved, a text too long) stops until the
// text changes again
export function useResumeDraft(lang: Lang, initial: ResumeText | undefined) {
  const queryClient = useQueryClient()
  const [draft, setDraft] = useState<ResumeDraft>({
    name: initial?.name ?? '',
    headline: initial?.headline ?? '',
    body: initial?.body ?? '',
  })
  const [state, setState] = useState<SaveState>('saved')
  const [error, setError] = useState<unknown>(null)
  const [publishing, setPublishing] = useState(false)

  const latest = useRef(draft)
  const saved = useRef(draft)
  const version = useRef(initial?.version ?? 0)
  const queue = useRef<Promise<unknown>>(Promise.resolve())
  const timer = useRef<ReturnType<typeof setTimeout> | undefined>(undefined)

  // Resolves once the text as it is now is saved
  const flush = useCallback(() => {
    clearTimeout(timer.current)
    const work = queue.current.then(async () => {
      const sent = latest.current
      if (same(sent, saved.current) || !complete(sent)) return
      try {
        version.current = (await saveResumeText(queryClient, lang, sent, version.current)).version
        saved.current = sent
        setError(null)
        if (same(latest.current, sent)) setState('saved')
      } catch (error) {
        setError(error)
        setState('failed')
        throw error
      }
    })
    queue.current = work.catch(() => {})
    return work
  }, [queryClient, lang])

  const change = useCallback(
    (part: Partial<ResumeDraft>) => {
      const next = { ...latest.current, ...part }
      if (same(next, latest.current)) return
      latest.current = next
      setDraft(next)
      clearTimeout(timer.current)
      if (!complete(next)) return setState('incomplete')
      setState('waiting')
      timer.current = setTimeout(() => void flush().catch(() => {}), saveDelay)
    },
    [flush],
  )

  // Leaving: within the site what is left is saved on the way out, the browser asks before closing
  useEffect(() => {
    const onLeave = (event: BeforeUnloadEvent) => {
      if (!same(latest.current, saved.current)) event.preventDefault()
    }
    window.addEventListener('beforeunload', onLeave)
    return () => {
      window.removeEventListener('beforeunload', onLeave)
      void flush().catch(() => {})
    }
  }, [flush])

  const publish = async () => {
    setPublishing(true)
    try {
      await flush()
      return await publishResumeText(queryClient, lang, version.current)
    } finally {
      setPublishing(false)
    }
  }

  return { draft, change, state, error, publish, publishing, complete: complete(draft) }
}
