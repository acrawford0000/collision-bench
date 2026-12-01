package physics

import (
	"encoding/binary"
	"errors"
	"math"
	"slices"
	"sync"
	"time"
)

const (
	StartingEntities = 4000
	frameHeader      = 12
	frameStride      = 6
	maxVisible       = 20_000
)

type SceneConfig struct {
	Entities int  `json:"entities"`
	Workers  int  `json:"workers"`
	Running  bool `json:"running"`
	Reset    bool `json:"reset"`
}

type Pointer struct {
	Kind  int     `json:"kind"`
	X     float32 `json:"x"`
	Y     float32 `json:"y"`
	Slop  float32 `json:"slop"`
	Limit int     `json:"limit"`
}

type Live struct {
	mu          sync.Mutex
	world       *world
	resolver    *resolver
	workers     int
	running     bool
	bench       bool
	samples     [64]time.Duration
	last        time.Duration
	mean, p95   float32
	rate        float32
	contacts    uint64
	revision    uint32
	rateStart   time.Duration
	rateSteps   int
	sampleCount int
	stop        chan struct{}
	done        chan struct{}
}

func StartLive() *Live {
	w := newWorld(StartingEntities)
	workers := activeWorkers(StartingEntities, DefaultConfig().Workers)
	l := &Live{world: w, resolver: makeResolver(w, workers), workers: workers, running: true,
		stop: make(chan struct{}), done: make(chan struct{})}
	go l.run()
	return l
}

func (l *Live) run() {
	defer close(l.done)
	ticker := time.NewTicker(time.Second / 120)
	defer ticker.Stop()
	for {
		select {
		case <-l.stop:
			return
		case <-ticker.C:
			l.mu.Lock()
			if l.running && !l.bench {
				l.step()
			}
			l.mu.Unlock()
		}
	}
}

func (l *Live) Close() {
	close(l.stop)
	<-l.done
	l.resolver.close()
}

func (l *Live) Benchmark(config Config) (Result, error) {
	l.mu.Lock()
	if l.bench {
		l.mu.Unlock()
		return Result{}, errors.New("a benchmark is already running")
	}
	l.bench = true
	l.world.held.index = -1
	l.revision++
	l.mu.Unlock()
	defer func() {
		l.mu.Lock()
		l.bench = false
		l.resetTimers()
		l.mu.Unlock()
	}()
	return Measure(config)
}

func (l *Live) resetTimers() {
	l.sampleCount, l.rateSteps = 0, 0
	l.mean, l.p95, l.rate = 0, 0, 0
	l.last = 0
	l.rateStart = monotonic()
}

func (l *Live) Configure(c SceneConfig) error {
	if err := (Config{Entities: c.Entities, Steps: 1, Workers: c.Workers}).Validate(); err != nil {
		return err
	}
	l.mu.Lock()
	defer l.mu.Unlock()
	if l.bench {
		return errors.New("a benchmark is already running")
	}
	workers := activeWorkers(c.Entities, c.Workers)
	if c.Reset || c.Entities != len(l.world.bodies) || workers != l.workers {
		l.resolver.close()
		if c.Reset {
			l.world = newWorld(c.Entities)
		} else if c.Entities != len(l.world.bodies) {
			l.world.resize(c.Entities)
		}
		l.resolver = makeResolver(l.world, workers)
		l.workers = workers
	}
	l.running = c.Running
	l.world.held.index = -1
	l.revision++
	l.resetTimers()
	return nil
}

func (l *Live) SingleStep() {
	l.mu.Lock()
	defer l.mu.Unlock()
	if !l.running && !l.bench {
		l.step()
	}
}

func (l *Live) step() {
	l.revision++
	begin := monotonic()
	w := l.world
	w.applyDrag()
	w.buildGrid()
	result := l.resolver.step(w)
	end := monotonic()
	l.contacts = result.contacts / 2
	l.last = end - begin
	l.samples[l.sampleCount%len(l.samples)] = l.last
	l.sampleCount++
	l.rateSteps++
	if l.rateStart == 0 {
		l.rateStart = begin
	}
	if span := end - l.rateStart; span >= 250*time.Millisecond {
		n := min(l.sampleCount, len(l.samples))
		sorted := l.samples
		slices.Sort(sorted[:n])
		var sum time.Duration
		for _, duration := range sorted[:n] {
			sum += duration
		}
		l.mean = float32(milliseconds(sum) / float64(n))
		l.p95 = float32(milliseconds(sorted[(n*95+99)/100-1]))
		l.rate = float32(float64(l.rateSteps) / span.Seconds())
		l.rateStart, l.rateSteps = end, 0
	}
}

