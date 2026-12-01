import Base

type Vec is Data:
  V{x: F32, y: F32}

type Hull is Data:
  Hull{kind: U32, radius: F32, basis: Vec}

type Span is Data:
  Span{lo: F32, hi: F32}

type Contact is Data:
  Miss{}
  Contact{normal: Vec, depth: F32}

def pick_f32(condition: Bool, a: F32, b: F32) -> F32:
  match condition:
    case True{}: a
    case False{}: b

def pick_vec(condition: Bool, a: Vec, b: Vec) -> Vec:
  match condition:
    case True{}: a
    case False{}: b

def minf(+a: F32, +b: F32) -> F32:
  pick_f32((a < b : F32), a, b)

def maxf(+a: F32, +b: F32) -> F32:
  pick_f32((a > b : F32), a, b)

def clampf(a: F32, lo: F32, hi: F32) -> F32:
  minf(hi, maxf(lo, a))

def vadd(a: Vec, b: Vec) -> Vec:
  V{ax, ay} = a
  V{bx, by} = b
  V{(ax + bx : F32), (ay + by : F32)}

def vsub(a: Vec, b: Vec) -> Vec:
  V{ax, ay} = a
  V{bx, by} = b
  V{(ax - bx : F32), (ay - by : F32)}

def vmul(a: Vec, +b: F32) -> Vec:
  V{x, y} = a
  V{(x * b : F32), (y * b : F32)}

def vdot(a: Vec, b: Vec) -> F32:
  V{ax, ay} = a
  V{bx, by} = b
  (ax * bx + ay * by : F32)

def vcross(a: Vec, b: Vec) -> F32:
  V{ax, ay} = a
  V{bx, by} = b
  (ax * by - ay * bx : F32)

def vperp(a: Vec) -> Vec:
  V{x, y} = a
  V{(0.0 - y : F32), x}

def vrotate(a: Vec, b: Vec) -> Vec:
  V{+x, +y} = a
  V{+c, +s} = b
  V{(x * c - y * s : F32), (x * s + y * c : F32)}

def unit_if(nonzero: Bool, a: Vec, sq: F32, otherwise: Vec) -> Vec:
  match nonzero:
    case True{}: vmul(a, (1.0 / F32.sqrt(sq) : F32))
    case False{}: otherwise

def unit(+a: Vec, otherwise: Vec) -> Vec:
  +sq = vdot(a, a)
  unit_if((sq > 0.0000000001 : F32), a, sq, otherwise)

def spin_basis(+angle: F32) -> Vec:
  +sq = (angle * angle : F32)
  V{(1.0 + sq * (F32.neg(0.5) + sq * 0.041666668) : F32),
    (angle * (1.0 + sq * (F32.neg(0.16666667) + sq * 0.008333334)) : F32)}

def triangle_projection(+x: F32, +y: F32, +r: F32) -> Span:
  +top = (0.0 - y : F32)
  +a = (0.8660254 * x + 0.5 * y : F32)
  +b = (0.5 * y - 0.8660254 * x : F32)
  Span{(r * minf(top, minf(a, b)) : F32), (r * maxf(top, maxf(a, b)) : F32)}

def projection_kind(circle: Bool, box: Bool, +r: F32, +basis: Vec, +n: Vec) -> Span:
  match circle box:
    case True{} _: Span{(0.0 - r : F32), r}
    case False{} True{}:
      +e = (r * (0.86 * F32.abs(vdot(n, basis)) + 0.51 * F32.abs(vcross(basis, n))) : F32)
      Span{(0.0 - e : F32), e}
    case False{} False{}: triangle_projection(vdot(n, basis), vcross(basis, n), r)

def projection(h: Hull, n: Vec) -> Span:
  Hull{+k, r, basis} = h
  projection_kind(U32.is_eq(k, 0), U32.is_eq(k, 1), r, basis, n)

def choose_axis(valid: Bool, better: Bool, front: Bool, +n: Vec, d: F32, old: Contact) -> Contact:
  match valid better front:
    case False{} _ _: Miss{}
    case True{} False{} _: old
    case True{} True{} True{}: Contact{n, d}
    case True{} True{} False{}: Contact{vmul(n, F32.neg(1.0)), d}

