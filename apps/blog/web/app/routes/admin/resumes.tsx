import { useMutation, useQueryClient } from '@tanstack/react-query'
import { useState } from 'react'
import { useTranslation } from 'react-i18next'
import { Link } from 'react-router'
import { toast } from 'sonner'
import { FormError } from '~/components/form'
import { LocalDate } from '~/components/local-date'
import { Button } from '~/components/ui/button'
import { Label } from '~/components/ui/label'
import { Skeleton } from '~/components/ui/skeleton'
import { Switch } from '~/components/ui/switch'
import { errorMessage } from '~/i18n'
import { api } from '~/lib/api'
import { localePath, useLang } from '~/lib/lang'
import { useAdminResumes } from '~/lib/resume-queries'
import { AdminUserDetails } from '~/lib/schemas'

// The public resumes. Taking one down denies the account "resume" (its page has the same switch): read
// first, what else the account may not do stays
function useTakeDown() {
  const queryClient = useQueryClient()
  return useMutation({
    mutationFn: async ({ userId, down }: { userId: number; down: boolean }) => {
      const path = `/api/admin/users/${userId}`
      const { denied } = await api(path, AdminUserDetails)
      const rest = denied.filter((action) => action !== 'resume')
      return api(path, AdminUserDetails, { method: 'PATCH', body: { denied: down ? [...rest, 'resume'] : rest } })
    },
    onSuccess: (user) => {
      queryClient.setQueryData(['admin', 'user', user.id], user)
      return queryClient.invalidateQueries({ queryKey: ['admin', 'resumes'] })
    },
  })
}

export default function AdminResumesPage() {
  const { t, i18n } = useTranslation()
  const lang = useLang()
  const [page, setPage] = useState(1)
  const list = useAdminResumes(page)
  const takeDown = useTakeDown()

  if (list.isPending) return <Skeleton className="h-96 w-full" />
  if (!list.data) return <FormError error={list.error} />
  const { resumes, hasMore } = list.data
  return (
    <div className="grid gap-6">
      <div>
        <h1 className="text-xl font-semibold">{t('admin.resumes')}</h1>
        <p className="text-sm text-muted-foreground">{t('admin.resumesHint')}</p>
      </div>
      {resumes.length === 0 ? (
        <p className="py-10 text-center text-muted-foreground">{t('admin.resumesNone')}</p>
      ) : (
        <ul className="divide-y rounded-2xl border bg-paper backdrop-blur-md">
          {resumes.map((resume) => (
            <li key={resume.userId} className="flex flex-wrap items-center justify-between gap-3 px-4 py-3 text-sm">
              <div>
                {resume.denied ? (
                  <span className="font-medium">{resume.name}</span>
                ) : (
                  <span className="flex flex-wrap gap-x-3">
                    {resume.langs.map((other) => (
                      <Link
                        key={other}
                        to={localePath(other, `/u/${encodeURIComponent(resume.username)}/resume`)}
                        className="font-medium hover:underline"
                      >
                        {resume.name} ({t(`langs.${other}`)})
                      </Link>
                    ))}
                  </span>
                )}
                <p className="text-muted-foreground">
                  <Link to={localePath(lang, `/admin/users/${resume.userId}`)} className="hover:underline">
                    {resume.displayName} @{resume.username}
                  </Link>{' '}
                  · {t('admin.resumesUpdated')} <LocalDate iso={resume.updatedAt} lang={lang} />
                </p>
              </div>
              <div className="flex items-center gap-2">
                <Switch
                  id={`resume-${resume.userId}`}
                  checked={!resume.denied}
                  disabled={takeDown.isPending}
                  onCheckedChange={(shown) =>
                    takeDown.mutate({ userId: resume.userId, down: !shown }, { onError: (error) => toast.error(errorMessage(i18n, error)) })
                  }
                />
                <Label htmlFor={`resume-${resume.userId}`}>{t(resume.denied ? 'admin.resumesDown' : 'admin.resumesShown')}</Label>
              </div>
            </li>
          ))}
        </ul>
      )}
      {(page > 1 || hasMore) && (
        <div className="flex justify-center gap-2">
          <Button size="sm" variant="outline" disabled={page === 1} onClick={() => setPage(page - 1)}>
            ‹
          </Button>
          <Button size="sm" variant="outline" disabled={!hasMore} onClick={() => setPage(page + 1)}>
            ›
          </Button>
        </div>
      )}
    </div>
  )
}
