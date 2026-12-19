// The status page's panel styles (components/status-panel.tsx), an instrument panel: solid surfaces,
// one cool accent, uppercase labels. The colours are app.css's .status-panels

export const statusStyle = {
  root: 'status-panels',
  panel: 'rounded-xl border border-[var(--status-border)] bg-[var(--status-panel)] shadow-sm',
  label: 'text-[11px] font-medium tracking-[0.14em] uppercase text-[var(--status-muted)]',
  value: 'text-[1.75rem] leading-none font-semibold tracking-tight tabular-nums',
  muted: 'text-[var(--status-muted)]',
}

// "12.5 KiB/s" → ["12.5", "KiB/s"]: the number big, its unit small
export function splitUnit(text: string): [string, string] {
  const space = text.lastIndexOf(' ')
  if (space !== -1) return [text.slice(0, space), text.slice(space + 1)]
  const percent = text.endsWith('%')
  return percent ? [text.slice(0, -1), '%'] : [text, '']
}
