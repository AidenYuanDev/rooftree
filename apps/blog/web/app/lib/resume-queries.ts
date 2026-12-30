import { keepPreviousData, type QueryClient, useMutation, useQuery, useQueryClient } from '@tanstack/react-query'
import { api } from './api'
import {
  AdminResumes,
  type Lang,
  Ok,
  Resume,
  ResumeMine,
  ResumeRevision,
  ResumeRevisions,
  type ResumeSettings,
  ResumeText,
} from './schemas'

const mineKey = ['resume', 'mine']

// The account's own. Not asked again by itself: the editor holds what is being written, and a change
// from another page is found when saving (resume_changed)
export function useMyResume() {
  return useQuery({ queryKey: mineKey, queryFn: () => api('/api/resume', ResumeMine), staleTime: Infinity, gcTime: 0 })
}

function storeText(queryClient: QueryClient, text: ResumeText) {
  queryClient.setQueryData<ResumeMine>(
    mineKey,
    (mine) => mine && { ...mine, texts: [...mine.texts.filter((other) => other.lang !== text.lang), text] },
  )
}

export interface ResumeDraft {
  name: string
  headline: string
  body: string
}

export async function saveResumeText(queryClient: QueryClient, lang: Lang, draft: ResumeDraft, version: number) {
  const text = await api(`/api/resume/texts/${lang}`, ResumeText, { method: 'PUT', body: { ...draft, version } })
  storeText(queryClient, text)
  return text
}

export async function publishResumeText(queryClient: QueryClient, lang: Lang, version: number) {
  const text = await api(`/api/resume/texts/${lang}/publish`, ResumeText, { method: 'POST', body: { version } })
  storeText(queryClient, text)
  void queryClient.invalidateQueries({ queryKey: ['resume', 'revisions', lang] })
  return text
}

export type ResumeSettingsInput = Partial<Omit<ResumeSettings, 'link'>> & { link?: boolean }

// What answers with the whole of it. The texts stay the page's: a save may have come between
function useChangeMine<Input>(change: (input: Input) => Promise<ResumeMine>) {
  const queryClient = useQueryClient()
  return useMutation({
    mutationFn: change,
    // One after the other: an earlier answer must not come last
    scope: { id: 'resume' },
    onSuccess: (changed) => queryClient.setQueryData<ResumeMine>(mineKey, (mine) => (mine ? { ...changed, texts: mine.texts } : changed)),
  })
}

export const useSetResumeSettings = () =>
  useChangeMine((input: ResumeSettingsInput) => api('/api/resume', ResumeMine, { method: 'PATCH', body: input }))

export const useRenewResumeLink = () => useChangeMine((_: void) => api('/api/resume/link', ResumeMine, { method: 'POST' }))

export const useSetResumePhoto = () =>
  useChangeMine((picture: Blob | null) => {
    if (!picture) return api('/api/resume/photo', ResumeMine, { method: 'DELETE' })
    const form = new FormData()
    form.append('file', picture, 'photo')
    return api('/api/resume/photo', ResumeMine, { method: 'POST', body: form })
  })

// One language's, or (null) all of it
export function useDeleteResume() {
  const queryClient = useQueryClient()
  return useMutation({
    mutationFn: (lang: Lang | null) => api(lang ? `/api/resume/texts/${lang}` : '/api/resume', Ok, { method: 'DELETE' }),
    onSuccess: () => queryClient.invalidateQueries({ queryKey: ['resume'] }),
  })
}

export function useResumeRevisions(lang: Lang, enabled: boolean) {
  return useQuery({
    queryKey: ['resume', 'revisions', lang],
    queryFn: async () => (await api(`/api/resume/texts/${lang}/revisions`, ResumeRevisions)).revisions,
    enabled,
  })
}

export const fetchResumeRevision = (id: number) => api(`/api/resume/revisions/${id}`, ResumeRevision)

// Someone's: the public one of a user name, or the one of a link
export type ResumeSource = { username: string } | { token: string }

export function useResume(source: ResumeSource, lang: Lang) {
  const path =
    'token' in source
      ? `/api/resume-links/${encodeURIComponent(source.token)}`
      : `/api/people/${encodeURIComponent(source.username)}/resume`
  return useQuery({ queryKey: ['resume', 'shown', path, lang], queryFn: () => api(`${path}?lang=${lang}`, Resume), retry: false })
}

export function useAdminResumes(page: number) {
  return useQuery({
    queryKey: ['admin', 'resumes', page],
    queryFn: () => api(`/api/admin/resumes?page=${page}`, AdminResumes),
    placeholderData: keepPreviousData,
  })
}
