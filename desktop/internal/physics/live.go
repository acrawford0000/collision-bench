package physics

import (
	"encoding/binary"
	"errors"
	"fmt"
	"math"
	"slices"
	"sync"
	"time"
)

const (
	StartingEntities          = 4000
	frameHeader               = 12
	frameStride               = 6
	frameTick                 = 9
	frameRevision             = 10
	frameVersion              = 11
	integerTickVersion uint32 = 1
	maxVisible                = 20_000
)

type SceneConfig struct {
	Entities int  `json:"entities"`
	Workers  int  `json:"workers"`
	Running  bool `json:"running"`
	Reset    bool `json:"reset"`
}

type PointerKind int

const (
	pointerDown PointerKind = iota
	pointerMove
	pointerUp
)

type Pointer struct {
	Kind  PointerKind `json:"kind"`
	X     float32     `json:"x"`
	Y     float32     `json:"y"`
	Slop  float32     `json:"slop"`
	Limit int         `json:"limit"`
}

type Live struct {
	mu          sync.Mutex
	frameMu     sync.Mutex
	framePoses  [][frameStride]float32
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
			l.contacts = 0
		} else if c.Entities != len(l.world.bodies) {
			l.world.resize(c.Entities)
			l.contacts = 0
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

func (l *Live) Pointer(p Pointer) error {
	if p.Kind < pointerDown || p.Kind > pointerUp {
		return fmt.Errorf("invalid pointer kind %d", p.Kind)
	}
	l.mu.Lock()
	defer l.mu.Unlock()
	if l.bench {
		return nil
	}
	w := l.world
	target := vec{clamp(p.X, -0.1, 1.1) * w.size, clamp(p.Y, -0.1, 1.1) * w.size}
	switch p.Kind {
	case pointerDown:
		l.revision++
		w.grab(target, clamp(p.Slop, 0, 0.035)*w.size, p.Limit)
	case pointerMove:
		w.held.target = target
		if !l.running && w.held.index >= 0 {
			l.step()
		}
	case pointerUp:
		l.revision++
		w.held.index = -1
	}
	return nil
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
	limit = min(maxVisible, max(0, limit))
	l.frameMu.Lock()
	defer l.frameMu.Unlock()
	l.framePoses = slices.Grow(l.framePoses[:0], limit)

	l.mu.Lock()
	w := l.world
	n := len(w.bodies)
	visible := min(n, limit)
	values := [...]float32{w.size, float32(n), float32(visible), float32(milliseconds(l.last)),
		l.mean, l.p95, l.rate, float32(l.workers), float32(l.contacts)}
	tick := w.tick
	revision := l.revision
	poses := l.framePoses
	if visible != 0 && (after == nil || *after != revision) {
		poses = poses[:visible]
		// Advance by n / visible, carrying the remainder to match grab's sampling.
		stride, remainder := n/visible, n%visible
		index, carry := 0, 0
		for slot := range poses {
			p, b := w.current.poses[index], w.bodies[index]
			kind := b.kind
			if index == w.held.index {
				kind += 3
			}
			poses[slot] = [frameStride]float32{p.p.x, p.p.y, b.radius, p.axis.x, p.axis.y, float32(kind)}
			index += stride
			carry += remainder
			if carry >= visible {
				index++
				carry -= visible
			}
		}
	}
	l.mu.Unlock()

	frame := make([]byte, (frameHeader+len(poses)*frameStride)*4)
	for i, value := range values {
		binary.LittleEndian.PutUint32(frame[i*4:], math.Float32bits(value))
	}
	binary.LittleEndian.PutUint32(frame[frameTick*4:], tick)
	binary.LittleEndian.PutUint32(frame[frameRevision*4:], revision)
	binary.LittleEndian.PutUint32(frame[frameVersion*4:], integerTickVersion)
	tail := frame[frameHeader*4:]
	for _, pose := range poses {
		for component, value := range pose {
			binary.LittleEndian.PutUint32(tail[component*4:], math.Float32bits(value))
		}
		tail = tail[frameStride*4:]
	}
	return frame
}
