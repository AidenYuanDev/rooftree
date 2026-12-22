import { ArrowUpRightIcon, CheckIcon, CopyIcon, HouseIcon, QrCodeIcon, RefreshCwIcon, SearchIcon, SmartphoneIcon } from 'lucide-react'
import { useState } from 'react'
import { useTranslation } from 'react-i18next'
import { useSearchParams } from 'react-router'
import type { Route } from './+types/proxy'
import { PageHeader } from '~/components/page-header'
import { RequireUser } from '~/components/require-user'
import { Badge } from '~/components/ui/badge'
import { Button } from '~/components/ui/button'
import { Card, CardContent, CardDescription, CardHeader, CardTitle } from '~/components/ui/card'
import { Dialog, DialogContent, DialogDescription, DialogHeader, DialogTitle, DialogTrigger } from '~/components/ui/dialog'
import { Input } from '~/components/ui/input'
import { Select, SelectContent, SelectItem, SelectTrigger, SelectValue } from '~/components/ui/select'
import { Skeleton } from '~/components/ui/skeleton'
import { formatBytes } from '~/lib/drive'
import { useLang } from '~/lib/lang'
import { privateMeta } from '~/lib/page'
import { useXui, useXuiQr } from '~/lib/queries'
import type { XuiClient, XuiLink } from '~/lib/schemas'
import { cn } from '~/lib/utils'

// 订阅: the x-ui panel's clients, for the admin, one at a time: picked from a list (a select on a
// phone), kept in ?user=. Each with its traffic, its inbounds and the nodes they run on, and its links: the panel's subscriptions, and for the clients of the home inbound the profiles
// the server makes of it (/sub/<subId>/...), which open the home LAN with Sunshine's ports forwarded.
// A link copies, or shows as a QR code for a phone. The panel itself opens from the button on top.

export const meta = ({ params }: Route.MetaArgs) => privateMeta(params.lang, 'proxy.title')

// The order on a card: the panel's, then the home ones
const linkKinds = ['sub', 'clash', 'json', 'v2rayn', 'mihomo', 'shadowrocket'] as const
const homeKinds = new Set(['v2rayn', 'mihomo', 'shadowrocket'])

function QrCode({ text, label, hint }: { text: string; label: string; hint: string }) {
  const { t } = useTranslation()
  const [open, setOpen] = useState(false)
  const qr = useXuiQr(text, open)
  return (
    <Dialog open={open} onOpenChange={setOpen}>
      <DialogTrigger asChild>
        <Button variant="outline" size="icon" aria-label={t('proxy.qr')} title={t('proxy.qr')}>
          <QrCodeIcon />
        </Button>
      </DialogTrigger>
      <DialogContent className="sm:max-w-sm">
        <DialogHeader>
          <DialogTitle>{label}</DialogTitle>
          <DialogDescription>{hint}</DialogDescription>
        </DialogHeader>
        {qr.data ? (
          <img src={`data:image/svg+xml;utf8,${encodeURIComponent(qr.data.svg)}`} alt={label} className="aspect-square w-full rounded-md" />
        ) : qr.isError ? (
          <p className="text-sm text-muted-foreground">{t('proxy.qrError')}</p>
        ) : (
          <Skeleton className="aspect-square w-full" />
        )}
      </DialogContent>
    </Dialog>
  )
}

