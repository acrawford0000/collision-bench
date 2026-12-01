package physics

import (
	"encoding/binary"
	"math"
	"testing"
)

func TestFrameRevisionSkipsUnchangedPoses(t *testing.T) {
	live := StartLive()
	defer live.Close()
	config := SceneConfig{Entities: 100, Workers: 1, Reset: true}
	if err := live.Configure(config); err != nil {
		t.Fatal(err)
	}
	check := func(frame []byte, poses int, tick float32) uint32 {
		t.Helper()
		if len(frame) != (frameHeader+poses*frameStride)*4 {
			t.Fatalf("got %d bytes with %d poses expected", len(frame), poses)
		}
		if got := math.Float32frombits(binary.LittleEndian.Uint32(frame[8:])); got != 100 {
			t.Fatalf("declared visible count is not 100: %g", got)
		}
		if got := math.Float32frombits(binary.LittleEndian.Uint32(frame[36:])); got != tick {
			t.Fatalf("tick = %g, want %g", got, tick)
		}
		return binary.LittleEndian.Uint32(frame[40:])
	}
	initial := check(live.Frame(100, nil), 100, 0)
	if got := check(live.Frame(100, &initial), 0, 0); got != initial {
		t.Fatalf("metadata revision = %d, want %d", got, initial)
	}
	live.SingleStep()
	stepped := check(live.Frame(100, &initial), 100, 1)
	if stepped == initial {
		t.Fatal("single step did not change the frame revision")
	}
	if err := live.Configure(config); err != nil {
		t.Fatal(err)
	}
	if reset := check(live.Frame(100, &stepped), 100, 0); reset == stepped {
		t.Fatal("reset did not change the frame revision")
	}
}
