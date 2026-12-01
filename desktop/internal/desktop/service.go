package desktop

import (
	"context"
	"net/http"
	"strconv"

	"collisionbench/internal/physics"
	"github.com/wailsapp/wails/v3/pkg/application"
)

type Service struct {
	live *physics.Live
}

func (s *Service) ServiceStartup(context.Context, application.ServiceOptions) error {
	s.live = physics.StartLive()
	return nil
}

func (s *Service) ServiceShutdown() error {
	s.live.Close()
	return nil
}

func (*Service) Info() physics.Info { return physics.GetInfo() }

func (*Service) Ping(token int) int { return token }

func (s *Service) Configure(config physics.SceneConfig) error { return s.live.Configure(config) }

func (s *Service) Step() { s.live.SingleStep() }

func (s *Service) Pointer(event physics.Pointer) { s.live.Pointer(event) }

func (s *Service) Run(config physics.Config) (physics.Result, error) {
	return s.live.Benchmark(config)
}

func (s *Service) ServeHTTP(w http.ResponseWriter, r *http.Request) {
	if r.Method != http.MethodGet || r.URL.Path != "/current" {
		http.NotFound(w, r)
		return
	}
	limit, err := strconv.Atoi(r.URL.Query().Get("limit"))
	if err != nil {
		http.Error(w, "invalid frame limit", http.StatusBadRequest)
		return
	}
	var after *uint32
	if raw := r.URL.Query().Get("after"); raw != "" {
		parsed, err := strconv.ParseUint(raw, 10, 32)
		if err != nil {
			http.Error(w, "invalid frame revision", http.StatusBadRequest)
			return
		}
		revision := uint32(parsed)
		after = &revision
	}
	frame := s.live.Frame(limit, after)
	w.Header().Set("Cache-Control", "no-store")
	w.Header().Set("Content-Type", "application/octet-stream")
	w.Header().Set("Content-Length", strconv.Itoa(len(frame)))
	_, _ = w.Write(frame)
}
