package physics

const (
	boxX  float32 = 0.86
	boxY  float32 = 0.51
	sin60 float32 = 0.8660254
)

type contact struct {
	normal, a, b vec
	depth        float32
}

func circles(separation vec, distanceSquared, a, b float32, first bool) contact {
	d := sqrt(distanceSquared)
	normal := vec{1, 0}
	if d > 0 {
		normal = separation.mul(1 / d)
	} else if first {
		normal.x = -1
	}
	return contact{normal, normal.mul(-a), normal.mul(b), a + b - d}
}

type hull struct {
	center   vec
	vertices [4]vec
	axes     [3]vec
	radius   float32
	n, nAxes int
}

func makeHull(center, axis vec, b body) hull {
	h := hull{center: center, radius: b.radius}
	switch b.kind {
	case 1:
		x, y := axis.mul(b.radius*boxX), axis.tangent().mul(b.radius*boxY)
		h.vertices = [4]vec{center.add(x).add(y), center.add(x).sub(y), center.sub(x).add(y), center.sub(x).sub(y)}
		h.axes = [3]vec{axis, axis.tangent()}
		h.n, h.nAxes = 4, 2
	case 2:
		x, y := axis.mul(b.radius*sin60), axis.tangent().mul(b.radius*0.5)
		h.vertices = [4]vec{center.sub(y.mul(2)), center.add(y).add(x), center.add(y).sub(x)}
		h.axes = [3]vec{axis.tangent(), vec{sin60, -0.5}.rotate(axis), vec{-sin60, -0.5}.rotate(axis)}
		h.n, h.nAxes = 3, 3
	}
	return h
}

func (h *hull) interval(axis vec) (float32, float32) {
	if h.n == 0 {
		center := h.center.dot(axis)
		return center - h.radius, center + h.radius
	}
	lo := h.vertices[0].dot(axis)
	hi := lo
	for _, vertex := range h.vertices[1:h.n] {
		d := vertex.dot(axis)
		if d < lo {
			lo = d
		}
		if d > hi {
			hi = d
		}
	}
	return lo, hi
}

func (h *hull) support(axis vec) vec {
	if h.n == 0 {
		return h.center.add(axis.mul(h.radius))
	}
	_, hi := h.interval(axis)
	var sum vec
	var n float32
	for _, vertex := range h.vertices[:h.n] {
		if vertex.dot(axis) >= hi-0.015 {
			sum = sum.add(vertex)
			n++
		}
	}
	return sum.mul(1 / n)
}

func (h *hull) cornerAxis(center vec) vec {
	axis := h.vertices[0].sub(center)
	squared := axis.dot(axis)
	for _, vertex := range h.vertices[1:h.n] {
		d := vertex.sub(center)
		length := d.dot(d)
		if length < squared {
			axis, squared = d, length
		}
	}
	if squared > 1e-12 {
		return axis.mul(1 / sqrt(squared))
	}
	return h.axes[0]
}

func testAxis(a, b *hull, axis vec, c *contact) bool {
	amin, amax := a.interval(axis)
	bmin, bmax := b.interval(axis)
	forward, backward := bmax-amin, amax-bmin
	if forward <= 0 || backward <= 0 {
		return false
	}
	if forward <= backward {
		if forward < c.depth {
			c.depth, c.normal = forward, axis
		}
	} else if backward < c.depth {
		c.depth, c.normal = backward, axis.mul(-1)
	}
	return true
}

// SAT uses edge normals for both polygons and the closest corner for
// circle–polygon pairs. The support midpoint provides an angular lever.
func collide(ap pose, ab body, bp pose, bb body) contact {
	a := makeHull(vec{}, ap.axis, ab)
	b := makeHull(bp.p.sub(ap.p), bp.axis, bb)
	c := contact{depth: 100}
	for _, axis := range a.axes[:a.nAxes] {
		if !testAxis(&a, &b, axis, &c) {
			return contact{}
		}
	}
	for _, axis := range b.axes[:b.nAxes] {
		if !testAxis(&a, &b, axis, &c) {
			return contact{}
		}
	}
	if a.n == 0 && !testAxis(&a, &b, b.cornerAxis(a.center), &c) {
		return contact{}
	}
	if b.n == 0 && !testAxis(&a, &b, a.cornerAxis(b.center), &c) {
		return contact{}
	}
	c.a = a.support(c.normal.mul(-1)).add(b.support(c.normal)).mul(0.5)
	c.b = c.a.sub(b.center)
	return c
}
