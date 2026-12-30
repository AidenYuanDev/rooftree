import { useQueryClient } from '@tanstack/react-query'
import { CodeIcon, CopyIcon, EyeIcon, HistoryIcon, PrinterIcon, RefreshCwIcon, SendIcon, Trash2Icon } from 'lucide-react'
import { useDeferredValue, useRef, useState } from 'react'
import { useTranslation } from 'react-i18next'
import { Link } from 'react-router'
import { toast } from 'sonner'
import type { Route } from './+types/resume'
import { MarkdownField } from '~/components/editor/markdown-field'
import { FormError, FormField } from '~/components/form'
import { LocalDate } from '~/components/local-date'
import { PageHeader } from '~/components/page-header'
import { RequireUser } from '~/components/require-user'
import { ResumeSheet } from '~/components/resume/resume-sheet'
import { Alert, AlertDescription } from '~/components/ui/alert'
import {
  AlertDialog,
  AlertDialogAction,
  AlertDialogCancel,
  AlertDialogContent,
  AlertDialogDescription,
  AlertDialogFooter,
  AlertDialogHeader,
  AlertDialogTitle,
  AlertDialogTrigger,
} from '~/components/ui/alert-dialog'
import { Button } from '~/components/ui/button'
import { Card, CardContent, CardDescription, CardHeader, CardTitle } from '~/components/ui/card'
import { Dialog, DialogContent, DialogDescription, DialogHeader, DialogTitle, DialogTrigger } from '~/components/ui/dialog'
import { Input } from '~/components/ui/input'
import { Label } from '~/components/ui/label'
import { Select, SelectContent, SelectItem, SelectTrigger, SelectValue } from '~/components/ui/select'
import { Skeleton } from '~/components/ui/skeleton'
import { Switch } from '~/components/ui/switch'
import { Tabs, TabsContent, TabsList, TabsTrigger } from '~/components/ui/tabs'
import { errorMessage, fieldErrorMessage } from '~/i18n'
import { ApiError, apiOrigin } from '~/lib/api'
import { copyLink } from '~/lib/drive'
import { localePath, useLang } from '~/lib/lang'
import { privateMeta } from '~/lib/page'
import { resumePhoto, resumeStarter } from '~/lib/resume'
import {
  fetchResumeRevision,
  type ResumeSettingsInput,
  useDeleteResume,
  useMyResume,
  useRenewResumeLink,
  useResumeRevisions,
  useSetResumePhoto,
  useSetResumeSettings,
} from '~/lib/resume-queries'
import {
  type Lang,
  langs,
  type ResumeMine,
  type ResumeShow,
  resumeFonts,
  resumeShows,
  resumeTemplates,
  type ResumeText,
  type User,
} from '~/lib/schemas'
import { useResumeDraft } from '~/lib/use-resume-draft'

// The account's own resume, in the page's language: its text (saved as it is written, seen by others
// once published), who sees what of it, and the PDF

export const meta = ({ params }: Route.MetaArgs) => privateMeta(params.lang, 'resume.mine')

export default function ResumePage() {
  const { t } = useTranslation()
  return (
    <div className="scenery-quiet">
      <PageHeader title={t('resume.mine')} description={t('resume.intro')} className="mb-6" />
      <RequireUser>{(user) => <Mine user={user} />}</RequireUser>
    </div>
  )
}

function Mine({ user }: { user: User }) {
  const { t } = useTranslation()
  const lang = useLang()
  const mine = useMyResume()
  // Another editor on what the server has now: after a conflict, a deletion
  const [round, setRound] = useState(0)

  if (user.emailVerified === false) return <p className="py-16 text-center text-muted-foreground">{t('resume.unverified')}</p>
  if (mine.isPending) return <Skeleton className="h-[40rem] w-full" />
  if (!mine.data) return <FormError error={mine.error} />

  const reload = async () => {
    await mine.refetch()
    setRound((current) => current + 1)
  }
  const denied = !!user.denied?.includes('resume')
  return (
    <div className="grid gap-6">
      {denied && (
        <Alert variant="destructive">
          <AlertDescription>{t('resume.denied')}</AlertDescription>
        </Alert>
      )}
      <Editor
        key={`${lang}-${round}`}
        lang={lang}
        user={user}
        mine={mine.data}
        text={mine.data.texts.find((text) => text.lang === lang)}
        denied={denied}
        onReload={() => void reload()}
      />
    </div>
  )
}

