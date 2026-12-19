import { useId, useLayoutEffect, useRef, useState, type ReactNode } from 'react'
import { useTranslation } from 'react-i18next'
import { formatTime, runs } from '~/lib/status'
import { splitUnit, statusStyle } from '~/lib/status-style'
import { cn } from '~/lib/utils'

// The status page's pieces: a chart of one or two lines over a window of time, and a card for one
// measure (its number now, a line under it, the window's average and peak).

export interface ChartLine {
  label: string
  values: number[]
  // The first line is the accent, a second the other colour
  tone: 'accent' | 'second'
}

const width = 600
const height = 100

// A smooth line through the points that doesn't overshoot them: monotone cubic (Fritsch–Carlson), so a
// spike stays a spike and nothing dips under 0
function smooth(points: [number, number][]): string {
  const n = points.length
  const at = (i: number) => points[i]!
  if (n < 3) return `M${points.map(([x, y]) => `${x.toFixed(1)},${y.toFixed(1)}`).join('L')}`
  const slopes: number[] = []
  for (let i = 0; i < n - 1; i++) {
    const dx = at(i + 1)[0] - at(i)[0]
    slopes.push(dx === 0 ? 0 : (at(i + 1)[1] - at(i)[1]) / dx)
  }
  const tangents = points.map((_, i) => {
    if (i === 0) return slopes[0]!
    if (i === n - 1) return slopes[n - 2]!
    const before = slopes[i - 1]!
    const after = slopes[i]!
    return before * after <= 0 ? 0 : (before + after) / 2
  })
  for (let i = 0; i < n - 1; i++) {
    const slope = slopes[i]!
    if (slope === 0) {
      tangents[i] = 0
      tangents[i + 1] = 0
      continue
    }
    const a = tangents[i]! / slope
    const b = tangents[i + 1]! / slope
    const h = a * a + b * b
    if (h > 9) {
      const tau = 3 / Math.sqrt(h)
      tangents[i] = tau * a * slope
      tangents[i + 1] = tau * b * slope
    }
  }
  let path = `M${at(0)[0].toFixed(1)},${at(0)[1].toFixed(1)}`
  for (let i = 0; i < n - 1; i++) {
    const [x0, y0] = at(i)
    const [x1, y1] = at(i + 1)
    const third = (x1 - x0) / 3
    path += `C${(x0 + third).toFixed(1)},${(y0 + tangents[i]! * third).toFixed(1)} ${(x1 - third).toFixed(1)},${(y1 - tangents[i + 1]! * third).toFixed(1)} ${x1.toFixed(1)},${y1.toFixed(1)}`
  }
  return path
}