def overlap(a: Span, b: Span, +offset: F32, n: Vec, last: Vec, +depth: F32) -> Contact:
  Span{lo_a, hi_a} = a
  Span{lo_b, hi_b} = b
  +forward = (hi_b + offset - lo_a : F32)
  +back = (hi_a - lo_b - offset : F32)
  +d0 = minf(forward, back)
  choose_axis((d0 > 0.0 : F32), (d0 < depth : F32), (forward <= back : F32), n, d0, Contact{last, depth})

def test_axis(a: Hull, b: Hull, d: Vec, +n: Vec, prior: Contact) -> Contact:
  match prior:
    case Miss{}: Miss{}
    case Contact{last, depth}:
      overlap(projection(a, n), projection(b, n), vdot(d, n), n, last, depth)

def edge_axes_kind(circle: Bool, box: Bool, +a: Hull, +b: Hull, +d: Vec, +basis: Vec, prior: Contact) -> Contact:
  match circle box:
    case True{} _: prior
    case False{} True{}:
      test_axis(a, b, d, basis, test_axis(a, b, d, vperp(basis), prior))
    case False{} False{}:
      c = test_axis(a, b, d, vperp(basis), prior)
      second = test_axis(a, b, d, vrotate(V{0.8660254, F32.neg(0.5)}, basis), c)
      test_axis(a, b, d, vrotate(V{F32.neg(0.8660254), F32.neg(0.5)}, basis), second)

def edge_axes(a: Hull, b: Hull, d: Vec, hull: Hull, prior: Contact) -> Contact:
  Hull{+kind, _, basis} = hull
  edge_axes_kind(U32.is_eq(kind, 0), U32.is_eq(kind, 1), a, b, d, basis, prior)

def support_sign(+d: F32) -> F32:
  pick_f32((d > 0.0001 : F32), 1.0, pick_f32((d < F32.neg(0.0001) : F32), F32.neg(1.0), 0.0))

def closer(+a: Vec, +b: Vec, +target: Vec) -> Vec:
  +da = vsub(a, target)
  +db = vsub(b, target)
  pick_vec((vdot(da, da) <= vdot(db, db) : F32), a, b)

def corner_kind(box: Bool, +r: F32, +basis: Vec, +target: Vec) -> Vec:
  match box:
    case True{}:
      sx = (vdot(target, basis) >= 0.0 : F32)
      sy = (vcross(basis, target) >= 0.0 : F32)
      x = pick_f32(sx, 0.86, F32.neg(0.86))
      y = pick_f32(sy, 0.51, F32.neg(0.51))
      vmul(vrotate(V{x, y}, basis), r)
    case False{}:
      a = vmul(vrotate(V{0.0, F32.neg(1.0)}, basis), r)
      b = vmul(vrotate(V{0.8660254, 0.5}, basis), r)
      c = vmul(vrotate(V{F32.neg(0.8660254), 0.5}, basis), r)
      closer(closer(a, b, target), c, target)

def corner(h: Hull, target: Vec) -> Vec:
  Hull{k, r, basis} = h
  corner_kind(U32.is_eq(k, 1), r, basis, target)

def separation_kind(ca: Bool, cb: Bool, +a: Hull, +b: Hull, +d: Vec, sq: F32) -> Contact:
  match ca cb:
    case True{} True{}:
      Hull{_, ra, _} = a
      Hull{_, rb, _} = b
      Contact{unit(vmul(d, F32.neg(1.0)), V{1.0, 0.0}), (ra + rb - F32.sqrt(sq) : F32)}
    case True{} False{}:
      +local = vmul(d, F32.neg(1.0))
      axis = unit(vsub(corner(b, local), local), V{1.0, 0.0})
      test_axis(a, b, d, axis, edge_axes(a, b, d, b, Contact{V{1.0, 0.0}, 100.0}))
    case False{} True{}:
      axis = unit(vsub(corner(a, d), d), V{1.0, 0.0})
      test_axis(a, b, d, axis, edge_axes(a, b, d, a, Contact{V{1.0, 0.0}, 100.0}))
    case False{} False{}:
      edge_axes(a, b, d, b, edge_axes(a, b, d, a, Contact{V{1.0, 0.0}, 100.0}))