type Viewer = 'owner' | 'link' | 'public'
const viewers: Viewer[] = ['owner', 'link', 'public']
const isShown = (show: ResumeShow, viewer: Viewer) => viewer === 'owner' || show === 'public' || (show === 'link' && viewer === 'link')

function Editor({
  lang,
  user,
  mine,
  text,
  denied,
  onReload,
}: {
  lang: Lang
  user: User
  mine: ResumeMine
  text: ResumeText | undefined
  denied: boolean
  onReload: () => void
}) {
  const { t, i18n } = useTranslation()
  const { settings, photo } = mine
  const editor = useResumeDraft(lang, text)
  const { draft, change } = editor
  const [tab, setTab] = useState('write')
  const [sourceMode, setSourceMode] = useState(false)
  const [viewer, setViewer] = useState<Viewer>('owner')
  const [withPhoto, setWithPhoto] = useState(true)
  const shown = useDeferredValue(draft)

  const fields = editor.error instanceof ApiError ? editor.error.fields : {}
  const conflict = editor.error instanceof ApiError && editor.error.code === 'resume_changed'

  const publish = () =>
    void editor.publish().then(
      () => toast.success(t('resume.published')),
      (error: unknown) => toast.error(errorMessage(i18n, error)),
    )
  // The preview is in the page all along, shown or not: the PDF is made from it
  const print = () => void import('~/lib/export').then((module) => module.printResume(draft.name.trim() || t('resume.title')))

  return (
    <div className="grid items-start gap-6 lg:grid-cols-[minmax(0,1fr)_20rem]">
      <Tabs value={tab} onValueChange={setTab} className="min-w-0 gap-4">
        <div className="flex flex-wrap items-center gap-2">
          <TabsList>
            <TabsTrigger value="write">{t('resume.write')}</TabsTrigger>
            <TabsTrigger value="preview">{t('resume.preview')}</TabsTrigger>
          </TabsList>
          <span className="text-sm text-muted-foreground">{t('resume.editing', { lang: t(`langs.${lang}`) })}</span>
          {langs
            .filter((other) => other !== lang)
            .map((other) => (
              <Button key={other} asChild size="sm" variant="ghost">
                <Link to={localePath(other, '/resume')}>{t('resume.switchTo', { lang: t(`langs.${other}`) })}</Link>
              </Button>
            ))}
          <div className="ml-auto flex flex-wrap items-center gap-2">
            <span role="status" className="text-xs text-muted-foreground">
              {t(`resume.state.${editor.state}`)}
            </span>
            <Button type="button" size="sm" variant="outline" disabled={!draft.body.trim()} onClick={print}>
              <PrinterIcon />
              {t('resume.pdf')}
            </Button>
            <Button
              type="button"
              size="sm"
              disabled={denied || !editor.complete || editor.publishing || (editor.state === 'saved' && !text?.changed)}
              onClick={publish}
            >
              <SendIcon />
              {t('resume.publish')}
            </Button>
          </div>
        </div>
        <p className="text-xs text-muted-foreground">
          {!text?.publishedAt
            ? t('resume.neverPublished')
            : text.changed || editor.state !== 'saved'
              ? t('resume.changed')
              : t('resume.upToDate')}
        </p>
        {conflict ? (
          <Alert variant="destructive">
            <AlertDescription className="flex flex-wrap items-center gap-3">
              {errorMessage(i18n, editor.error)}
              <Button type="button" size="sm" variant="outline" onClick={onReload}>
                <RefreshCwIcon />
                {t('resume.reload')}
              </Button>
            </AlertDescription>
          </Alert>
        ) : (
          <FormError error={editor.error} />
        )}

        <TabsContent value="write" className="grid gap-4 rounded-2xl border bg-paper p-4 backdrop-blur-md md:p-6">
          <div className="grid items-start gap-4 sm:grid-cols-[1fr_2fr]">
            <FormField label={t('resume.name')} error={fields.name}>
              {(id, describedBy) => (
                <Input
                  id={id}
                  aria-describedby={describedBy}
                  maxLength={80}
                  autoComplete="name"
                  disabled={denied}
                  value={draft.name}
                  onChange={(event) => change({ name: event.target.value })}
                />
              )}
            </FormField>
            <FormField label={t('resume.headline')} hint={t('resume.headlineHint')} error={fields.headline}>
              {(id, describedBy) => (
                <Input
                  id={id}
                  aria-describedby={describedBy}
                  maxLength={160}
                  disabled={denied}
                  value={draft.headline}
                  onChange={(event) => change({ headline: event.target.value })}
                />
              )}
            </FormField>
          </div>
          <div className="grid gap-1.5">
            <div className="flex flex-wrap items-center gap-2">
              <span className="text-sm font-medium">{t('resume.body')}</span>
              {!draft.body.trim() && !denied && (
                <Button type="button" size="xs" variant="outline" onClick={() => change({ body: resumeStarter[lang] })}>
                  {t('resume.starter')}
                </Button>
              )}
              <Button
                type="button"
                size="xs"
                variant="ghost"
                className="ml-auto"
                aria-pressed={sourceMode}
                title="Ctrl+/"
                onClick={() => setSourceMode((current) => !current)}
              >
                {sourceMode ? <EyeIcon /> : <CodeIcon />}
                {t(sourceMode ? 'resume.live' : 'resume.source')}
              </Button>
            </div>
            <MarkdownField
              value={draft.body}
              onChange={(body) => change({ body })}
              label={t('resume.body')}
              placeholder={t('resume.placeholder')}
              lang={lang}
              sourceMode={sourceMode}
              onToggleSource={() => setSourceMode((current) => !current)}
              invalid={!!fields.body}
            />
            {fields.body && (
              <p role="alert" className="text-xs text-destructive">
                {fieldErrorMessage(i18n, fields.body)}
              </p>
            )}
            <p className="text-xs text-muted-foreground">{t('resume.bodyHint')}</p>
          </div>
        </TabsContent>

        <TabsContent value="preview" forceMount className="grid gap-4 data-[state=inactive]:hidden">
          <div className="flex flex-wrap items-center gap-x-4 gap-y-2">
            <Select value={viewer} onValueChange={(value) => setViewer(value as Viewer)}>
              <SelectTrigger size="sm" aria-label={t('resume.viewAs')}>
                <SelectValue />
              </SelectTrigger>
              <SelectContent>
                {viewers.map((value) => (
                  <SelectItem key={value} value={value}>
                    {t(`resume.viewer.${value}`)}
                  </SelectItem>
                ))}
              </SelectContent>
            </Select>
            {photo && isShown(settings.showPhoto, viewer) && (
              <span className="flex items-center gap-2">
                <Switch id="resume-with-photo" checked={withPhoto} onCheckedChange={setWithPhoto} />
                <Label htmlFor="resume-with-photo">{t('resume.withPhoto')}</Label>
              </span>
            )}
            <span className="text-xs text-muted-foreground">{t('resume.pdfHint')}</span>
          </div>
          <ResumeSheet
            resume={{
              lang,
              template: settings.template,
              font: settings.font,
              ...shown,
              phone: isShown(settings.showPhone, viewer) ? settings.phone : null,
              email: isShown(settings.showEmail, viewer) ? settings.email : null,
              photo: withPhoto && isShown(settings.showPhoto, viewer) ? photo : null,
            }}
          />
        </TabsContent>
      </Tabs>

      <div className="grid gap-4">
        <Sharing user={user} mine={mine} disabled={denied} />
        <Contacts mine={mine} disabled={denied} />
        <Style mine={mine} disabled={denied} />
        <Card>
          <CardContent className="flex flex-wrap gap-2">
            <History lang={lang} disabled={denied} onRestore={change} />
            <Deletion lang={lang} text={text} onDeleted={onReload} />
          </CardContent>
        </Card>
      </div>
    </div>
  )
}

