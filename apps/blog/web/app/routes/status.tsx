import { Activity, Cpu, HardDrive, MemoryStick, Network, Timer, Users } from 'lucide-react'
import { useState, type ReactNode } from 'react'
import { useTranslation } from 'react-i18next'
import type { Route } from './+types/status'
import { PageHeader } from '~/components/page-header'
import { RequireUser } from '~/components/require-user'
import { LiveChart, MetricCard, type ChartLine } from '~/components/status-panel'
import { Skeleton } from '~/components/ui/skeleton'
import { useLang } from '~/lib/lang'
import { privateMeta } from '~/lib/page'
import { useServerStatus } from '~/lib/queries'
import type { ServerStatus, StatusColumns, StatusMeasure } from '~/lib/schemas'
import { formatRate, formatTime, formatUptime } from '~/lib/status'
import { statusStyle } from '~/lib/status-style'
import { cn } from '~/lib/utils'
import { useLiveStore, useWatch } from '~/stores/live'

// 看云: how the server under the site is doing, for the admin. The page is a prerendered shell, the
// numbers come from /api/status once the reader is known (a login link otherwise), then pushed over the
// page's WebSocket every few seconds while it is open (it watches "status": StatusFeed.h on the server).
// Each measure is a card: its number now and its line over the window chosen, the last five minutes (a
// point a push, sliding on) or the last hour or day (a sample a minute)

export const meta = ({ params }: Route.MetaArgs) => privateMeta(params.lang, 'status.title')

const number = (value: number) => Math.round(value).toLocaleString()
const percent = (value: number) => `${value.toFixed(1)}%`
const microseconds = (value: number) => (value < 1000 ? `${Math.round(value)} µs` : `${(value / 1000).toFixed(1)} ms`)
const mib = (value: number) => `${Math.round(value)} MiB`

type Range = '5m' | '1h' | '24h'
const ranges: Range[] = ['5m', '1h', '24h']

// The columns the window shows, times in seconds, and how far apart its points are at most
function windowOf(status: ServerStatus, range: Range): { columns: StatusColumns; span: number; gap: number } {
  if (range === '5m') {
    const at = status.recent.at.map((time) => time / 1000)
    return { columns: { ...status.recent, at }, span: 5 * 60, gap: 10 }
  }
  const span = range === '1h' ? 60 * 60 : 24 * 60 * 60
  const newest = status.series.at.at(-1) ?? 0
  const from = Math.max(
    0,
    status.series.at.findIndex((time) => time > newest - span),
  )
  const columns = Object.fromEntries(Object.entries(status.series).map(([key, values]) => [key, values.slice(from)])) as StatusColumns
  return { columns, span, gap: status.interval * 3 }
}

function Stat({ label, value, detail }: { label: string; value: string; detail?: string }) {
  const style = statusStyle
  return (
    <div className="min-w-0 px-4 py-3">
      <p className={style.label}>{label}</p>
      <p className="mt-1.5 text-lg leading-none font-semibold tabular-nums">{value}</p>
      {detail && <p className={cn('mt-1 truncate text-xs', style.muted)}>{detail}</p>}
    </div>
  )
}

function Legend({ items }: { items: { tone: ChartLine['tone']; label: string; value: string }[] }) {
  return (
    <div className={cn('flex flex-wrap justify-end gap-x-3 gap-y-1 text-[11px] tabular-nums', statusStyle.muted)}>
      {items.map((item) => (
        <span key={item.label} className="flex items-center gap-1.5">
          <span
            className="size-1.5 rounded-full"
            style={{ background: item.tone === 'accent' ? 'var(--status-accent)' : 'var(--status-second)' }}
          />
          {item.label}
          <span className="font-medium text-[var(--status-text,var(--foreground))]">{item.value}</span>
        </span>
      ))}
    </div>
  )
}

