import { readFileSync, writeFileSync } from 'node:fs'

const [, , generated, kernels, output] = process.argv
const source = readFileSync(generated, 'utf8').replaceAll('\r\n', '\n')
const spans = new Map([...source.matchAll(/^(?:INLINE|DFAR|FAR) Term (spin_\w+)\([^\n]*\) \{\n[\s\S]*?^\}\n/gm)]
  .map(([code, name]) => [name, code]))
const roots = new Map([
  ['spin_device_new', 2], ['spin_device_resize', 13], ['spin_device_motion', 15],
  ['spin_device_contact', 27], ['spin_device_integrate', 18],
])
const selected = new Map()
const primitives = new Set(['U32_BIN', 'U32_QUO', 'f32_rewrap', 'f32_unbox', 'sqrt', 'sin', 'cos', 'fabs'])

function visit(name) {
  if (selected.has(name)) return
  const code = spans.get(name)
  if (!code) throw new Error(`Missing Bend device function ${name}`)
  const head = code.slice(0, code.indexOf('{')).trim()
  if (!/^\w+ Term spin_\w+\(Env e, THR Term\* o(?:, u32 r\d+)*\)$/.test(head)) {
    throw new Error(`Unexpected scalar ABI in ${head}`)
  }
  if (roots.has(name) && [...head.matchAll(/, u32 r\d+/g)].length !== roots.get(name)) {
    throw new Error(`Unexpected argument layout for ${name}`)
  }
  if (/\be\s*[.\[]|\b(?:heap_|blk_|term_|WL_)/.test(code)) {
    throw new Error(`Bend device function ${name} uses the shared runtime heap`)
  }
  selected.set(name, { head, code })
  for (const [, callee] of code.matchAll(/\b([a-zA-Z_]\w*)\s*\(/g)) {
    if (callee.startsWith('spin_')) visit(callee)
    else if (!primitives.has(callee) && !['if', 'for', 'while', 'switch', 'return', 'sizeof'].includes(callee)) {
      throw new Error(`Unexpected device function ${callee} called from ${name}`)
    }
  }
}

for (const root of roots.keys()) visit(root)
const prelude = `
// Generated from the pinned Bend compiler's scalar ABI.
typedef unsigned int u32;
typedef unsigned long long u64;
typedef float f32;
typedef u32 Term;
struct Env {};
#define THR
#define INLINE static __device__ __forceinline__
#define DFAR static __device__
#define FAR static __device__
#define U32_BIN(a, op, b) ((u64)((u32)(a) op (u32)(b)))
#define U32_QUO(a, b) ((a) / (b))
INLINE f32 f32_unbox(u32 value) { return __uint_as_float(value); }
INLINE u32 f32_rewrap(f32 value) { return __float_as_uint(value); }
`
const defs = [...selected.values()]
const cu = prelude + defs.map(({ head }) => head + ';').join('\n') + '\n'
  + defs.map(({ code }) => code).join('\n') + '\n' + readFileSync(kernels, 'utf8')
writeFileSync(output, cu)
console.log(`Embedded ${defs.length} heap-free functions compiled from Bend.`)