func (l *Live) Pointer(p Pointer) {
	l.mu.Lock()
	defer l.mu.Unlock()
	if l.bench {
		return
	}
	w := l.world
	target := vec{clamp(p.X, -0.1, 1.1) * w.size, clamp(p.Y, -0.1, 1.1) * w.size}
	switch p.Kind {
	case 0:
		l.revision++
		w.grab(target, clamp(p.Slop, 0, 0.035)*w.size, p.Limit)
	case 1:
		w.held.target = target
		if !l.running && w.held.index >= 0 {
			l.step()
		}
	case 2:
		l.revision++
		w.held.index = -1
	}
}

func (w *world) grab(target vec, slop float32, limit int) {
	n := len(w.bodies)
	visible := min(n, maxVisible, max(0, limit))
	w.held.index = -1
	best := float32(math.Inf(1))
	for slot := range visible {
		i := slot * n / visible
		p := w.current.poses[i]
		delta := target.sub(p.p)
		res := delta.dot(delta)
		r := w.bodies[i].radius
		if bound := max(slop, r); res > bound*bound || res >= best {
			continue
		}
		local := vec{delta.dot(p.axis), delta.dot(p.axis.tangent())}
		if res > slop*slop && !hit(w.bodies[i], local) {
			continue
		}
		best = res
		w.held = drag{i, local, target}
	}
}

func hit(b body, p vec) bool {
	switch b.kind {
	case 1:
		return p.x >= -boxX*b.radius && p.x <= boxX*b.radius &&
			p.y >= -boxY*b.radius && p.y <= boxY*b.radius
	case 2:
		edge := b.radius * 0.5
		return p.y <= edge && p.dot(vec{sin60, -0.5}) <= edge && p.dot(vec{-sin60, -0.5}) <= edge
	default:
		return p.dot(p) <= b.radius*b.radius
	}
}

func (w *world) applyDrag() {
	i := w.held.index
	if i < 0 {
		return
	}
	p, m, b := w.current.poses[i], &w.current.motions[i], w.bodies[i]
	arm := w.held.local.rotate(p.axis)
	velocity := m.v.add(arm.tangent().mul(m.spin))
	accel := w.held.target.sub(p.p.add(arm)).mul(78).sub(velocity.mul(13))
	accel.x, accel.y = clamp(accel.x, -2000, 2000), clamp(accel.y, -2000, 2000)
	m.v = m.v.add(accel.mul(dt))
	m.spin += arm.cross(accel) * (b.inverseInertia / b.inverseMass) * (dt * 0.4)
}

func (l *Live) Frame(limit int, after *uint32) []byte {
	l.mu.Lock()
	defer l.mu.Unlock()
	w := l.world
	n := len(w.bodies)
	visible := min(n, maxVisible, max(0, limit))
	poses := visible
	if after != nil && *after == l.revision {
		poses = 0
	}
	frame := make([]byte, (frameHeader+poses*frameStride)*4)
	write := func(i int, v float32) { binary.LittleEndian.PutUint32(frame[i*4:], math.Float32bits(v)) }
	values := [...]float32{w.size, float32(n), float32(visible), float32(milliseconds(l.last)),
		l.mean, l.p95, l.rate, float32(l.workers), float32(l.contacts), float32(w.tick)}
	for i, value := range values {
		write(i, value)
	}
	binary.LittleEndian.PutUint32(frame[10*4:], l.revision)
	for slot := range poses {
		i := slot * n / visible
		p, b := w.current.poses[i], w.bodies[i]
		kind := b.kind
		if i == w.held.index {
			kind += 3
		}
		start := frameHeader + slot*frameStride
		for component, value := range [...]float32{p.p.x, p.p.y, b.radius, p.axis.x, p.axis.y, float32(kind)} {
			write(start+component, value)
		}
	}
	return frame
}
