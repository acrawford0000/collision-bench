package physics

import "testing"

func TestGridRetainsEveryPairContact(t *testing.T) {
	w := newWorld(150)
	resolver := makeResolver(w, 3)
	defer resolver.close()

	for step := range 20 {
		var expected uint64
		for i, a := range w.current.poses {
			ab := w.bodies[i]
			for j := i + 1; j < len(w.bodies); j++ {
				b, bb := w.current.poses[j], w.bodies[j]
				d := a.p.sub(b.p)
				r := ab.radius + bb.radius
				distanceSquared := d.dot(d)
				if distanceSquared >= r*r {
					continue
				}
				if ab.kind == 0 && bb.kind == 0 || collide(a, ab, b, bb).depth > 0 {
					expected++
				}
			}
		}
		w.buildGrid()
		tick := resolver.step(w)
		if tick.contacts != expected*2 {
			t.Fatalf("step %d got %d directed contacts, want %d", step, tick.contacts, expected*2)
		}
	}
}
