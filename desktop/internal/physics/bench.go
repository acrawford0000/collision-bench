package physics

import (
	"errors"
	"fmt"
	"runtime"
	"slices"
	"sync"
	"time"
)

type Config struct {
	Entities int `json:"entities"`
	Steps    int `json:"steps"`
	Warmup   int `json:"warmup"`
	Workers  int `json:"workers"`
}

type Info struct {
	Backend    string `json:"backend"`
	Workers    int    `json:"workers"`
	WorkingSet string `json:"workingSet"`
}

type Result struct {
	Info
	Config        Config  `json:"config"`
	ActiveWorkers int     `json:"activeWorkers"`
	ElapsedMs     float64 `json:"elapsedMs"`
	MeanMs        float64 `json:"meanMs"`
	P50Ms         float64 `json:"p50Ms"`
	P95Ms         float64 `json:"p95Ms"`
	GridMs        float64 `json:"gridMs"`
	UpdatesPerSec float64 `json:"updatesPerSec"`
	Candidates    uint64  `json:"candidates"`
	Contacts      uint64  `json:"contacts"`
	Fingerprint   string  `json:"fingerprint"`
}

func GetInfo() Info {
	return Info{"wails", min(64, runtime.GOMAXPROCS(0)), "mixed-shapes-v1"}
}

func DefaultConfig() Config {
	return Config{20_000, 60, 10, min(8, GetInfo().Workers)}
}

func (c Config) Validate() error {
	switch {
	case c.Entities < 100 || c.Entities > 1_000_000:
		return errors.New("entities must be between 100 and 1,000,000")
	case c.Steps < 1 || c.Steps > 1_000:
		return errors.New("measured steps must be between 1 and 1,000")
	case c.Warmup < 0 || c.Warmup > 120:
		return errors.New("warm-up steps must be between 0 and 120")
	case c.Workers < 1 || c.Workers > GetInfo().Workers:
		return fmt.Errorf("workers must be between 1 and %d", GetInfo().Workers)
	}
	return nil
}

// Each goroutine owns a fixed range of the next component buffers. The
// current buffers and grid stay immutable until every goroutine has finished.
type resolver struct {
	wake      []chan struct{}
	done      sync.WaitGroup
	stopped   sync.WaitGroup
	counts    []counts
	mainStart int
}

func makeResolver(w *world, workers int) *resolver {
	r := &resolver{}
	if workers == 1 {
		return r
	}
	n := len(w.bodies)
	r.mainStart = (workers - 1) * n / workers
	r.counts = make([]counts, workers-1)
	r.wake = make([]chan struct{}, workers-1)
	r.stopped.Add(len(r.wake))
	for i := range r.wake {
		wake := make(chan struct{})
		r.wake[i] = wake
		go func() {
			defer r.stopped.Done()
			start, end := i*n/workers, (i+1)*n/workers
			for range wake {
				r.counts[i] = w.resolveRange(start, end)
				r.done.Done()
			}
		}()
	}
	return r
}

func (r *resolver) step(w *world) counts {
	r.done.Add(len(r.wake))
	for _, wake := range r.wake {
		wake <- struct{}{}
	}
	tick := w.resolveRange(r.mainStart, len(w.bodies))
	r.done.Wait()
	for _, part := range r.counts {
		tick.candidates += part.candidates
		tick.contacts += part.contacts
	}
	w.current, w.next = w.next, w.current
	w.tick++
	return tick
}

func (r *resolver) close() {
	for _, wake := range r.wake {
		close(wake)
	}
	r.stopped.Wait()
}

func activeWorkers(entities, workers int) int {
	return min(workers, max(1, entities/1536))
}

func Measure(config Config) (Result, error) {
	if err := config.Validate(); err != nil {
		return Result{}, err
	}
	w := newWorld(config.Entities)
	workers := activeWorkers(config.Entities, config.Workers)
	resolver := makeResolver(w, workers)
	defer resolver.close()

	for range config.Warmup {
		w.buildGrid()
		resolver.step(w)
	}

	samples := make([]time.Duration, config.Steps)
	var total counts
	var grid time.Duration
	runStart := monotonic()
	stepStart := runStart
	for i := range samples {
		w.buildGrid()
		grid += monotonic() - stepStart
		tick := resolver.step(w)
		now := monotonic()
		samples[i] = now - stepStart
		total.candidates += tick.candidates
		total.contacts += tick.contacts
		stepStart = now
	}
	elapsed := stepStart - runStart
	slices.Sort(samples)
	result := Result{
		Info: GetInfo(), Config: config, ActiveWorkers: workers, ElapsedMs: milliseconds(elapsed),
		MeanMs:        milliseconds(elapsed) / float64(config.Steps),
		P50Ms:         milliseconds(samples[(config.Steps*50+99)/100-1]),
		P95Ms:         milliseconds(samples[(config.Steps*95+99)/100-1]),
		GridMs:        milliseconds(grid) / float64(config.Steps),
		UpdatesPerSec: float64(config.Entities*config.Steps) / elapsed.Seconds(),
		Candidates:    total.candidates, Contacts: total.contacts / 2,
		Fingerprint: fmt.Sprintf("%08x", w.fingerprint()),
	}
	return result, nil
}

func milliseconds(d time.Duration) float64 { return float64(d) / float64(time.Millisecond) }
