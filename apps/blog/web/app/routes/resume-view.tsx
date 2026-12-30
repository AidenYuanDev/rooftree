import { PencilIcon, PrinterIcon } from 'lucide-react'
import { useTranslation } from 'react-i18next'
import { Link, useLocation } from 'react-router'
import type { Route } from './+types/resume-view'
import { NotFoundPage } from './not-found'
import { FormError } from '~/components/form'
import { NotInLang } from '~/components/not-in-lang'
import { ResumeSheet } from '~/components/resume/resume-sheet'
import { Button } from '~/components/ui/button'
import { Skeleton } from '~/components/ui/skeleton'
import { ApiError } from '~/lib/api'
import { localePath, switchLang, useLang } from '~/lib/lang'
import { privateMeta } from '~/lib/page'
import { useMe } from '~/lib/queries'
import { useResume } from '~/lib/resume-queries'
import { isLang } from '~/lib/schemas'

// Someone's resume as others see it: the public one (/u/<username>/resume), or the one of a link
// (/r/<token>). Not for search engines

export const meta = ({ params }: Route.MetaArgs) => privateMeta(params.lang, 'resume.title')

export default function ResumeView() {
  const { t } = useTranslation()
  const lang = useLang()
  const { pathname } = useLocation()
  // One module for both addresses: whichever of the two it is
  const [, , kind, key = ''] = pathname.split('/')
  const resume = useResume(kind === 'r' ? { token: key } : { username: decodeURIComponent(key) }, lang)
  const me = useMe().data?.user

  if (resume.isPending) return <Skeleton className="mx-auto h-[60rem] w-full max-w-3xl" />
  if (resume.error instanceof ApiError && resume.error.code === 'not_in_lang') {
    const translations = resume.error.details.translations
    return (
      <NotInLang
        message={t('resume.notInLang')}
        path={switchLang(pathname, lang).slice(lang.length + 1)}
        translations={Array.isArray(translations) ? translations.filter(isLang) : []}
      />
    )
  }
  if (resume.error instanceof ApiError && resume.error.status === 404) return <NotFoundPage />
  if (!resume.data) return <FormError error={resume.error} />

  const shown = resume.data
  const print = () => void import('~/lib/export').then((module) => module.printResume(shown.name))
  return (
    <div className="grid gap-4">
      <div className="mx-auto flex w-full max-w-[210mm] flex-wrap items-center justify-end gap-2">
        {shown.langs
          .filter((other) => other !== lang)
          .map((other) => (
            <Button key={other} asChild size="sm" variant="ghost">
              <Link to={switchLang(pathname, other)} hrefLang={other} lang={other}>
                {t('common.readIn', { lang: t(`langs.${other}`) })}
              </Link>
            </Button>
          ))}
        {me?.username === shown.username && (
          <Button asChild size="sm" variant="outline">
            <Link to={localePath(lang, '/resume')}>
              <PencilIcon />
              {t('resume.edit')}
            </Link>
          </Button>
        )}
        <Button type="button" size="sm" variant="outline" onClick={print}>
          <PrinterIcon />
          {t('resume.pdf')}
        </Button>
      </div>
      <ResumeSheet resume={shown} />
    </div>
  )
}
