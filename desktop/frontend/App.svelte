<script lang="ts">
  import { onMount, tick } from 'svelte'
  import { connect } from './native'
  import type { Config, Info, Native, Pointer } from './native'
  import { createRenderer, headerFloats, strideFloats } from './renderer'
  import type { Renderer } from './renderer'
  import { historyKey, labels, mergeRows, readRows, sameConfig, saveFile } from './history'
  import type { Row } from './history'

  const fmt = new Intl.NumberFormat('en-US')
  const count = (value: number) => fmt.format(value)
  const ms = (value: number) => value > 0 ? value.toFixed(value < 1 ? 3 : 2) : '—'
  const maxEntities = 1_000_000
  const minEntities = 100
  const statsPeriod = 250
  const valid = (value: number | undefined, min: number, max: number): value is number =>
    typeof value === 'number' && Number.isInteger(value) && value >= min && value <= max

  let native: Native | undefined
  let info = $state<Info>()
  let canvas: HTMLCanvasElement
  let fileInput: HTMLInputElement
  let renderer: Renderer | undefined
  let renderKind = $state('')
  let error = $state('')
  let notice = $state('')
  let entities = $state(4000)
  let target = $state<number | undefined>(4000)
  let workerLimit = $state(8)
  let running = $state(true)
  let renderLimit = $state(6000)
  let warmup = $state<number | undefined>(10)
  let steps = $state<number | undefined>(60)
  let ceiling = $state<number | undefined>(160_000)
  let busy = $state<'' | 'run' | 'sweep' | 'bridge'>('')
  let changing = $state(false)
  let abortSweep = $state(false)
  let progress = $state('')
  let bridge = $state<{ median: number; p95: number }>()
  let metrics = $state({ visible: 0, last: 0, mean: 0, p95: 0, hz: 0, active: 0, contacts: 0, fps: 0, fresh: 0, interval: 0 })
  let rows = $state<Row[]>([])
  let selectedId = $state('')
  const selected = $derived(rows.find((row) => row.id === selectedId) ?? rows[0])
  const peer = $derived(selected && rows.find((row) =>
    row.backend !== selected.backend && row.source === selected.source &&
    row.workingSet === selected.workingSet && sameConfig(row.config, selected.config)))

  let raf = 0
  let disposed = false
  let frameRequest: Promise<void> | undefined
  let pointerRequest: Promise<void> | undefined
  let pointerQueue: Pointer[] = []
  let captured: number | undefined
  let latest: Float32Array | undefined
  let metadata: Float32Array | undefined
  let revision: number | undefined
  let sceneGeneration = 0
  let receivedAt = 0
  let blendPeriod = 0
  let needsFrame = true
  let nextStats = 0
  let frameChanged = false
  let frameFailed = false
  let resizeWidth: number | undefined
  let periodStart = 0
  let lastDraw = 0
  let draws = 0
  let snapshots = 0
  const intervals: number[] = []

  onMount(() => {
    try {
      rows = readRows(localStorage.getItem(historyKey) ?? '{"version":1,"runs":[]}')
    } catch { /* Stored results are optional. */ }

    let observer: ResizeObserver | undefined
    const start = async () => {
      try {
        renderer = createRenderer(canvas)
        renderKind = renderer.kind
        observer = new ResizeObserver(([entry]) => {
          resizeWidth = entry.contentRect.width
        })
        observer.observe(canvas)
        const adapter = await connect()
        const metadata = await adapter.info()
        if (disposed) return
        native = adapter
        info = metadata
        workerLimit = Math.min(8, metadata.workers)
        periodStart = performance.now()
        raf = requestAnimationFrame(update)
      } catch (e) { report(e) }
    }
    void start()
    return () => {
      disposed = true
      cancelAnimationFrame(raf)
      observer?.disconnect()
      renderer?.destroy()
    }
  })

  function report(e: unknown) {
    error = e instanceof Error ? e.message : typeof e === 'string' ? e : String(e)
  }

  function update(now: number) {
    raf = 0
    if (!native || busy || disposed) return
    raf = requestAnimationFrame(update)
    if (document.hidden) { lastDraw = 0; return }
    if (resizeWidth !== undefined) {
      renderer?.resize(resizeWidth)
      resizeWidth = undefined
      frameChanged = true
    }
    const limit = renderLimit
    if (!changing && !frameRequest && !frameFailed &&
        (needsFrame || running && (limit > 0 || now >= nextStats))) {
      if (!limit) nextStats = now + statsPeriod
      needsFrame = false
      frameRequest = pull(native, limit)
    }
    if (frameChanged || running && !changing && limit > 0 && latest?.[2]) {
      const blend = running && captured === undefined && blendPeriod > 0
        ? Math.min(1, Math.max(0, (now - receivedAt) / blendPeriod)) : 1
      renderer?.draw(limit ? latest : undefined, blend)
      frameChanged = false
      if (running && !changing && limit && latest?.[2]) {
        if (lastDraw) intervals.push(now - lastDraw)
        lastDraw = now
        draws++
      }
    }
    if (metadata && now - periodStart >= 500) {
      const elapsed = now - periodStart
      const sorted = intervals.sort((a, b) => a - b)
      metrics = {
        visible: metadata[2], last: metadata[3], mean: metadata[4], p95: metadata[5], hz: metadata[6],
        active: metadata[7], contacts: metadata[8], fps: draws * 1000 / elapsed,
        fresh: snapshots * 1000 / elapsed, interval: sorted[Math.ceil(sorted.length * 0.95) - 1] ?? 0,
      }
      periodStart = now
      draws = snapshots = intervals.length = 0
    }
  }

  async function pull(adapter: Native, limit: number) {
    const generation = sceneGeneration
    try {
      const bytes = await adapter.frame(limit, revision)
      if (generation !== sceneGeneration || disposed) return
      const frame = new Float32Array(bytes)
      const shown = frame[2]
      const version = frame.length >= headerFloats ? new DataView(bytes).getUint32(10 * 4, true) : undefined
      const hasPoses = frame.length > headerFloats
      if (frame.length < headerFloats || !valid(shown, 0, limit) ||
          (hasPoses ? !shown || frame.length !== headerFloats + shown * strideFloats : shown > 0 && version !== revision)) {
        throw new Error('The native backend returned an invalid frame.')
      }
      metadata = frame
      if (!hasPoses) return
      const now = performance.now()
      const sameScene = latest && frame[0] === latest[0] && frame[1] === latest[1] &&
        frame[2] === latest[2] && frame[9] > latest[9] && receivedAt > 0
      const spacing = Math.max(1, Math.min(80, now - receivedAt))
      blendPeriod = sameScene ? (blendPeriod ? blendPeriod * 0.75 + spacing * 0.25 : spacing) : 0
      receivedAt = now
      latest = frame
      revision = version
      frameChanged = true
      snapshots++
    } catch (e) {
      if (generation === sceneGeneration && !disposed) {
        frameFailed = true
        report(e)
      }
    } finally { frameRequest = undefined }
  }

  async function configure(next: number, active: boolean, reset = false, workers = workerLimit) {
    if (!native || changing || busy) return
    changing = true
    sceneGeneration++
    captured = undefined
    pointerQueue = []
    error = ''
    try {
      await Promise.all([frameRequest, pointerRequest])
      const discard = reset || next !== entities
      await native.configure({ entities: next, running: active, reset, workers })
      entities = next
      target = next
      running = active
      workerLimit = workers
      refresh(discard)
    } catch (e) { report(e) }
    finally { changing = false }
  }

  function refresh(discard = false) {
    sceneGeneration++
    if (discard) {
      latest = metadata = undefined
      revision = undefined
    }
    frameFailed = false
    frameChanged = true
    needsFrame = true
    receivedAt = blendPeriod = lastDraw = 0
    nextStats = 0
    if (!raf && !busy && !disposed) raf = requestAnimationFrame(update)
  }

  function setRenderLimit(event: Event) {
    if (captured !== undefined) {
      captured = undefined
      pointerQueue.push({ kind: 2, x: 0, y: 0, slop: 0, limit: renderLimit })
      flushPointer()
    }
    renderLimit = Number((event.currentTarget as HTMLSelectElement).value)
    refresh(true)
  }

  async function oneStep() {
    if (!native || busy || changing || running) return
    changing = true
    try {
      await Promise.all([frameRequest, pointerRequest])
      await native.step()
      refresh()
    } catch (e) { report(e) }
    finally { changing = false }
  }

  function pointer(event: PointerEvent, kind: 0 | 1 | 2) {
    if (!native || busy || changing || !renderLimit || !latest?.[2]) return
    if (kind === 0) {
      if (event.button !== 0 || captured !== undefined) return
      captured = event.pointerId
      canvas.setPointerCapture(event.pointerId)
    } else if (captured !== event.pointerId) return
    if (kind === 2) captured = undefined
    const rect = canvas.getBoundingClientRect()
    const sample: Pointer = { kind, x: (event.clientX - rect.left) / rect.width,
      y: (event.clientY - rect.top) / rect.height, slop: 5 / rect.width, limit: renderLimit }
    const queueEnd = pointerQueue.length - 1
    if (kind === 1 && pointerQueue[queueEnd]?.kind === 1) pointerQueue[queueEnd] = sample
    else pointerQueue.push(sample)
    flushPointer()
  }

  function flushPointer() {
    if (!native || pointerRequest || !pointerQueue.length) return
    const event = pointerQueue.shift()!
    pointerRequest = native.pointer(event).then(() => { needsFrame = true }).catch(report).finally(() => {
      pointerRequest = undefined
      flushPointer()
    })
  }

  function store(next: Row[]) {
    rows = mergeRows(next, rows)
    try { localStorage.setItem(historyKey, JSON.stringify({ version: 1, runs: rows })) }
    catch { notice = 'Results are in memory. Export them to keep a copy.' }
  }

  async function benchmark(sweep: boolean) {
    if (!native || !info || busy || changing || !valid(steps, 1, 1000) || !valid(warmup, 0, 120)) return
    const adapter = native
    const maximum = sweep && valid(ceiling, entities, maxEntities) ? ceiling : entities
    const first = entities
    const config = { entities: first, steps, warmup, workers: workerLimit }
    const loads = [first]
    while (loads.at(-1)! < maximum) loads.push(Math.min(maximum, loads.at(-1)! * 2))
    busy = sweep ? 'sweep' : 'run'
    abortSweep = false
    error = notice = ''
    captured = undefined
    pointerQueue = []
    await tick()
    try {
      await Promise.all([frameRequest, pointerRequest])
      await adapter.configure({ entities: first, workers: workerLimit, running: false, reset: false })
      for (const [i, n] of loads.entries()) {
        if (abortSweep) break
        progress = `${count(n)} bodies · ${i + 1}/${loads.length}`
        await tick()
        await new Promise<void>((resolve) => requestAnimationFrame(() => resolve()))
        const start = performance.now()
        const result = await adapter.run({ ...config, entities: n })
        const row: Row = { ...result, id: crypto.randomUUID(), date: new Date().toISOString(),
          roundTripMs: performance.now() - start, source: 'desktop' }
        selectedId = row.id
        store([row])
      }
      notice = abortSweep ? 'Sweep stopped. Completed points were saved.' : 'Benchmark complete.'
    } catch (e) { report(e) }
    finally {
      try { await adapter.configure({ entities: first, workers: workerLimit, running, reset: false }) }
      catch (e) { report(e) }
      busy = progress = ''
      periodStart = performance.now()
      lastDraw = draws = snapshots = intervals.length = 0
      refresh()
    }
  }

  async function testBridge() {
    if (!native || busy || changing) return
    const adapter = native
    busy = 'bridge'
    error = notice = ''
    try {
      await frameRequest
      await adapter.configure({ entities, workers: workerLimit, running: false, reset: false })
      const replies: number[] = []
      for (let i = 0; i < 45; i++) {
        const start = performance.now()
        if (await adapter.ping(i) !== i) throw new Error('The native echo returned an unexpected value.')
        if (i >= 5) replies.push(performance.now() - start)
      }
      replies.sort((a, b) => a - b)
      bridge = { median: replies[19], p95: replies[37] }
    } catch (e) { report(e) }
    finally {
      try { await adapter.configure({ entities, workers: workerLimit, running, reset: false }) }
      catch (e) { report(e) }
      busy = ''
      refresh()
    }
  }

  async function importRuns(event: Event) {
    const input = event.currentTarget as HTMLInputElement
    const file = input.files?.[0]
    if (!file) return
    error = notice = ''
    try {
      const imported = readRows(await file.text())
      if (!imported.length) throw new Error('The file contained no physics results for this version.')
      store(imported)
      notice = `Loaded ${count(imported.length)} results.`
    } catch (e) { report(e) }
    finally { input.value = '' }
  }

  function exportCSV() {
    const fields = 'backend,source,date,entities,steps,warmup,workers,active_workers,mean_ms,p50_ms,p95_ms,grid_ms,updates_per_sec,contacts,candidates,fingerprint,desktop_wall_ms'
    const lines = rows.map((r) => [r.backend, r.source, new Date(r.date).toISOString(), r.config.entities, r.config.steps, r.config.warmup,
      r.config.workers, r.activeWorkers, r.meanMs, r.p50Ms, r.p95Ms, r.gridMs, r.updatesPerSec, r.contacts,
      r.candidates, r.fingerprint, r.roundTripMs ?? ''].join(','))
    saveFile('collision-bench.csv', [fields, ...lines].join('\n'), 'text/csv')
  }
