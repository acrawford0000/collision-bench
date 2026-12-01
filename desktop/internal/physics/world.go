package physics

import "math"

const (
	cellSize float32 = 8
	dt       float32 = 1.0 / 120.0
)

type vec struct{ x, y float32 }

func (a vec) add(b vec) vec       { return vec{a.x + b.x, a.y + b.y} }
func (a vec) sub(b vec) vec       { return vec{a.x - b.x, a.y - b.y} }
func (a vec) mul(s float32) vec   { return vec{a.x * s, a.y * s} }
func (a vec) dot(b vec) float32   { return a.x*b.x + a.y*b.y }
func (a vec) cross(b vec) float32 { return a.x*b.y - a.y*b.x }
func (a vec) rotate(axis vec) vec {
	return vec{a.x*axis.x - a.y*axis.y, a.x*axis.y + a.y*axis.x}
}
func (a vec) tangent() vec { return vec{-a.y, a.x} }

type pose struct{ p, axis vec }
type motion struct {
	v    vec
	spin float32
}
type body struct {
	radius, inverseMass, inverseInertia float32
	kind                                int
}
type components struct {
	poses   []pose
	motions []motion
}
type counts struct{ candidates, contacts uint64 }
type drag struct {
	index         int
	local, target vec
}
type world struct {
	current, next components
	bodies        []body
	side          int
	size          float32
	offsets       []int32
	cellIDs       []int32
	indices       []int32
	randomState   uint32
	tick          uint32
	held          drag
}

func newWorld(n int) *world {
	w := &world{randomState: 42, held: drag{index: -1}}
	w.resize(n)
	return w
}

func (w *world) random() float32 {
	w.randomState ^= w.randomState << 13
	w.randomState ^= w.randomState >> 17
	w.randomState ^= w.randomState << 5
	return float32(w.randomState>>8) * (1.0 / 16777216.0)
}

func resizeSlice[T any](buffer []T, n int) []T {
	if cap(buffer) < n {
		buffer = append(buffer, make([]T, n-len(buffer))...)
	}
	return buffer[:n]
}

func (w *world) resize(n int) {
	oldCount, oldSize := len(w.bodies), w.size
	w.side = int(math.Ceil(math.Sqrt(float64(n) / 2)))
	w.size = float32(w.side) * cellSize
	w.bodies = resizeSlice(w.bodies, n)
	w.current.poses = resizeSlice(w.current.poses, n)
	w.current.motions = resizeSlice(w.current.motions, n)
	w.next.poses = resizeSlice(w.next.poses, n)
	w.next.motions = resizeSlice(w.next.motions, n)
	w.offsets = resizeSlice(w.offsets, w.side*w.side+1)
	w.cellIDs = resizeSlice(w.cellIDs, n)
	w.indices = resizeSlice(w.indices, n)
	if w.held.index >= n {
		w.held.index = -1
	}
	if w.size < oldSize {
		ratio := w.size / oldSize
		for i := range n {
			r := w.bodies[i].radius
			p := &w.current.poses[i].p
			p.x, p.y = clamp(p.x*ratio, r, w.size-r), clamp(p.y*ratio, r, w.size-r)
		}
	}
	for i := oldCount; i < n; i++ {
		r := 1.9 + w.random()*1.7
		x, y := w.random(), w.random()
		span := w.size - 2*r
		p := vec{r + x*span, r + y*span}
		if oldSize > 0 && oldSize < w.size {
			// Use the two rectangles opened by expansion, weighted by area.
			if w.random()*(w.size+oldSize) < w.size {
				p.x = clamp(oldSize+x*(w.size-oldSize), r, w.size-r)
			} else {
				p.x = r + x*(oldSize-r)
				p.y = clamp(oldSize+y*(w.size-oldSize), r, w.size-r)
			}
		}
		axis := vec{1, 0}.rotate(angleStep((w.random() - 0.5) * 0.8))
		if i&1 != 0 {
			axis = axis.tangent()
		}
		w.current.poses[i] = pose{p, axis}
		w.current.motions[i] = motion{vec{w.random()*90 - 45, w.random()*90 - 45}, w.random()*4 - 2}
		kind := i % 3
		massScale := [...]float32{1, 0.56, 0.42}[kind]
		inertiaScale := [...]float32{2, 3, 4}[kind]
		im := 1 / (massScale * r * r)
		w.bodies[i] = body{r, im, inertiaScale * im / (r * r), kind}
	}
}

func (w *world) buildGrid() {
	offsets := w.offsets[:len(w.offsets)-1]
	clear(offsets)
	for i, p := range w.current.poses {
		id := int(p.p.y/cellSize)*w.side + int(p.p.x/cellSize)
		w.cellIDs[i] = int32(id)
		offsets[id]++
	}
	var end int32
	for i, count := range offsets {
		end += count
		offsets[i] = end
	}
	w.offsets[len(offsets)] = end
	// Reverse traversal preserves entity order inside each cell.
	for i := len(w.cellIDs) - 1; i >= 0; i-- {
		id := w.cellIDs[i]
		offsets[id]--
		w.indices[offsets[id]] = int32(i)
	}
}