function useSettings() {
  const { i18n } = useTranslation()
  const save = useSetResumeSettings()
  const set = (input: ResumeSettingsInput) =>
    save.mutate(input, {
      onError: (error) => {
        const field = error instanceof ApiError ? Object.values(error.fields)[0] : undefined
        toast.error(field ? fieldErrorMessage(i18n, field) : errorMessage(i18n, error))
      },
    })
  return { set, pending: save.isPending }
}

function CopyField({ label, url }: { label: string; url: string }) {
  const { t } = useTranslation()
  return (
    <div className="flex gap-1">
      <Input readOnly value={url} aria-label={label} className="text-xs" onFocus={(event) => event.target.select()} />
      <Button
        type="button"
        size="icon-sm"
        variant="outline"
        aria-label={`${t('resume.copy')}: ${label}`}
        onClick={() => void copyLink(url, t('resume.copied'))}
      >
        <CopyIcon />
      </Button>
    </div>
  )
}

function Sharing({ user, mine, disabled }: { user: User; mine: ResumeMine; disabled: boolean }) {
  const { t, i18n } = useTranslation()
  const lang = useLang()
  const { settings } = mine
  const { set, pending } = useSettings()
  const renew = useRenewResumeLink()
  const [asking, setAsking] = useState(false)
  const url = (path: string) => `${window.location.origin}${localePath(lang, path)}`
  return (
    <Card>
      <CardHeader>
        <CardTitle>{t('resume.who')}</CardTitle>
      </CardHeader>
      <CardContent className="grid gap-5">
        <div className="grid gap-2">
          <div className="flex items-center gap-2">
            <Switch
              id="resume-public"
              checked={settings.public}
              disabled={disabled || pending}
              onCheckedChange={(open) => (open ? setAsking(true) : set({ public: false }))}
            />
            <Label htmlFor="resume-public">{t('resume.public')}</Label>
          </div>
          <p className="text-xs text-muted-foreground">{t('resume.publicHint')}</p>
          {settings.public && <CopyField label={t('resume.public')} url={url(`/u/${encodeURIComponent(user.username)}/resume`)} />}
        </div>
        <div className="grid gap-2">
          <div className="flex items-center gap-2">
            <Switch id="resume-link" checked={!!settings.link} disabled={disabled || pending} onCheckedChange={(link) => set({ link })} />
            <Label htmlFor="resume-link">{t('resume.link')}</Label>
          </div>
          <p className="text-xs text-muted-foreground">{t('resume.linkHint')}</p>
          {settings.link && (
            <>
              <CopyField label={t('resume.link')} url={url(`/r/${settings.link}`)} />
              <Button
                type="button"
                size="xs"
                variant="ghost"
                className="justify-self-start"
                disabled={disabled || renew.isPending}
                onClick={() =>
                  renew.mutate(undefined, {
                    onSuccess: () => toast.success(t('resume.renewed')),
                    onError: (error) => toast.error(errorMessage(i18n, error)),
                  })
                }
              >
                <RefreshCwIcon />
                {t('resume.renew')}
              </Button>
            </>
          )}
        </div>
      </CardContent>
      <AlertDialog open={asking} onOpenChange={setAsking}>
        <AlertDialogContent>
          <AlertDialogHeader>
            <AlertDialogTitle>{t('resume.publicConfirmTitle')}</AlertDialogTitle>
            <AlertDialogDescription>{t('resume.publicConfirm')}</AlertDialogDescription>
          </AlertDialogHeader>
          <AlertDialogFooter>
            <AlertDialogCancel>{t('admin.cancel')}</AlertDialogCancel>
            <AlertDialogAction onClick={() => set({ public: true })}>{t('resume.publicConfirmYes')}</AlertDialogAction>
          </AlertDialogFooter>
        </AlertDialogContent>
      </AlertDialog>
    </Card>
  )
}