// Lines over the window that ends at the newest point (at: unix seconds); a gap of more than gap
// seconds breaks them. When the window is full, a new point slides in from the right instead of the
// chart jumping a step. Hovering shows the values under the pointer
export function LiveChart({
  at,
  lines,
  range,
  gap,
  format,
  seconds,
  className,
  plotClassName,
  grid,
  axis,
  label,
}: {
  at: number[]
  lines: ChartLine[]
  // Seconds
  range: number
  gap: number
  format: (value: number) => string
  // The times to the second (the last minutes)
  seconds?: boolean
  className?: string
  // The plot's own: its height
  plotClassName?: string
  grid?: boolean
  // The window's start and end under the chart
  axis?: boolean
  label: string
}) {
  const { t, i18n } = useTranslation()
  const id = useId().replace(/[^a-zA-Z0-9]/g, '')
  const [hover, setHover] = useState<number | null>(null)
  const group = useRef<SVGGElement>(null)
  const lastEnd = useRef<number | null>(null)

  const end = at.at(-1) ?? 0
  const first = at[0] ?? 0
  const full = end - first >= range * 0.98
  const start = full ? end - range : first
  const span = Math.max(end - start, 1)
  const top = Math.max(...lines.flatMap((line) => line.values), 0) * 1.15 || 1
  const x = (time: number) => ((time - start) / span) * width
  const y = (value: number) => height - (value / top) * (height - 4)

  // Slide by what the window moved, then back to 0 over the time till the next point
  useLayoutEffect(() => {
    const element = group.current
    const before = lastEnd.current
    lastEnd.current = end
    if (!element || before === null || !full || end <= before) return
    if (window.matchMedia?.('(prefers-reduced-motion: reduce)').matches) return
    const shift = ((end - before) / span) * width
    if (shift > width / 4) return
    element.style.transition = 'none'
    element.style.transform = `translateX(${shift}px)`
    element.getBoundingClientRect()
    element.style.transition = `transform ${Math.min(end - before, 3)}s linear`
    element.style.transform = 'translateX(0px)'
  }, [end, full, span])

  if (at.length === 0) {
    return (
      <div className={cn('flex items-center justify-center text-xs opacity-60', className, plotClassName)}>{t('status.gathering')}</div>
    )
  }

  const shapes = lines.map((line) => {
    const points = at.map((time, i) => [x(time), y(line.values[i] ?? 0)] as [number, number])
    return runs(at, gap).map(([from, to]) => {
      const run = points.slice(from, to)
      if (run.length === 1) run.push([run[0]![0] + 2, run[0]![1]])
      const path = smooth(run)
      return {
        line: path,
        area: `${path}L${run.at(-1)![0].toFixed(1)},${height}L${run[0]![0].toFixed(1)},${height}Z`,
      }
    })
  })
  const color = (tone: ChartLine['tone']) => (tone === 'accent' ? 'var(--status-accent)' : 'var(--status-second)')
  const peak = Math.max(...(lines[0]?.values ?? [0]))

  const onPointer = (event: React.PointerEvent<HTMLDivElement>) => {
    const box = event.currentTarget.getBoundingClientRect()
    const time = start + ((event.clientX - box.left) / box.width) * span
    let nearest = 0
    at.forEach((point, i) => {
      if (Math.abs(point - time) < Math.abs(at[nearest]! - time)) nearest = i
    })
    setHover(nearest)
  }
  const hovered = hover !== null && hover < at.length ? hover : null

  return (
    <div className={cn('relative', className)}>
      <div
        className={cn('relative touch-none', plotClassName)}
        onPointerMove={onPointer}
        onPointerDown={onPointer}
        onPointerLeave={() => setHover(null)}
        role="img"
        aria-label={`${label}: ${lines.map((line) => `${line.label} ${format(line.values.at(-1) ?? 0)}`).join(', ')}`}
      >
        <svg viewBox={`0 0 ${width} ${height}`} preserveAspectRatio="none" className="size-full overflow-hidden">
          <defs>
            {lines.map((line, i) => (
              <linearGradient key={line.label} id={`${id}-${i}`} x1="0" y1="0" x2="0" y2="1" style={{ color: color(line.tone) }}>
                <stop offset="0%" stopColor="currentColor" stopOpacity={i === 0 ? 0.32 : 0.18} />
                <stop offset="100%" stopColor="currentColor" stopOpacity={0} />
              </linearGradient>
            ))}
          </defs>
          {grid &&
            [0.25, 0.5, 0.75].map((share) => (
              <line
                key={share}
                x1={0}
                x2={width}
                y1={height * share}
                y2={height * share}
                stroke="var(--status-grid)"
                strokeDasharray="2 4"
                vectorEffect="non-scaling-stroke"
              />
            ))}
          {peak > 0 && (
            <line
              x1={0}
              x2={width}
              y1={y(peak)}
              y2={y(peak)}
              stroke={color(lines[0]!.tone)}
              strokeOpacity={0.45}
              strokeDasharray="3 5"
              vectorEffect="non-scaling-stroke"
            />
          )}
          <g ref={group}>
            {shapes.map((runsOfLine, i) =>
              runsOfLine.map(({ line, area }) => (
                <g key={`${i}-${line.slice(0, 24)}`}>
                  <path d={area} fill={`url(#${id}-${i})`} />
                  <path
                    d={line}
                    fill="none"
                    stroke={color(lines[i]!.tone)}
                    strokeWidth={i === 0 ? 1.75 : 1.25}
                    strokeLinejoin="round"
                    strokeLinecap="round"
                    vectorEffect="non-scaling-stroke"
                  />
                </g>
              )),
            )}
          </g>
        </svg>
        {hovered !== null && (
          <>
            <span
              className="pointer-events-none absolute inset-y-0 w-px bg-current opacity-25"
              style={{ left: `${(x(at[hovered]!) / width) * 100}%` }}
            />
            {lines.map((line) => (
              <span
                key={line.label}
                className="pointer-events-none absolute size-2 -translate-x-1/2 -translate-y-1/2 rounded-full ring-2 ring-[var(--status-panel,var(--background))]"
                style={{
                  left: `${(x(at[hovered]!) / width) * 100}%`,
                  top: `${(y(line.values[hovered] ?? 0) / height) * 100}%`,
                  background: color(line.tone),
                }}
              />
            ))}
            <div
              className={cn(
                'pointer-events-none absolute top-1 rounded-md border border-[var(--status-border,var(--border))] bg-[var(--status-panel,var(--popover))] px-2 py-1 text-[11px] whitespace-nowrap tabular-nums shadow-md',
                x(at[hovered]!) / width > 0.6 ? '-ml-2 -translate-x-full' : 'ml-2',
              )}
              style={{ left: `${(x(at[hovered]!) / width) * 100}%` }}
            >
              <div className="opacity-60">{formatTime(at[hovered]!, i18n.language, seconds)}</div>
              {lines.map((line) => (
                <div key={line.label} className="flex items-center gap-1.5">
                  <span className="size-1.5 rounded-full" style={{ background: color(line.tone) }} />
                  {lines.length > 1 && <span className="opacity-70">{line.label}</span>}
                  <span className="font-medium">{format(line.values[hovered] ?? 0)}</span>
                </div>
              ))}
            </div>
          </>
        )}
      </div>
      {axis && (
        <div className="mt-1 flex justify-between text-[10px] tabular-nums opacity-55">
          <span>{formatTime(start, i18n.language, seconds)}</span>
          <span>{t('status.now')}</span>
        </div>
      )}
    </div>
  )
}

