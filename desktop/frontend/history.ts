import type { Config, Result } from './native'

export const historyKey = 'collision-bench.history.v1'
export const labels = { wails: 'Wails / Go', tauri: 'Tauri / Rust' }
export type Row = Result & { id: string; date: string; source: 'desktop' | 'headless'; roundTripMs?: number }

export function sameConfig(a: Config, b: Config) {
  return a.entities === b.entities && a.steps === b.steps && a.warmup === b.warmup && a.workers === b.workers
}

export function readRows(json: string): Row[] {
  const data: unknown = JSON.parse(json)
  if (typeof data !== 'object' || data === null || !('version' in data) || data.version !== 1 ||
      !('runs' in data) || !Array.isArray(data.runs)) {
    throw new Error('Select a Collision Bench results JSON file.')
  }
  return data.runs.filter(isRow).slice(0, 500)
}

function isRow(value: unknown): value is Row {
  if (typeof value !== 'object' || !value) return false
  const row = value as Partial<Row>
  const config = row.config
  const numbers = [row.activeWorkers, row.elapsedMs, row.meanMs, row.p50Ms, row.p95Ms, row.gridMs,
    row.updatesPerSec, row.candidates, row.contacts, row.workers, config?.entities, config?.steps,
    config?.warmup, config?.workers]
  return (
    (row.backend === 'wails' || row.backend === 'tauri') && row.workingSet === 'mixed-shapes-v1' &&
    typeof row.id === 'string' && typeof row.date === 'string' && Number.isFinite(Date.parse(row.date)) &&
    (row.source === 'desktop' || row.source === 'headless') &&
    typeof row.fingerprint === 'string' && /^[a-f0-9]{8}$/.test(row.fingerprint) &&
    numbers.every((n) => typeof n === 'number' && Number.isFinite(n) && n >= 0) &&
    (row.roundTripMs === undefined || (typeof row.roundTripMs === 'number' && Number.isFinite(row.roundTripMs)))
  )
}

export function mergeRows(incoming: Row[], prior: Row[]) {
  const rows = new Map<string, Row>()
  for (const row of [...incoming, ...prior]) {
    if (!rows.has(row.id)) rows.set(row.id, row)
  }
  return [...rows.values()].sort((a, b) => Date.parse(b.date) - Date.parse(a.date)).slice(0, 500)
}

export function saveFile(name: string, text: string, type: string) {
  const url = URL.createObjectURL(new Blob([text], { type }))
  const link = document.createElement('a')
  link.href = url
  link.download = name
  link.click()
  setTimeout(() => URL.revokeObjectURL(url), 1000)
}