function ShowSelect({
  what,
  value,
  disabled,
  onChange,
}: {
  what: string
  value: ResumeShow
  disabled: boolean
  onChange: (show: ResumeShow) => void
}) {
  const { t } = useTranslation()
  return (
    <Select value={value} disabled={disabled} onValueChange={(show) => onChange(show as ResumeShow)}>
      <SelectTrigger size="sm" className="h-8 w-28 shrink-0" aria-label={t('resume.showOf', { what })}>
        <SelectValue />
      </SelectTrigger>
      <SelectContent>
        {resumeShows.map((show) => (
          <SelectItem key={show} value={show}>
            {t(`resume.show.${show}`)}
          </SelectItem>
        ))}
      </SelectContent>
    </Select>
  )
}

function Contacts({ mine, disabled }: { mine: ResumeMine; disabled: boolean }) {
  const { t, i18n } = useTranslation()
  const { settings, photo } = mine
  const { set, pending } = useSettings()
  const setPhoto = useSetResumePhoto()
  const input = useRef<HTMLInputElement>(null)
  const onError = (error: unknown) => {
    const field = error instanceof ApiError ? error.fields.file : undefined
    toast.error(field ? fieldErrorMessage(i18n, field) : errorMessage(i18n, error))
  }

  const onFile = async (file: File | undefined) => {
    if (input.current) input.current.value = ''
    if (!file) return
    let picture: Blob
    try {
      picture = await resumePhoto(file)
    } catch {
      return toast.error(t('resume.photoNotImage'))
    }
    setPhoto.mutate(picture, { onError })
  }

  const contacts = [
    { key: 'phone', show: 'showPhone', type: 'tel', max: 40 },
    { key: 'email', show: 'showEmail', type: 'email', max: 254 },
  ] as const
  return (
    <Card>
      <CardHeader>
        <CardTitle>{t('resume.contacts')}</CardTitle>
        <CardDescription>{t('resume.contactsHint')}</CardDescription>
      </CardHeader>
      <CardContent className="grid gap-4">
        {contacts.map(({ key, show, type, max }) => (
          <div key={key} className="flex items-end gap-2">
            <div className="grid min-w-0 flex-1 gap-1.5">
              <Label htmlFor={`resume-${key}`}>{t(`resume.${key}`)}</Label>
              {/* Saved when left */}
              <Input
                id={`resume-${key}`}
                type={type}
                maxLength={max}
                disabled={disabled}
                defaultValue={settings[key]}
                onBlur={(event) => {
                  const value = event.target.value.trim()
                  if (value !== settings[key]) set({ [key]: value })
                }}
              />
            </div>
            <ShowSelect
              what={t(`resume.${key}`)}
              value={settings[show]}
              disabled={disabled || pending}
              onChange={(value) => set({ [show]: value })}
            />
          </div>
        ))}
        <div className="grid gap-2">
          <div className="flex items-center justify-between gap-2">
            <span className="text-sm font-medium">{t('resume.photo')}</span>
            <ShowSelect
              what={t('resume.photo')}
              value={settings.showPhoto}
              disabled={disabled || pending}
              onChange={(showPhoto) => set({ showPhoto })}
            />
          </div>
          <div className="flex items-center gap-3">
            {photo && <img src={`${apiOrigin}${photo}`} alt={t('resume.photo')} className="h-20 w-15 rounded-sm border object-cover" />}
            <div className="grid justify-items-start gap-1">
              <Button
                type="button"
                size="sm"
                variant="outline"
                disabled={disabled || setPhoto.isPending}
                onClick={() => input.current?.click()}
              >
                {t('resume.photoSet')}
              </Button>
              {photo && (
                <Button
                  type="button"
                  size="sm"
                  variant="ghost"
                  disabled={setPhoto.isPending}
                  onClick={() => setPhoto.mutate(null, { onError })}
                >
                  {t('resume.photoRemove')}
                </Button>
              )}
            </div>
          </div>
          <p className="text-xs text-muted-foreground">{t('resume.photoHint')}</p>
          <input
            ref={input}
            type="file"
            accept="image/*"
            hidden
            data-testid="resume-photo"
            onChange={(event) => void onFile(event.target.files?.[0])}
          />
        </div>
      </CardContent>
    </Card>
  )
}