</script>

<svelte:head>
  <title>Collision Bench{info ? ` | ${labels[info.backend]}` : ''}</title>
</svelte:head>

<header class="topbar">
  <div class="brand"><span class="logo" aria-hidden="true"><i></i><i></i><i></i></span><h1>Collision Bench</h1></div>
  <div class="backend" data-backend={info?.backend}>
    <span class="dot"></span>{info ? labels[info.backend] : 'Native backend'}<span class="version">{info?.backend === 'wails' ? 'v3' : info?.backend === 'tauri' ? 'v2' : ''}</span>
  </div>
</header>

<main>
  <div class="metrics" aria-label="Live metrics">
    <div><span>Entities</span><strong data-testid="entity-count">{count(entities)}</strong><small>{renderLimit ? `${count(metrics.visible)} drawn` : 'Rendering off'}</small></div>
    <div><span>Render FPS</span><strong data-testid="render-fps">{busy || !running || !renderLimit || !metrics.fps ? '—' : metrics.fps.toFixed(0)}<em>fps</em></strong><small>{renderKind || 'Webview renderer'}{!busy && running && renderLimit && metrics.fresh ? ' · ' + metrics.fresh.toFixed(0) + ' fresh poses/s' : ''}</small></div>
    <div><span>Frame time</span><strong>{busy || !running || !renderLimit ? '—' : ms(metrics.interval)}<em>ms</em></strong><small>Render interval · P95</small></div>
    <div><span>Physics step</span><strong data-testid="native-step">{busy ? '—' : ms(metrics.last)}<em>ms</em></strong><small>{metrics.p95 > 0 && !busy ? `P95 ${ms(metrics.p95)} · Mean ${ms(metrics.mean)} ms` : 'Native solver'}</small></div>
    <div><span>Physics rate</span><strong>{busy || !running || !metrics.hz ? '—' : metrics.hz.toFixed(0)}<em>Hz</em></strong><small>{metrics.active ? `${metrics.active} active workers` : '120 Hz target'}</small></div>
  </div>

  {#if error}<div class="alert" role="alert">{error}</div>{/if}

  <div class="workbench">
    <section class="panel arena-panel" aria-label="Simulation">
      <div class="panel-head">
        <div><h2>Simulation</h2><p>Drag a body to pull it through the others.</p></div>
        <span class="status" class:live={running && !busy}><span class="dot"></span>{busy ? 'Measuring' : running ? 'Live' : 'Paused'}</span>
      </div>
      <div class="arena-field">
        <div class="arena">
          <canvas bind:this={canvas} aria-label="Draggable physics bodies"
            onpointerdown={(e) => pointer(e, 0)} onpointermove={(e) => pointer(e, 1)}
            onpointerup={(e) => pointer(e, 2)} onpointercancel={(e) => pointer(e, 2)}
            onlostpointercapture={(e) => pointer(e, 2)}></canvas>
          {#if !renderLimit || busy}
            <div class="arena-message"><strong>{busy ? progress || 'Measuring' : 'Rendering off'}</strong><span>{busy ? 'Native benchmark in progress' : 'Physics continues in the background'}</span></div>
          {/if}
        </div>
      </div>
      <div class="arena-foot">
        <div class="legend"><span><i class="circle"></i> Circle</span><span><i class="box"></i> Box</span><span><i class="triangle"></i> Triangle</span></div>
        <span>{count(metrics.contacts)} contacts / step</span>
      </div>
    </section>

    <aside class="controls">
      <section class="panel control-panel">
        <h2>Scene controls</h2>
        <div class="controls-body">
          <div class="toolbar">
            <button class="primary" disabled={!info || !!busy || changing} onclick={() => configure(entities, !running)}>{running ? 'Pause' : 'Resume'}</button>
            <button disabled={!info || running || !!busy || changing} onclick={oneStep}>Step</button>
            <button disabled={!info || !!busy || changing} onclick={() => configure(entities, running, true)}>Reset</button>
          </div>
          <label for="entities">Entity count</label>
          <div class="input-action">
            <input id="entities" type="number" min={minEntities} max={maxEntities} step="1" bind:value={target} disabled={!!busy}/>
            <button disabled={!info || !!busy || changing || !valid(target, minEntities, maxEntities) || target === entities}
              onclick={() => valid(target, minEntities, maxEntities) && configure(target, running)}>Apply</button>
          </div>
          <div class="toolbar quick">
            <button disabled={!info || !!busy || changing || entities === maxEntities} onclick={() => configure(Math.min(maxEntities, entities + 1000), running)}>+1,000</button>
            <button disabled={!info || !!busy || changing || entities === maxEntities} onclick={() => configure(Math.min(maxEntities, entities + 10000), running)}>+10,000</button>
            <button disabled={!info || !!busy || changing || entities === maxEntities} onclick={() => configure(Math.min(maxEntities, entities * 2), running)}>×2</button>
          </div>
          <div class="two-fields">
            <label>Workers
              <select value={workerLimit} disabled={!info || !!busy || changing} onchange={(e) => configure(entities, running, false, Number(e.currentTarget.value))}>
                {#each Array.from({ length: info?.workers ?? 8 }, (_, i) => i + 1) as worker}
                  <option value={worker}>{worker}</option>
                {/each}
              </select>
            </label>
            <label>Draw limit
              <select value={renderLimit} onchange={setRenderLimit} disabled={!!busy}>
                <option value={0}>Off</option>
                <option value={1000}>1,000</option>
                <option value={6000}>6,000</option>
                <option value={20000}>20,000</option>
              </select>
            </label>
          </div>
        </div>
      </section>

      <section class="panel control-panel bench-controls">
        <h2>Isolated benchmark</h2>
        <div class="controls-body">
          <p>Run the same mixed-shape scene with the live view suspended.</p>
          <div class="two-fields">
            <label>Measured steps <input type="number" min="1" max="1000" bind:value={steps} disabled={!!busy}/></label>
            <label>Warm-up steps <input type="number" min="0" max="120" bind:value={warmup} disabled={!!busy}/></label>
          </div>
          <button class="primary full" disabled={!info || !!busy || changing || !valid(steps, 1, 1000) || !valid(warmup, 0, 120)}
            onclick={() => benchmark(false)}>Benchmark {count(entities)} bodies</button>
          <label for="ceiling">Sweep ceiling</label>
          <div class="input-action">
            <input id="ceiling" type="number" min={entities} max={maxEntities} bind:value={ceiling} disabled={!!busy}/>
            {#if busy === 'sweep'}
              <button onclick={() => { abortSweep = true }} disabled={abortSweep}>{abortSweep ? 'Stopping…' : 'Stop sweep'}</button>
            {:else}
              <button disabled={!info || !!busy || changing || !valid(steps, 1, 1000) || !valid(warmup, 0, 120) ||
                !valid(ceiling, entities + 1, maxEntities)} onclick={() => benchmark(true)}>Sweep ×2</button>
            {/if}
          </div>
        </div>
      </section>
    </aside>
  </div>

  <section class="panel results" aria-label="Benchmark results">
    <div class="panel-head results-head">
      <div><h2>Benchmark results</h2><p>{notice || 'Import results from the other app to compare matching runs.'}</p></div>
      <div class="toolbar">
        <input class="hidden" type="file" accept="application/json,.json" bind:this={fileInput} onchange={importRuns} aria-label="Import benchmark results"/>
        <button onclick={() => fileInput.click()} disabled={!!busy}>Import JSON</button>
        <button onclick={() => saveFile('collision-bench.json', JSON.stringify({ version: 1, runs: rows }, null, 2), 'application/json')} disabled={!rows.length || !!busy}>Export JSON</button>
        <button onclick={exportCSV} disabled={!rows.length || !!busy}>CSV</button>
      </div>
    </div>
    {#if selected}
      <div class="result-focus">
        <div>
          <span class="muted">{labels[selected.backend]} · {count(selected.config.entities)} bodies · {selected.source}</span>
          <p><b>{(selected.updatesPerSec / 1e6).toFixed(2)}M</b> updates/s <span>·</span> <b>{ms(selected.p95Ms)} ms</b> P95</p>
          <small>{selected.config.steps} measured / {selected.config.warmup} warm-up · {selected.activeWorkers} active workers · {ms(selected.gridMs)} ms grid / step
            {selected.roundTripMs !== undefined ? ` · ${ms(selected.roundTripMs)} ms desktop wall time` : ''}</small>
        </div>
        {#if peer}
          <div class="comparison"><span class="muted">Matched with {labels[peer.backend]}</span>
            <p><b>{(peer.updatesPerSec / 1e6).toFixed(2)}M</b> updates/s <span>·</span> <b>{ms(peer.p95Ms)} ms</b> P95</p>
            <small>{selected.fingerprint === peer.fingerprint && selected.contacts === peer.contacts &&
              selected.candidates === peer.candidates ? 'Matching final state and collision counts' : 'Final state or collision counts differ'}</small>
          </div>
        {/if}
      </div>
      <div class="table-wrap">
        <table>
          <thead><tr><th scope="col">Backend</th><th scope="col">Entities</th><th scope="col">Workers</th><th scope="col">Mean</th><th scope="col">P50</th><th scope="col">P95</th><th scope="col">Updates/s</th><th scope="col">Contacts</th></tr></thead>
          <tbody>
            {#each rows as r (r.id)}
              <tr class:chosen={r.id === selected.id}>
                <th scope="row"><button class="row-select" onclick={() => { selectedId = r.id }}>{labels[r.backend]}</button></th>
                <td>{count(r.config.entities)}</td><td>{r.activeWorkers}</td><td>{ms(r.meanMs)} ms</td><td>{ms(r.p50Ms)} ms</td><td>{ms(r.p95Ms)} ms</td>
                <td>{(r.updatesPerSec / 1e6).toFixed(2)}M</td><td>{count(r.contacts)}</td>
              </tr>
            {/each}
          </tbody>
        </table>
      </div>
    {:else}
      <div class="empty">Run a benchmark to see native step times and throughput here.</div>
    {/if}
    <div class="bridge">
      <button disabled={!info || !!busy || changing} onclick={testBridge}>Measure IPC latency</button>
      <span>{bridge ? `P50 ${ms(bridge.median)} ms · P95 ${ms(bridge.p95)} ms · 40 echoes` : 'Tiny frontend-to-backend round trips'}</span>
    </div>
  </section>
</main>