func (w *world) resolveRange(start, end int) counts {
	var result counts
	poses, motions, bodies := w.current.poses, w.current.motions, w.bodies
	for i := start; i < end; i++ {
		p, m, b := poses[i], motions[i], bodies[i]
		var delta, correction vec
		var spinDelta float32
		reach := b.radius + 3.60001
		left := max(0, int((p.p.x-reach)/cellSize))
		right := min(w.side-1, int((p.p.x+reach)/cellSize))
		top := max(0, int((p.p.y-reach)/cellSize))
		bottom := min(w.side-1, int((p.p.y+reach)/cellSize))
		for first := top*w.side + left; first <= bottom*w.side+left; first += w.side {
			last := first + right - left + 1
			neighbors := w.indices[w.offsets[first]:w.offsets[last]]
			result.candidates += uint64(len(neighbors))
			for _, neighbor := range neighbors {
				j := int(neighbor)
				if j == i {
					continue
				}
				other, otherBody := poses[j], bodies[j]
				separation := p.p.sub(other.p)
				distanceSquared := separation.dot(separation)
				radii := b.radius + otherBody.radius
				if distanceSquared >= radii*radii {
					continue
				}
				var c contact
				if b.kind == 0 && otherBody.kind == 0 {
					c = circles(separation, distanceSquared, b.radius, otherBody.radius, i < j)
				} else if i < j {
					c = collide(p, b, other, otherBody)
				} else {
					c = collide(other, otherBody, p, b)
					c.normal, c.a, c.b = c.normal.mul(-1), c.b, c.a
				}
				if c.depth <= 0 {
					continue
				}
				result.contacts++
				otherMotion := motions[j]
				relative := m.v.add(c.a.tangent().mul(m.spin)).sub(otherMotion.v.add(c.b.tangent().mul(otherMotion.spin)))
				mass := b.inverseMass + otherBody.inverseMass
				speed := relative.dot(c.normal)
				if speed < 0 {
					ra, rb := c.a.cross(c.normal), c.b.cross(c.normal)
					denominator := mass + ra*ra*b.inverseInertia + rb*rb*otherBody.inverseInertia
					impulse := (-1.76 * speed) / denominator
					tangent := c.normal.tangent()
					ta, tb := c.a.cross(tangent), c.b.cross(tangent)
					friction := -relative.dot(tangent) / (mass + ta*ta*b.inverseInertia + tb*tb*otherBody.inverseInertia)
					friction = clamp(friction, -impulse*0.22, impulse*0.22)
					delta = delta.add(c.normal.mul(impulse * b.inverseMass)).add(tangent.mul(friction * b.inverseMass))
					spinDelta += (ra*impulse + ta*friction) * b.inverseInertia
				}
				push := clamp(c.depth-0.025, 0, cellSize) * 0.58 * (b.inverseMass / mass)
				correction = correction.add(c.normal.mul(push))
			}
		}
		m.v.x = clamp((m.v.x+delta.x)*0.999, -90, 90)
		m.v.y = clamp((m.v.y+delta.y+0.15)*0.999, -90, 90)
		m.spin = clamp((m.spin+spinDelta)*0.998, -16, 16)
		p.axis = p.axis.rotate(angleStep(m.spin * dt))
		if w.tick&63 == 63 {
			p.axis = p.axis.mul(1 / sqrt(p.axis.dot(p.axis)))
		}
		p.p.x += m.v.x*dt + clamp(correction.x, -2, 2)
		p.p.y += m.v.y*dt + clamp(correction.y, -2, 2)
		edge := w.size - b.radius
		if p.p.x < b.radius || p.p.x > edge || p.p.y < b.radius || p.p.y > edge {
			walls(&p, &m, b, w.size)
		}
		w.next.poses[i], w.next.motions[i] = p, m
	}
	result.candidates -= uint64(end - start)
	return result
}

// Small-angle rotation avoids evaluating trigonometric functions in the solver.
func angleStep(angle float32) vec {
	squared := angle * angle
	return vec{1 + squared*(-0.5+squared*(1.0/24.0)), angle * (1 + squared*(-1.0/6.0+squared*(1.0/120.0)))}
}

func sqrt(n float32) float32 { return float32(math.Sqrt(float64(n))) }

func clamp(v, lo, hi float32) float32 {
	if v < lo {
		return lo
	}
	if v > hi {
		return hi
	}
	return v
}

func walls(p *pose, m *motion, b body, size float32) {
	left, right, top, bottom := b.radius, b.radius, b.radius, b.radius
	if b.kind != 0 {
		h := makeHull(vec{}, p.axis, b)
		xMin, xMax := h.interval(vec{1, 0})
		yMin, yMax := h.interval(vec{0, 1})
		left, right, top, bottom = -xMin, xMax, -yMin, yMax
	}
	p.p.x, m.v.x = bounce(p.p.x, m.v.x, left, size-right)
	p.p.y, m.v.y = bounce(p.p.y, m.v.y, top, size-bottom)
}

func bounce(p, v, lo, hi float32) (float32, float32) {
	if p < lo {
		p = lo
		if v < 0 {
			v *= -0.88
		}
	} else if p > hi {
		p = hi
		if v > 0 {
			v *= -0.88
		}
	}
	return p, v
}

func (w *world) fingerprint() uint32 {
	hash := uint32(2166136261)
	for i, p := range w.current.poses {
		m := w.current.motions[i]
		for _, value := range [...]float32{p.p.x, p.p.y, p.axis.x, p.axis.y, m.v.x, m.v.y, m.spin} {
			hash = (hash ^ math.Float32bits(value)) * 16777619
		}
	}
	return hash
}