def separation(+a: Hull, +b: Hull, d: Vec, sq: F32) -> Contact:
  Hull{ka, _, _} = a
  Hull{kb, _, _} = b
  separation_kind(U32.is_eq(ka, 0), U32.is_eq(kb, 0), a, b, d, sq)

def support_kind(circle: Bool, box: Bool, +r: F32, +basis: Vec, +n: Vec) -> Vec:
  match circle box:
    case True{} _: vmul(n, r)
    case False{} True{}:
      x = (0.86 * support_sign(vdot(n, basis)) : F32)
      y = (0.51 * support_sign(vcross(basis, n)) : F32)
      vmul(vrotate(V{x, y}, basis), r)
    case False{} False{}: corner_kind(False{}, r, basis, vmul(n, 100.0))

def support(h: Hull, n: Vec) -> Vec:
  Hull{+k, r, basis} = h
  support_kind(U32.is_eq(k, 0), U32.is_eq(k, 1), r, basis, n)

# Rigid bodies and impulses

type Body is Data:
  Body{x: F32, y: F32, vx: F32, vy: F32, c: F32, s: F32, spin: F32,
    radius: F32, inv_mass: F32, inv_inertia: F32, kind: U32}

type Motion is Data:
  Motion{pos: Vec, vel: Vec, spin: F32, hull: Hull, im: F32, ii: F32}

type Push is Data:
  Push{velocity: Vec, shift: Vec, spin: F32}

type Drag is Data:
  Drag{id: U32, x: F32, y: F32}

def empty_body() -> Body:
  Body{0.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 2.0, 1.0, 1.0, 0}

def unpack(b: Body) -> Motion:
  Body{x, y, vx, vy, c, s, spin, r, im, ii, kind} = b
  Motion{V{x, y}, V{vx, vy}, spin, Hull{kind, r, V{c, s}}, im, ii}

def pack(pos: Vec, vel: Vec, spin: F32, hull: Hull, im: F32, ii: F32) -> Body:
  V{x, y} = pos
  V{vx, vy} = vel
  Hull{k, r, basis} = hull
  V{c, s} = basis
  Body{x, y, vx, vy, c, s, spin, r, im, ii, k}

def hash_word(+x: U32) -> U32:
  +a = (U32.xor(x, U32.shrn(x, 16n)) * 2146121005 : U32)
  +b = (U32.xor(a, U32.shrn(a, 15n)) * 2221713035 : U32)
  U32.xor(b, U32.shrn(b, 16n))

def random_float(x: U32) -> F32:
  (U32.to_f32(U32.shrn(hash_word(x), 8n)) * 0.000000059604644775390625 : F32)

def initial_body(+id: U32, size: F32) -> Body:
  +h = (id * 8 + 101 : U32)
  +k = (id % 3 : U32)
  +r = (1.9 + 1.7 * random_float(h) : F32)
  +span = (size - 2.0 * r : F32)
  mass_scale = pick_f32(U32.is_eq(k, 0), 1.0, pick_f32(U32.is_eq(k, 1), 0.56, 0.42))
  inertia_scale = pick_f32(U32.is_eq(k, 0), 2.0, pick_f32(U32.is_eq(k, 1), 3.0, 4.0))
  +im = (1.0 / (mass_scale * r * r) : F32)
  +a = (6.2831853 * random_float((h + 5 : U32)) : F32)
  Body{(r + span * random_float((h + 1 : U32)) : F32), (r + span * random_float((h + 2 : U32)) : F32),
    (90.0 * random_float((h + 3 : U32)) - 45.0 : F32), (90.0 * random_float((h + 4 : U32)) - 45.0 : F32),
    F32.cos(a), F32.sin(a), (4.0 * random_float((h + 6 : U32)) - 2.0 : F32), r, im,
    (inertia_scale * im / (r * r) : F32), k}

