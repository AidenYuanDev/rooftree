import type { ServerStatus, StatusColumns } from './schemas'

// The status page asks for the day and the last minutes once, then gets the samples and points after
// the last ones it has: pushed over its WebSocket, and asked for (?since=&recentSince=) now and then in
// case that is down. Those are added to it, the ones it has already left out (both ways may bring one,
// and the first push repeats a few), and what is older than the window before the newest goes: a day of
// samples (in seconds), five minutes of points (in milliseconds)
export const statusWindow = 24 * 60 * 60
export const recentWindow = 5 * 60 * 1000

function mergeColumns(before: StatusColumns, next: StatusColumns, window: number): StatusColumns {
  const keys = Object.keys(next) as (keyof StatusColumns)[]
  const had = before.at.at(-1) ?? -Infinity
  const fresh = next.at.findIndex((time) => time > had)
  const from = fresh === -1 ? next.at.length : fresh
  const at = [...before.at, ...next.at.slice(from)]
  const newest = at.at(-1) ?? 0
  const first = Math.max(
    0,
    at.findIndex((time) => time > newest - window),
  )
  return Object.fromEntries(keys.map((key) => [key, [...before[key], ...next[key].slice(from)].slice(first)])) as StatusColumns
}

export function mergeStatus(before: ServerStatus | undefined, next: ServerStatus): ServerStatus {
  if (!before) return next
  // Restarted meanwhile: the server's day starts over, so does the page's
  if (next.now.uptime < before.now.uptime) return next
  return {
    ...next,
    series: mergeColumns(before.series, next.series, statusWindow),
    recent: mergeColumns(before.recent, next.recent, recentWindow),
  }
}

// "3 天 4 小时", "2 h 5 min", "1 d": the biggest unit and the ones after it, parts in all, the 0s at
// the end left out ("2 h 0 min 9 s" keeps its minutes)
export function formatUptime(seconds: number, lang: 'zh' | 'en', parts = 2): string {
  const units: [number, string, string][] = [
    [86400, ' 天', ' d'],
    [3600, ' 小时', ' h'],
    [60, ' 分钟', ' min'],
    [1, ' 秒', ' s'],
  ]
  const total = Math.max(0, Math.floor(seconds))
  const found = units.findIndex(([size]) => total >= size)
  // 0: in seconds
  const index = found === -1 ? units.length - 1 : found
  const name = (unit: [number, string, string]) => (lang === 'zh' ? unit[1] : unit[2])
  const unit = units[index]!
  const counts = [Math.floor(total / unit[0])]
  for (let i = index + 1; i < units.length && counts.length < parts; i++) counts.push(Math.floor((total % units[i - 1]![0]) / units[i]![0]))
  while (counts.length > 1 && counts.at(-1) === 0) counts.pop()
  return counts.map((count, i) => `${count}${name(units[index + i]!)}`).join(' ')
}

// "0 B/s", "512 B/s", "1.5 KiB/s", "12 MiB/s": a rate in bytes a second
export function formatRate(bytes: number): string {
  const units = ['B/s', 'KiB/s', 'MiB/s', 'GiB/s']
  let value = Math.max(0, bytes)
  let unit = 0
  while (value >= 1024 && unit < units.length - 1) {
    value /= 1024
    unit++
  }
  const digits = unit === 0 || value >= 10 ? 0 : 1
  return `${value.toFixed(digits)} ${units[unit]}`
}

// A sample's time of day, in the reader's zone (the page renders in the browser only); with the seconds
// for the numbers now, which change every few
export function formatTime(at: number, lang: string, seconds = false) {
  return new Intl.DateTimeFormat(lang === 'zh' ? 'zh-CN' : 'en-US', {
    hour: '2-digit',
    minute: '2-digit',
    ...(seconds ? { second: '2-digit' } : {}),
    hour12: false,
  }).format(new Date(at * 1000))
}

// The runs of samples without a gap: a restart, or a hang, breaks the line instead of bridging it
export function runs(at: number[], interval: number): [number, number][] {
  const result: [number, number][] = []
  let start = 0
  for (let i = 1; i <= at.length; i++) {
    if (i === at.length || at[i]! - at[i - 1]! > interval * 3) {
      if (i > start) result.push([start, i])
      start = i
    }
  }
  return result
}
