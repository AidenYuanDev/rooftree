import { ArrowUpRightIcon, CheckIcon, CopyIcon, QrCodeIcon, RefreshCwIcon } from 'lucide-react'
import { useState } from 'react'
import { useTranslation } from 'react-i18next'
import type { Route } from './+types/proxy'
import { PageHeader } from '~/components/page-header'
import { RequireUser } from '~/components/require-user'
import { Badge } from '~/components/ui/badge'
import { Button } from '~/components/ui/button'
import { Card, CardContent, CardDescription, CardHeader, CardTitle } from '~/components/ui/card'
import { Dialog, DialogContent, DialogDescription, DialogHeader, DialogTitle, DialogTrigger } from '~/components/ui/dialog'
import { Input } from '~/components/ui/input'
import { Skeleton } from '~/components/ui/skeleton'
import { formatBytes } from '~/lib/drive'
import { useLang } from '~/lib/lang'
import { privateMeta } from '~/lib/page'
import { useXui, useXuiQr } from '~/lib/queries'
import type { XuiClient, XuiLink } from '~/lib/schemas'
import { cn } from '~/lib/utils'

// 订阅: the x-ui panel's clients, for the admin. Each with its traffic, its inbounds and the nodes they
// run on, and its links: the panel's subscriptions, and for the clients of the home inbound the profiles
// the server makes of it (/sub/<subId>/...), which open the home LAN with Sunshine's ports forwarded.
// A link copies, or shows as a QR code for a phone. The panel itself opens from the button on top.

export const meta = ({ params }: Route.MetaArgs) => privateMeta(params.lang, 'proxy.title')

// The order on a card: the panel's, then the home ones
const linkKinds = ['sub', 'clash', 'json', 'v2rayn', 'mihomo', 'shadowrocket'] as const
const homeKinds = new Set(['v2rayn', 'mihomo', 'shadowrocket'])

function QrCode({ link, label }: { link: XuiLink; label: string }) {
  const { t } = useTranslation()
  const [open, setOpen] = useState(false)
  const qr = useXuiQr(link.url, open)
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
          <DialogDescription>{t('proxy.qrHint')}</DialogDescription>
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
        <QrCode link={link} label={label} />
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
    <div className="grid gap-1.5">
      <div className="flex flex-wrap justify-between gap-x-4 text-sm tabular-nums">
        <span>
          {formatBytes(used, lang)}
          <span className="text-muted-foreground"> / {client.total > 0 ? formatBytes(client.total, lang) : t('proxy.unlimited')}</span>
        </span>
        <span className="text-muted-foreground">
          ↑ {formatBytes(client.up, lang)} · ↓ {formatBytes(client.down, lang)}
        </span>
      </div>
      {client.total > 0 && (
        <div className="h-1.5 overflow-hidden rounded-full bg-muted">
          <div className={cn('h-full rounded-full', share >= 0.9 ? 'bg-destructive' : 'bg-primary')} style={{ width: `${share * 100}%` }} />
        </div>
      )}
    </div>
  )
}

function ClientCard({ client, now }: { client: XuiClient; now: number }) {
  const { t } = useTranslation()
  const lang = useLang()
  const date = (at: number) => new Date(at).toLocaleString(lang === 'en' ? 'en-US' : 'zh-CN', { dateStyle: 'medium', timeStyle: 'short' })
  const expired = client.expiryTime > 0 && client.expiryTime < now
  const links = [...client.links].sort((a, b) => linkKinds.indexOf(a.kind as never) - linkKinds.indexOf(b.kind as never))
  const panelLinks = links.filter((link) => !homeKinds.has(link.kind))
  const homeLinks = links.filter((link) => homeKinds.has(link.kind))

  return (
    <Card className={cn(!client.enable && 'opacity-70')}>
      <CardHeader>
        <CardTitle className="flex flex-wrap items-center gap-2">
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
        <Traffic client={client} />
        <dl className="grid grid-cols-[auto_1fr] gap-x-4 gap-y-1 text-sm">
          <dt className="text-muted-foreground">{t('proxy.expiry')}</dt>
          <dd className={cn(expired && 'text-destructive')}>{client.expiryTime > 0 ? date(client.expiryTime) : t('proxy.never')}</dd>
          <dt className="text-muted-foreground">{t('proxy.lastOnline')}</dt>
          <dd>{client.lastOnline > 0 ? date(client.lastOnline) : t('proxy.notYet')}</dd>
        </dl>
        {client.inbounds.length > 0 && (
          <div className="grid gap-1.5">
            <p className="text-xs font-medium text-muted-foreground">{t('proxy.inbounds')}</p>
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
          </div>
        )}
        {panelLinks.length > 0 && (
          <div className="grid gap-3">
            {panelLinks.map((link) => (
              <LinkRow key={link.kind} link={link} />
            ))}
          </div>
        )}
        {homeLinks.length > 0 && (
          <div className="grid gap-3 rounded-lg border border-dashed p-3">
            <p className="text-xs text-muted-foreground">{t('proxy.homeHint')}</p>
            {homeLinks.map((link) => (
              <LinkRow key={link.kind} link={link} />
            ))}
          </div>
        )}
      </CardContent>
    </Card>
  )
}

function Clients() {
  const { t } = useTranslation()
  const xui = useXui()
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
      </div>
      {!configured ? (
        <p className="py-12 text-center text-muted-foreground">{t('proxy.notConfigured')}</p>
      ) : clients.length === 0 ? (
        <p className="py-12 text-center text-muted-foreground">{t('proxy.empty')}</p>
      ) : (
        <div className="grid gap-4 lg:grid-cols-2">
          {clients.map((client) => (
            <ClientCard key={client.email} client={client} now={now} />
          ))}
        </div>
      )}
    </div>
  )
}

export default function ProxyPage() {
  const { t } = useTranslation()
  return (
    <div className="mx-auto max-w-5xl">
      <PageHeader title={t('proxy.title')} description={t('proxy.description')} />
      <RequireUser admin prompt={t('proxy.loginRequired')}>
        {() => <Clients />}
      </RequireUser>
    </div>
  )
}