def contact_push(+n: Vec, +arm_a: Vec, +arm_b: Vec, +vel: Vec, +ma: F32, mb: F32,
  +ia: F32, +ib: F32, depth: F32, accum: Push) -> Push:
  Push{dv, dp, spin} = accum
  +mass = (ma + mb : F32)
  +t = vperp(n)
  +ra = vcross(arm_a, n)
  +rb = vcross(arm_b, n)
  +ta = vcross(arm_a, t)
  +tb = vcross(arm_b, t)
  +j = (F32.neg(1.76) * minf(0.0, vdot(vel, n)) / (mass + ra * ra * ia + rb * rb * ib) : F32)
  +lim = (0.22 * j : F32)
  +f = clampf((F32.neg(vdot(vel, t)) / (mass + ta * ta * ia + tb * tb * ib) : F32), F32.neg(lim), lim)
  dv2 = vadd(dv, vadd(vmul(n, (j * ma : F32)), vmul(t, (f * ma : F32))))
  dp2 = vadd(dp, vmul(n, (maxf(0.0, (depth - 0.025 : F32)) * 0.58 * ma / mass : F32)))
  Push{dv2, dp2, (spin + (ra * j + ta * f) * ia : F32)}

def contact_arms(n: Vec, +a: Vec, +b: Vec, av: Vec, bv: Vec, wa: F32, wb: F32,
  ma: F32, mb: F32, ia: F32, ib: F32, depth: F32, acc: Push) -> Push:
  rel = vsub(vadd(av, vmul(vperp(a), wa)), vadd(bv, vmul(vperp(b), wb)))
  contact_push(n, a, b, rel, ma, mb, ia, ib, depth, acc)

def resolved(hit: Contact, +d: Vec, av: Vec, bv: Vec, wa: F32, wb: F32,
  a: Hull, b: Hull, ma: F32, mb: F32, ia: F32, ib: F32, acc: Push) -> Push:
  match hit:
    case Miss{}: acc
    case Contact{+n, depth}:
      +arm = vmul(vadd(support(a, vmul(n, F32.neg(1.0))), vadd(d, support(b, n))), 0.5)
      contact_arms(n, arm, vsub(arm, d), av, bv, wa, wb, ma, mb, ia, ib, depth, acc)

def near(use: Bool, +a: Hull, +b: Hull, +d: Vec, sq: F32, va: Vec, vb: Vec,
  wa: F32, wb: F32, ma: F32, mb: F32, ia: F32, ib: F32, acc: Push) -> Push:
  match use:
    case False{}: acc
    case True{}: resolved(separation(a, b, d, sq), d, va, vb, wa, wb, a, b, ma, mb, ia, ib, acc)

def collide(a: Motion, b: Motion, acc: Push) -> Push:
  Motion{pa, va, wa, +ha, ma, ia} = a
  Hull{_, ra, _} = ha
  Motion{pb, vb, wb, +hb, mb, ib} = b
  Hull{_, rb, _} = hb
  +d = vsub(pb, pa)
  +sq = vdot(d, d)
  +r = (ra + rb : F32)
  near((sq < r * r : F32), ha, hb, d, sq, va, vb, wa, wb, ma, mb, ia, ib, acc)

def clampvec(a: Vec, +lo: F32, +hi: F32) -> Vec:
  V{x, y} = a
  V{clampf(x, lo, hi), clampf(y, lo, hi)}

def drag_vel(on: Bool, +p: Vec, +v: Vec, t: Vec) -> Vec:
  match on:
    case False{}: v
    case True{}:
      a = clampvec(vsub(vmul(vsub(t, p), 78.0), vmul(v, 13.0)), F32.neg(2000.0), 2000.0)
      vadd(v, vmul(a, 0.008333334))

def dragged(+id: U32, b: Motion, d: Drag) -> Motion:
  Motion{+pos, vel, spin, h, im, ii} = b
  Drag{held, x, y} = d
  Motion{pos, drag_vel(U32.is_eq(held, (id + 1 : U32)), pos, vel, V{x, y}), spin, h, im, ii}

def wallspeed(+p: F32, +v: F32, +lo: F32, +hi: F32) -> F32:
  flip = ((p < lo && v < 0.0) || (p > hi && v > 0.0) : F32)
  pick_f32(flip, (F32.neg(0.88) * v : F32), v)

