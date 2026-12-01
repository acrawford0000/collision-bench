//go:build !windows

package physics

import "time"

var clockStart = time.Now()

func monotonic() time.Duration { return time.Since(clockStart) }