function LinkRow({ link }: { link: XuiLink }) {
  const { t } = useTranslation()
  const [copied, setCopied] = useState(false)
  const label = t(`proxy.links.${link.kind as (typeof linkKinds)[number]}`, { defaultValue: link.kind })
  // Shadowrocket's profile is a config, not a subscription: scanned or opened as the plain link it is
  // added as a list of nodes and fails. Its own link adds it as a config
  const importUrl = link.kind === 'shadowrocket' ? `shadowrocket://config/add/${link.url}` : undefined
  const copy = async () => {
    try {
      await navigator.clipboard.writeText(link.url)
      setCopied(true)
      setTimeout(() => setCopied(false), 2000)
    } catch {
      // No clipboard (http, an old browser): the link is in the field to select
    }
  }
  return (
    <div className="grid gap-1.5">
      <p className="text-xs font-medium text-muted-foreground">{label}</p>
      <div className="flex gap-2">
        <Input readOnly value={link.url} onFocus={(event) => event.currentTarget.select()} className="font-mono text-xs" />
        <Button variant="outline" size="icon" onClick={copy} aria-label={t('proxy.copy')} title={t('proxy.copy')}>
          {copied ? <CheckIcon /> : <CopyIcon />}
        </Button>
        {importUrl && (
          <Button asChild variant="outline" size="icon">
            <a href={importUrl} aria-label={t('proxy.openShadowrocket')} title={t('proxy.openShadowrocket')}>
              <SmartphoneIcon />
            </a>
          </Button>
        )}
        <QrCode text={importUrl ?? link.url} label={label} hint={t(importUrl ? 'proxy.qrHintShadowrocket' : 'proxy.qrHint')} />
      </div>
    </div>
  )
}

function Traffic({ client }: { client: XuiClient }) {
  const { t } = useTranslation()
  const lang = useLang()
  const used = client.up + client.down
  const share = client.total > 0 ? Math.min(1, used / client.total) : 0
  return (
    <div className="grid content-start gap-1.5">
      <p className="text-xs text-muted-foreground">{t('proxy.traffic')}</p>
      <p className="text-sm tabular-nums">
        {formatBytes(used, lang)}
        <span className="text-muted-foreground"> / {client.total > 0 ? formatBytes(client.total, lang) : t('proxy.unlimited')}</span>
      </p>
      {client.total > 0 && (
        <div className="h-1.5 overflow-hidden rounded-full bg-muted">
          <div className={cn('h-full rounded-full', share >= 0.9 ? 'bg-destructive' : 'bg-primary')} style={{ width: `${share * 100}%` }} />
        </div>
      )}
      <p className="text-xs text-muted-foreground tabular-nums">
        ↑ {formatBytes(client.up, lang)} · ↓ {formatBytes(client.down, lang)}
      </p>
    </div>
  )
}

function Fact({ label, children, className }: { label: string; children: React.ReactNode; className?: string }) {
  return (
    <div className="grid content-start gap-1.5">
      <p className="text-xs text-muted-foreground">{label}</p>
      <p className={cn('text-sm', className)}>{children}</p>
    </div>
  )
}

function Section({ title, hint, children }: { title: string; hint?: string; children: React.ReactNode }) {
  return (
    <section className="grid gap-3 border-t pt-4">
      <div className="grid gap-0.5">
        <h3 className="text-sm font-medium">{title}</h3>
        {hint && <p className="text-xs text-muted-foreground">{hint}</p>}
      </div>
      {children}
    </section>
  )
}

const isExpired = (client: XuiClient, now: number) => client.expiryTime > 0 && client.expiryTime < now
const isHome = (client: XuiClient) => client.links.some((link) => homeKinds.has(link.kind))

// Green: enabled; red: expired; grey: disabled
function StatusDot({ client, now }: { client: XuiClient; now: number }) {
  return (
    <span
      aria-hidden
      className={cn(
        'size-2 shrink-0 rounded-full',
        !client.enable ? 'bg-muted-foreground/40' : isExpired(client, now) ? 'bg-destructive' : 'bg-emerald-500',
      )}
    />
  )
}