function Style({ mine, disabled }: { mine: ResumeMine; disabled: boolean }) {
  const { t } = useTranslation()
  const { set, pending } = useSettings()
  return (
    <Card>
      <CardHeader>
        <CardTitle>{t('resume.template')}</CardTitle>
      </CardHeader>
      <CardContent className="flex flex-wrap gap-2">
        {resumeTemplates.map((template) => (
          <Button
            key={template}
            type="button"
            size="sm"
            variant={mine.settings.template === template ? 'default' : 'outline'}
            aria-pressed={mine.settings.template === template}
            disabled={disabled || pending}
            onClick={() => set({ template })}
          >
            {t(`resume.templates.${template}`)}
          </Button>
        ))}
      </CardContent>
      <CardContent className="grid gap-2">
        <span className="text-sm font-medium">{t('resume.font')}</span>
        <div className="flex flex-wrap gap-2">
          {resumeFonts.map((font) => (
            <Button
              key={font}
              type="button"
              size="sm"
              variant={mine.settings.font === font ? 'default' : 'outline'}
              aria-pressed={mine.settings.font === font}
              disabled={disabled || pending}
              onClick={() => set({ font })}
            >
              {t(`resume.fonts.${font}`)}
            </Button>
          ))}
        </div>
      </CardContent>
    </Card>
  )
}