const average = (values: number[]) => (values.length ? values.reduce((sum, value) => sum + value, 0) / values.length : 0)

export function MetricCard({
  icon,
  title,
  value,
  detail,
  legend,
  chart,
  peakOf,
  averageOf,
  format,
  className,
}: {
  icon: ReactNode
  title: string
  // Now, formatted: its unit is set smaller
  value: string
  detail?: ReactNode
  // At the header's right: the lines' names and values, for a card with two
  legend?: ReactNode
  chart: ReactNode
  // The window's values the footer's average and peak are of
  averageOf: number[]
  peakOf?: number[]
  format: (value: number) => string
  className?: string
}) {
  const { t } = useTranslation()
  const style = statusStyle
  const [number, unit] = splitUnit(value)
  const peaks = peakOf ?? averageOf
  return (
    <section className={cn(style.panel, 'rise-in flex flex-col overflow-hidden', className)}>
      <header className="flex items-start justify-between gap-3 px-4 pt-4">
        <h3 className={cn(style.label, 'flex items-center gap-2')}>
          <span className="text-[var(--status-accent)] [&>svg]:size-3.5">{icon}</span>
          {title}
        </h3>
        {legend}
      </header>
      <div className="mt-3 flex items-baseline gap-1 px-4">
        <span className={style.value}>{number}</span>
        {unit && <span className={cn('text-sm font-medium', style.muted)}>{unit}</span>}
      </div>
      {detail && <p className={cn('mt-1.5 px-4 text-xs', style.muted)}>{detail}</p>}
      <div className={cn('mt-auto flex justify-between px-4 pt-4 text-[11px] tabular-nums', style.muted)}>
        <span>
          <span className="mr-1 text-[10px] tracking-wider uppercase">{t('status.average')}</span>
          {format(average(averageOf))}
        </span>
        <span>
          <span className="mr-1 text-[10px] tracking-wider uppercase">{t('status.peak')}</span>
          {format(Math.max(0, ...peaks))}
        </span>
      </div>
      <div className="mt-1">{chart}</div>
    </section>
  )
}
