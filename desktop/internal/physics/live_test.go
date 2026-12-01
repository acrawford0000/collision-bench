package physics

import (
	"bytes"
	"encoding/binary"
	"math"
	"testing"
)

func frameWord(packet []byte, word int) uint32 {
	return binary.LittleEndian.Uint32(packet[word*4:])
}

func TestPausedSceneClearsContactsOnResizeAndReset(t *testing.T) {
	live := StartLive()
	t.Cleanup(live.Close)
	configure := func(entities int, reset bool) {
		t.Helper()
		if err := live.Configure(SceneConfig{Entities: entities, Workers: 1, Reset: reset}); err != nil {
			t.Fatal(err)
		}
	}
	configure(StartingEntities, true)
	live.SingleStep()
	old := frameWord(live.Frame(0, nil), 8)
	if math.Float32frombits(old) <= 0 {
		t.Fatal("step did not report contacts")
	}
	configure(StartingEntities, false)
	if contacts := frameWord(live.Frame(0, nil), 8); contacts != old {
		t.Fatalf("pause-only configuration changed the contact count to %g", math.Float32frombits(contacts))
	}
	configure(StartingEntities+1, false)
	if frame := live.Frame(0, nil); frameWord(frame, 8) != 0 || frameWord(frame, frameTick) != 1 {
		t.Fatal("resize should clear contacts and preserve the tick")
	}
	live.SingleStep()
	if math.Float32frombits(frameWord(live.Frame(0, nil), 8)) <= 0 {
		t.Fatal("step after resize did not report contacts")
	}
	configure(StartingEntities+1, true)
	if frame := live.Frame(0, nil); frameWord(frame, 8) != 0 || frameWord(frame, frameTick) != 0 {
		t.Fatal("reset should clear contacts and reset the tick")
	}
}

func TestFrameEncodesLargeTicksExactly(t *testing.T) {
	live := StartLive()
	t.Cleanup(live.Close)
	if err := live.Configure(SceneConfig{Entities: 113, Workers: 1, Reset: true}); err != nil {
		t.Fatal(err)
	}
	for _, first := range []uint32{1 << 24, math.MaxUint32} {
		live.mu.Lock()
		live.world.tick = first
		live.mu.Unlock()
		frame := live.Frame(0, nil)
		if len(frame) != 48 || frameWord(frame, frameVersion) != integerTickVersion || frameWord(frame, frameTick) != first {
			t.Fatalf("bad frame header at tick %d", first)
		}
		live.SingleStep()
		if tick := frameWord(live.Frame(0, nil), frameTick); tick != first+1 {
			t.Fatalf("tick = %d, want %d", tick, first+1)
		}
	}
}

func TestFrameRevisionSkipsUnchangedPoses(t *testing.T) {
	live := StartLive()
	t.Cleanup(live.Close)
	config := SceneConfig{Entities: 100, Workers: 1, Reset: true}
	if err := live.Configure(config); err != nil {
		t.Fatal(err)
	}
	check := func(frame []byte, poses int, tick uint32) {
		t.Helper()
		if len(frame) != (frameHeader+poses*frameStride)*4 {
			t.Fatalf("got %d bytes with %d poses expected", len(frame), poses)
		}
		if got := math.Float32frombits(frameWord(frame, 2)); got != 100 {
			t.Fatalf("declared visible count = %g, want 100", got)
		}
		if got := frameWord(frame, frameTick); got != tick {
			t.Fatalf("tick = %d, want %d", got, tick)
		}
	}
	first := live.Frame(100, nil)
	check(first, 100, 0)
	revision := frameWord(first, frameRevision)
	cached := live.Frame(100, &revision)
	check(cached, 0, 0)
	if !bytes.Equal(cached, first[:48]) {
		t.Fatal("current revision should return the full header and no poses")
	}
	live.SingleStep()
	stepped := live.Frame(100, &revision)
	check(stepped, 100, 1)
	stepRevision := frameWord(stepped, frameRevision)
	if stepRevision == revision {
		t.Fatal("single step did not change the frame revision")
	}
	if err := live.Configure(config); err != nil {
		t.Fatal(err)
	}
	reset := live.Frame(100, &stepRevision)
	check(reset, 100, 0)
	if frameWord(reset, frameRevision) == stepRevision {
		t.Fatal("reset did not change the frame revision")
	}
}

func TestFrameSamplingKeepsPoseOrder(t *testing.T) {
	live := StartLive()
	t.Cleanup(live.Close)
	if err := live.Configure(SceneConfig{Entities: 113, Workers: 1, Reset: true}); err != nil {
		t.Fatal(err)
	}
	full := live.Frame(maxVisible, nil)
	for _, visible := range []int{1, 7, 17, 112, 113} {
		frame := live.Frame(visible, nil)
		if len(frame) != (frameHeader+visible*frameStride)*4 {
			t.Fatalf("wrong packet size for draw limit %d", visible)
		}
		for slot := range visible {
			for component := range frameStride {
				got := frameWord(frame, frameHeader+slot*frameStride+component)
				want := frameWord(full, frameHeader+(slot*113/visible)*frameStride+component)
				if got != want {
					t.Fatalf("draw limit %d slot %d component %d differs", visible, slot, component)
				}
			}
		}
	}
}

func TestPointerRejectsUnknownKinds(t *testing.T) {
	live := StartLive()
	t.Cleanup(live.Close)
	for _, kind := range []PointerKind{pointerDown, pointerMove, pointerUp} {
		if err := live.Pointer(Pointer{Kind: kind}); err != nil {
			t.Fatalf("kind %d: %v", kind, err)
		}
	}
	for _, kind := range []PointerKind{-1, 3, 99} {
		if err := live.Pointer(Pointer{Kind: kind}); err == nil {
			t.Fatalf("accepted unknown pointer kind %d", kind)
		}
	}
}