function ClientDetail({ client, now }: { client: XuiClient; now: number }) {
  const { t } = useTranslation()
  const lang = useLang()
  const date = (at: number) => new Date(at).toLocaleString(lang === 'en' ? 'en-US' : 'zh-CN', { dateStyle: 'medium', timeStyle: 'short' })
  const expired = isExpired(client, now)
  const links = [...client.links].sort((a, b) => linkKinds.indexOf(a.kind as never) - linkKinds.indexOf(b.kind as never))
  const panelLinks = links.filter((link) => !homeKinds.has(link.kind))
  const homeLinks = links.filter((link) => homeKinds.has(link.kind))

  return (
    <Card className="min-w-0">
      <CardHeader>
        <CardTitle className="flex flex-wrap items-center gap-2 text-lg">
          <span className="break-all">{client.email}</span>
          {client.enable ? (
            <Badge variant="secondary">{t('proxy.enabled')}</Badge>
          ) : (
            <Badge variant="destructive">{t('proxy.disabled')}</Badge>
          )}
          {expired && <Badge variant="destructive">{t('proxy.expired')}</Badge>}
          {homeLinks.length > 0 && <Badge variant="outline">{t('proxy.homeBadge')}</Badge>}
        </CardTitle>
        {client.comment && <CardDescription>{client.comment}</CardDescription>}
      </CardHeader>
      <CardContent className="grid gap-4">
        <div className="grid gap-4 sm:grid-cols-3">
          <Traffic client={client} />
          <Fact label={t('proxy.expiry')} className={cn(expired && 'text-destructive')}>
            {client.expiryTime > 0 ? date(client.expiryTime) : t('proxy.never')}
          </Fact>
          <Fact label={t('proxy.lastOnline')}>{client.lastOnline > 0 ? date(client.lastOnline) : t('proxy.notYet')}</Fact>
        </div>
        {client.inbounds.length > 0 && (
          <Section title={t('proxy.inbounds')}>
            <div className="flex flex-wrap gap-1.5">
              {client.inbounds.map((inbound) => (
                <Badge key={inbound.id} variant="outline" className={cn('font-normal', !inbound.enable && 'line-through opacity-60')}>
                  {inbound.remark}
                  <span className="text-muted-foreground">
                    {' '}
                    · {inbound.node || t('proxy.panelMachine')} · {inbound.protocol}:{inbound.port}
                  </span>
                </Badge>
              ))}
            </div>
          </Section>
        )}
        {panelLinks.length > 0 && (
          <Section title={t('proxy.panelLinks')}>
            {panelLinks.map((link) => (
              <LinkRow key={link.kind} link={link} />
            ))}
          </Section>
        )}
        {homeLinks.length > 0 && (
          <Section title={t('proxy.homeLinks')} hint={t('proxy.homeHint')}>
            {homeLinks.map((link) => (
              <LinkRow key={link.kind} link={link} />
            ))}
          </Section>
        )}
      </CardContent>
    </Card>
  )
}

// The users: a list beside the one shown on a wide screen, a select above it on a phone
function ClientList({
  clients,
  selected,
  onSelect,
  now,
}: {
  clients: XuiClient[]
  selected: string
  onSelect: (email: string) => void
  now: number
}) {
  const { t } = useTranslation()
  const lang = useLang()
  const [query, setQuery] = useState('')
  const needle = query.trim().toLowerCase()
  const shown = needle
    ? clients.filter((client) => client.email.toLowerCase().includes(needle) || client.comment.toLowerCase().includes(needle))
    : clients

  return (
    <>
      <div className="lg:hidden">
        <Select value={selected} onValueChange={onSelect}>
          <SelectTrigger className="w-full" aria-label={t('proxy.pickUser')}>
            <SelectValue />
          </SelectTrigger>
          <SelectContent>
            {clients.map((client) => (
              <SelectItem key={client.email} value={client.email}>
                <StatusDot client={client} now={now} />
                {client.email}
                {client.comment && <span className="text-muted-foreground">{client.comment}</span>}
              </SelectItem>
            ))}
          </SelectContent>
        </Select>
      </div>
      <Card className="hidden gap-0 self-start py-2 lg:flex">
        <div className="relative px-2 pb-2">
          <SearchIcon className="pointer-events-none absolute top-1/2 left-4.5 size-4 -translate-y-1/2 text-muted-foreground" />
          <Input
            value={query}
            onChange={(event) => setQuery(event.target.value)}
            placeholder={t('proxy.search')}
            aria-label={t('proxy.search')}
            className="pl-8"
          />
        </div>
        <nav aria-label={t('proxy.users')} className="grid max-h-[70vh] gap-0.5 overflow-y-auto px-2">
          {shown.map((client) => (
            <button
              key={client.email}
              type="button"
              onClick={() => onSelect(client.email)}
              aria-current={client.email === selected ? 'true' : undefined}
              className={cn(
                'grid grid-cols-[auto_1fr_auto] items-center gap-x-2.5 rounded-md px-3 py-2 text-left text-sm transition-colors',
                client.email === selected ? 'bg-accent text-accent-foreground' : 'hover:bg-accent/50',
                !client.enable && 'text-muted-foreground',
              )}
            >
              <StatusDot client={client} now={now} />
              <span className="min-w-0">
                <span className="block truncate font-medium">{client.email}</span>
                {client.comment && <span className="block truncate text-xs text-muted-foreground">{client.comment}</span>}
              </span>
              <span className="flex items-center gap-1.5 text-xs text-muted-foreground tabular-nums">
                {isHome(client) && <HouseIcon className="size-3.5" aria-label={t('proxy.homeBadge')} />}
                {formatBytes(client.up + client.down, lang)}
              </span>
            </button>
          ))}
          {shown.length === 0 && <p className="px-3 py-6 text-center text-sm text-muted-foreground">{t('proxy.noMatch')}</p>}
        </nav>
      </Card>
    </>
  )
}