function History({
  lang,
  disabled,
  onRestore,
}: {
  lang: Lang
  disabled: boolean
  onRestore: (text: { name: string; headline: string; body: string }) => void
}) {
  const { t, i18n } = useTranslation()
  const [open, setOpen] = useState(false)
  const revisions = useResumeRevisions(lang, open)
  const queryClient = useQueryClient()
  const restore = async (id: number) => {
    try {
      const { name, headline, body } = await queryClient.fetchQuery({
        queryKey: ['resume', 'revision', id],
        queryFn: () => fetchResumeRevision(id),
      })
      onRestore({ name, headline, body })
      setOpen(false)
      toast.success(t('resume.restored'))
    } catch (error) {
      toast.error(errorMessage(i18n, error))
    }
  }
  return (
    <Dialog open={open} onOpenChange={setOpen}>
      <DialogTrigger asChild>
        <Button type="button" size="sm" variant="outline">
          <HistoryIcon />
          {t('resume.history')}
        </Button>
      </DialogTrigger>
      <DialogContent>
        <DialogHeader>
          <DialogTitle>{t('resume.history')}</DialogTitle>
          <DialogDescription>{t('resume.historyHint')}</DialogDescription>
        </DialogHeader>
        {revisions.isPending ? (
          <Skeleton className="h-24 w-full" />
        ) : !revisions.data ? (
          <FormError error={revisions.error} />
        ) : revisions.data.length === 0 ? (
          <p className="text-muted-foreground">{t('resume.historyEmpty')}</p>
        ) : (
          <ul className="max-h-80 divide-y overflow-y-auto">
            {revisions.data.map((revision) => (
              <li key={revision.id} className="flex items-center justify-between gap-3 py-2 text-sm">
                <span className="min-w-0">
                  <time dateTime={revision.createdAt} className="block">
                    {new Date(revision.createdAt).toLocaleString(lang === 'zh' ? 'zh-CN' : 'en-US')}
                  </time>
                  <span className="block truncate text-muted-foreground">
                    {[revision.name, revision.headline].filter(Boolean).join(' · ')}
                  </span>
                </span>
                <Button type="button" size="sm" variant="outline" disabled={disabled} onClick={() => void restore(revision.id)}>
                  {t('resume.restore')}
                </Button>
              </li>
            ))}
          </ul>
        )}
      </DialogContent>
    </Dialog>
  )
}

function Deletion({ lang, text, onDeleted }: { lang: Lang; text: ResumeText | undefined; onDeleted: () => void }) {
  const { t, i18n } = useTranslation()
  const remove = useDeleteResume()
  const ask = (what: Lang | null, label: string, explanation: string) => (
    <AlertDialog>
      <AlertDialogTrigger asChild>
        <Button type="button" size="sm" variant="ghost" className="text-destructive" disabled={remove.isPending}>
          <Trash2Icon />
          {label}
        </Button>
      </AlertDialogTrigger>
      <AlertDialogContent>
        <AlertDialogHeader>
          <AlertDialogTitle>{label}</AlertDialogTitle>
          <AlertDialogDescription>{explanation}</AlertDialogDescription>
        </AlertDialogHeader>
        <AlertDialogFooter>
          <AlertDialogCancel>{t('admin.cancel')}</AlertDialogCancel>
          <AlertDialogAction
            onClick={() =>
              remove.mutate(what, {
                onSuccess: () => {
                  toast.success(t('resume.deleted'))
                  onDeleted()
                },
                onError: (error) => toast.error(errorMessage(i18n, error)),
              })
            }
          >
            {t('resume.delete')}
          </AlertDialogAction>
        </AlertDialogFooter>
      </AlertDialogContent>
    </AlertDialog>
  )
  return (
    <>
      {text && ask(lang, t('resume.deleteLang', { lang: t(`langs.${lang}`) }), t('resume.deleteConfirm'))}
      {ask(null, t('resume.deleteAll'), t('resume.deleteAllConfirm'))}
      {text?.publishedAt && (
        <p className="w-full text-xs text-muted-foreground">
          {t('resume.published')}: <LocalDate iso={text.publishedAt} lang={lang} />
        </p>
      )}
    </>
  )
}
