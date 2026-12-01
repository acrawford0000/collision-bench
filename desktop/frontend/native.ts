import { invoke, isTauri } from '@tauri-apps/api/core'

export type Backend = 'wails' | 'tauri'
export type Info = { backend: Backend; workers: number; workingSet: string }
export type Config = { entities: number; steps: number; warmup: number; workers: number }
export type SceneConfig = { entities: number; workers: number; running: boolean; reset: boolean }
export type Pointer = { kind: 0 | 1 | 2; x: number; y: number; slop: number; limit: number }
export type Result = Info & {
  config: Config
  activeWorkers: number
  elapsedMs: number
  meanMs: number
  p50Ms: number
  p95Ms: number
  gridMs: number
  updatesPerSec: number
  candidates: number
  contacts: number
  fingerprint: string
}

export type Native = {
  info(): Promise<Info>
  configure(config: SceneConfig): Promise<void>
  frame(limit: number, after?: number): Promise<ArrayBuffer>
  pointer(event: Pointer): Promise<void>
  step(): Promise<void>
  run(config: Config): Promise<Result>
  ping(token: number): Promise<number>
}

export async function connect(): Promise<Native> {
  if (isTauri()) {
    return {
      info: () => invoke('info'),
      configure: (config) => invoke('configure', { config }),
      frame: (limit, after) => invoke('frame', { limit, after }),
      pointer: (event) => invoke('pointer', { event }),
      step: () => invoke('step'),
      run: (config) => invoke('run', { config }),
      ping: (token) => invoke('ping', { token }),
    }
  }
  const host = window as Window & { _wails?: unknown }
  if (!host._wails && location.hostname !== 'wails.localhost' && location.protocol !== 'wails:') {
    throw new Error('Launch the Wails or Tauri desktop app to connect to its native simulation.')
  }
  const { Call } = await import('@wailsio/runtime')
  const service = 'collisionbench/internal/desktop.Service.'
  return {
    info: () => Call.ByName(service + 'Info'),
    configure: (config) => Call.ByName(service + 'Configure', config),
    frame: async (limit, after) => {
      const params = new URLSearchParams({ limit: String(limit) })
      if (after !== undefined) params.set('after', String(after))
      const response = await fetch(`/collision-frame/current?${params}`, { cache: 'no-store' })
      if (!response.ok) throw new Error(`Native frame request failed (${response.status}).`)
      return response.arrayBuffer()
    },
    pointer: (event) => Call.ByName(service + 'Pointer', event),
    step: () => Call.ByName(service + 'Step'),
    run: (config) => Call.ByName(service + 'Run', config),
    ping: (token) => Call.ByName(service + 'Ping', token),
  }
}