function Clients() {
  const { t } = useTranslation()
  const xui = useXui()
  const [searchParams, setSearchParams] = useSearchParams()
  // When the page was loaded, for what has expired: a render doesn't read the clock
  const [now] = useState(() => Date.now())

  if (xui.isPending) return <Skeleton className="h-64 w-full" />
  if (xui.isError) {
    return (
      <div className="grid justify-items-center gap-3 py-16 text-center">
        <p className="text-muted-foreground">{t('proxy.error')}</p>
        <Button variant="outline" onClick={() => xui.refetch()}>
          <RefreshCwIcon />
          {t('proxy.retry')}
        </Button>
      </div>
    )
  }

  const { configured, panelUrl, clients } = xui.data
  // The user in ?user=, else the first: a reload or a shared link keeps it
  const client = clients.find((each) => each.email === searchParams.get('user')) ?? clients[0]
  const select = (email: string) =>
    setSearchParams(
      (params) => {
        params.set('user', email)
        return params
      },
      { replace: true, preventScrollReset: true },
    )

  return (
    <div className="grid gap-4">
      <div className="flex flex-wrap items-center gap-2">
        {panelUrl && (
          <Button asChild>
            <a href={panelUrl} target="_blank" rel="noopener noreferrer">
              <ArrowUpRightIcon />
              {t('proxy.openPanel')}
            </a>
          </Button>
        )}
        {configured && (
          <Button variant="outline" onClick={() => xui.refetch()} disabled={xui.isFetching}>
            <RefreshCwIcon className={cn(xui.isFetching && 'animate-spin')} />
            {t('proxy.refresh')}
          </Button>
        )}
        {configured && clients.length > 0 && (
          <span className="ml-auto text-sm text-muted-foreground">{t('proxy.count', { count: clients.length })}</span>
        )}
      </div>
      {!configured ? (
        <p className="py-12 text-center text-muted-foreground">{t('proxy.notConfigured')}</p>
      ) : !client ? (
        <p className="py-12 text-center text-muted-foreground">{t('proxy.empty')}</p>
      ) : (
        <div className="grid items-start gap-4 lg:grid-cols-[17rem_1fr]">
          <ClientList clients={clients} selected={client.email} onSelect={select} now={now} />
          <ClientDetail key={client.email} client={client} now={now} />
        </div>
      )}
    </div>
  )
}

export default function ProxyPage() {
  const { t } = useTranslation()
  return (
    <div className="mx-auto max-w-6xl">
      <PageHeader title={t('proxy.title')} description={t('proxy.description')} />
      <RequireUser admin prompt={t('proxy.loginRequired')}>
        {() => <Clients />}
      </RequireUser>
    </div>
  )
}
