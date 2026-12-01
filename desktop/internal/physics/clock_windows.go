package physics

import (
	"time"
	"unsafe"

	"golang.org/x/sys/windows"
)

var (
	kernel       = windows.NewLazySystemDLL("kernel32.dll")
	performance  = kernel.NewProc("QueryPerformanceCounter")
	frequencyAPI = kernel.NewProc("QueryPerformanceFrequency")
	frequency    = counterValue(frequencyAPI)
	epoch        = counterValue(performance)
)

func monotonic() time.Duration {
	ticks := counterValue(performance) - epoch
	return time.Duration((ticks/frequency)*int64(time.Second) + (ticks%frequency)*int64(time.Second)/frequency)
}

func counterValue(proc *windows.LazyProc) int64 {
	var value int64
	proc.Call(uintptr(unsafe.Pointer(&value)))
	return value
}