def walls(x_span: Span, y_span: Span, +size: F32, pos: Vec, vel: Vec, h: Hull, spin: F32, im: F32, ii: F32) -> Body:
  Span{lx, hx} = x_span
  Span{ly, hy} = y_span
  V{+x, +y} = pos
  V{vx, vy} = vel
  +minx = F32.neg(lx)
  +miny = F32.neg(ly)
  +maxx = (size - hx : F32)
  +maxy = (size - hy : F32)
  pack(V{clampf(x, minx, maxx), clampf(y, miny, maxy)},
    V{wallspeed(x, vx, minx, maxx), wallspeed(y, vy, miny, maxy)}, spin, h, im, ii)

def constrain(near_wall: Bool, +size: F32, +p: Vec, +v: Vec, +h: Hull, +s: F32, +im: F32, +ii: F32) -> Body:
  match near_wall:
    case False{}: pack(p, v, s, h, im, ii)
    case True{}: walls(projection(h, V{1.0, 0.0}), projection(h, V{0.0, 1.0}), size, p, v, h, s, im, ii)

def bounds(+p: Vec, +v: Vec, +size: F32, +h: Hull, s: F32, im: F32, ii: F32) -> Body:
  V{x, y} = p
  Hull{_, +r, _} = h
  +high = (size - r : F32)
  constrain(((x < r) || (y < r) || (x > high) || (y > high) : F32), size, p, v, h, s, im, ii)

def normalize_if(renorm: Bool, axis: Vec) -> Vec:
  match renorm:
    case True{}: unit(axis, V{1.0, 0.0})
    case False{}: axis

def integrate(+size: F32, renorm: Bool, b: Motion, delta: Push) -> Body:
  Motion{pos, v, spin, h, im, ii} = b
  V{px, py} = pos
  V{vx, vy} = v
  Hull{k, r, basis} = h
  Push{dv, dp, dw} = delta
  V{dvx, dvy} = dv
  V{dx, dy} = dp
  +w = clampf(((spin + dw) * 0.998 : F32), F32.neg(16.0), 16.0)
  +v2x = clampf(((vx + dvx) * 0.999 : F32), F32.neg(90.0), 90.0)
  +v2y = clampf(((vy + dvy + 0.15) * 0.999 : F32), F32.neg(90.0), 90.0)
  a = normalize_if(renorm, vrotate(basis, spin_basis((w * 0.008333334 : F32))))
  bounds(V{(px + v2x * 0.008333334 + clampf(dx, F32.neg(2.0), 2.0) : F32),
    (py + v2y * 0.008333334 + clampf(dy, F32.neg(2.0), 2.0) : F32)},
    V{v2x, v2y}, size, Hull{k, r, a}, w, im, ii)

# Flat scalar entry points used by the CUDA dispatch layer. The generator
# rejects these roots if they acquire a dependency on the Bend heap.

def device_new(id: U32, size: F32) -> Body:
  initial_body(id, size)

def device_resize(body: Body, +size: F32, +scale: F32) -> Body:
  Body{x, y, vx, vy, c, s, w, +radius, im, ii, k} = body
  +edge = (size - radius : F32)
  Body{clampf((x * scale : F32), radius, edge), clampf((y * scale : F32), radius, edge),
    vx, vy, c, s, w, radius, im, ii, k}

def device_motion(id: U32, body: Body, held: U32, x: F32, y: F32) -> Motion:
  dragged(id, unpack(body), Drag{held, x, y})

def device_contact(body: Motion, other: Body, delta: Push) -> Push:
  collide(body, unpack(other), delta)

def device_integrate(size: F32, renorm: Bool, body: Motion, acc: Push) -> Body:
  integrate(size, renorm, body, acc)

# Keep the scalar functions reachable for the pinned compiler's native emitter.
# The driver calls them directly from CUDA kernels.
def keep_exports(+id: U32, +size: F32, +body: Body, +other: Body) -> Body & Body & Body:
  +motion = device_motion(id, body, 1, 30.0, 40.0)
  delta = device_contact(motion, other, Push{V{0.0, 0.0}, V{0.0, 0.0}, 0.0})
  (device_new(id, size), (device_resize(body, size, 1.0), device_integrate(size, True{}, motion, delta)))

def main() -> Body & Body & Body:
  keep_exports(7, 64.0, initial_body(7, 64.0), initial_body(3, 64.0))