function Numbers({ status }: { status: ServerStatus }) {
  const { t } = useTranslation()
  const lang = useLang()
  const [range, setRange] = useState<Range>('5m')
  // The page's WebSocket is up: the numbers come pushed every few seconds
  const connected = useLiveStore((state) => state.site !== null)
  const style = statusStyle
  const { now } = status
  const { columns, span, gap } = windowOf(status, range)
  const seconds = range === '5m'

  const chart = (lines: ChartLine[], format: (value: number) => string, label: string, big = false) => (
    <LiveChart
      at={columns.at}
      lines={lines}
      range={span}
      gap={gap}
      format={format}
      seconds={seconds}
      label={label}
      grid={big}
      axis={big}
      className={big ? 'px-4 pb-3' : undefined}
      plotClassName={big ? 'h-40' : 'h-16'}
    />
  )
  const line = (measure: StatusMeasure, label: string, tone: ChartLine['tone'] = 'accent'): ChartLine => ({
    label,
    values: columns[measure],
    tone,
  })

  const card = (props: {
    key: string
    icon: ReactNode
    title: string
    value: string
    detail?: ReactNode
    lines: ChartLine[]
    format: (value: number) => string
    peakOf?: number[]
    legend?: ReactNode
    className?: string
    big?: boolean
  }) => (
    <MetricCard
      key={props.key}
      icon={props.icon}
      title={props.title}
      value={props.value}
      detail={props.detail}
      legend={props.legend}
      averageOf={props.lines[0]!.values}
      peakOf={props.peakOf ?? props.lines.flatMap((each) => each.values)}
      format={props.format}
      className={props.className}
      chart={chart(props.lines, props.format, props.title, props.big)}
    />
  )

  return (
    <div className={cn(style.root, 'space-y-4')}>
      <div className="flex flex-wrap items-center justify-between gap-3">
        <p className={cn('flex items-center gap-2 text-xs tabular-nums', style.muted)}>
          <span
            role="img"
            aria-label={connected ? t('status.live') : t('status.offline')}
            title={connected ? t('status.live') : t('status.offline')}
            className={cn('inline-block size-1.5 rounded-full', connected ? 'animate-pulse bg-emerald-400' : 'bg-current opacity-50')}
          />
          {t('status.updated', { time: formatTime(now.at, lang, true) })}
        </p>
        <div role="radiogroup" aria-label={t('status.range')} className={cn(style.panel, 'flex gap-0.5 p-0.5 text-xs')}>
          {ranges.map((each) => (
            <button
              key={each}
              type="button"
              role="radio"
              aria-checked={range === each}
              onClick={() => setRange(each)}
              className={cn(
                'rounded-md px-2.5 py-1 font-medium transition-colors',
                range === each
                  ? 'bg-[var(--status-accent)] text-white'
                  : cn(style.muted, 'hover:text-[var(--status-text,var(--foreground))]'),
              )}
            >
              {t(`status.ranges.${each}`)}
            </button>
          ))}
        </div>
      </div>

      <div className={cn(style.panel, 'grid grid-cols-2 divide-[var(--status-border,var(--border))] sm:grid-cols-5 sm:divide-x')}>
        <Stat label={t('status.uptime')} value={formatUptime(now.uptime, lang, 3)} />
        <Stat label={t('status.readers')} value={number(now.readers)} detail={t('status.pages', { count: now.pages })} />
        <Stat label={t('status.load')} value={now.load.toFixed(2)} detail={t('status.cores', { count: now.cores })} />
        <Stat label={t('status.disk')} value={`${now.diskFreePercent}%`} />
        <Stat
          label={t('status.chatMessages')}
          value={number(now.chatMessagesTotal ?? 0)}
          detail={t('status.chatChannels', { count: now.chatChannelsCount ?? 0 })}
        />
      </div>

      <div className="grid gap-4 md:grid-cols-2">
        {card({
          key: 'cpu',
          icon: <Cpu />,
          title: t('status.cpu'),
          value: percent(now.hostCpuPercent),
          detail: t('status.cpuDetail', { value: percent(now.cpuPercent), count: now.cores }),
          lines: [line('hostCpuPercent', t('status.host')), line('cpuPercent', t('status.blog'), 'second')],
          format: percent,
          legend: (
            <Legend
              items={[
                { tone: 'accent', label: t('status.host'), value: percent(now.hostCpuPercent) },
                { tone: 'second', label: t('status.blog'), value: percent(now.cpuPercent) },
              ]}
            />
          ),
        })}
        {card({
          key: 'memory',
          icon: <MemoryStick />,
          title: t('status.memory'),
          value: `${now.hostMemoryPercent}%`,
          detail: t('status.memoryDetail', { value: mib(now.memoryMiB) }),
          lines: [line('hostMemoryPercent', t('status.host'))],
          format: (value) => `${Math.round(value)}%`,
        })}
        {card({
          key: 'network',
          icon: <Network />,
          title: t('status.network'),
          value: formatRate(now.netReceivedBps + now.netSentBps),
          detail: t('status.networkDetail'),
          lines: [line('netSentBps', t('status.upload')), line('netReceivedBps', t('status.download'), 'second')],
          format: formatRate,
          className: 'md:col-span-2',
          big: true,
          legend: (
            <Legend
              items={[
                { tone: 'accent', label: `↑ ${t('status.upload')}`, value: formatRate(now.netSentBps) },
                { tone: 'second', label: `↓ ${t('status.download')}`, value: formatRate(now.netReceivedBps) },
              ]}
            />
          ),
        })}
        {card({
          key: 'requests',
          icon: <Activity />,
          title: t('status.requests'),
          value: number(now.requests),
          lines: [line('requests', t('status.requests'))],
          format: number,
        })}
        {card({
          key: 'update',
          icon: <Timer />,
          title: t('status.update'),
          value: microseconds(now.updateAvgUs),
          detail: t('status.updateMax', { value: microseconds(now.updateMaxUs) }),
          lines: [line('updateAvgUs', t('status.update'))],
          peakOf: columns.updateMaxUs,
          format: microseconds,
        })}
        {card({
          key: 'disk',
          icon: <HardDrive />,
          title: t('status.diskIo'),
          value: formatRate(now.diskReadBps),
          detail: t('status.diskWritten', { value: formatRate(now.diskWrittenBps) }),
          lines: [line('diskReadBps', t('status.read')), line('diskWrittenBps', t('status.written'), 'second')],
          format: formatRate,
          legend: (
            <Legend
              items={[
                { tone: 'accent', label: t('status.read'), value: formatRate(now.diskReadBps) },
                { tone: 'second', label: t('status.written'), value: formatRate(now.diskWrittenBps) },
              ]}
            />
          ),
        })}
        {card({
          key: 'readers',
          icon: <Users />,
          title: t('status.readers'),
          value: number(now.readers),
          detail: t('status.pages', { count: now.pages }),
          lines: [line('readers', t('status.readers'))],
          format: number,
        })}
      </div>
    </div>
  )
}

function Status() {
  const { t } = useTranslation()
  const status = useServerStatus()
  // The server pushes the numbers while this watches them
  useWatch('status')
  if (status.data) return <Numbers status={status.data} />
  if (status.isError) return <p className="py-16 text-center text-muted-foreground">{t('status.error')}</p>
  return <Skeleton className="h-48 w-full" />
}

export default function StatusPage() {
  const { t } = useTranslation()
  return (
    <div className="mx-auto max-w-5xl">
      <PageHeader title={t('status.title')} description={t('status.description')} />
      <RequireUser admin prompt={t('status.loginRequired')}>
        {() => <Status />}
      </RequireUser>
    </div>
  )
}
