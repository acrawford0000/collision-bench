// CUDA owns the flat arrays and spatial grid. The math entry points above
// were compiled from solver.bend and require no heap or host-visible state.
struct __align__(16) Body {
  u32 word[12];
};

#define WORDS11(a) (a)[0], (a)[1], (a)[2], (a)[3], (a)[4], (a)[5], (a)[6], (a)[7], (a)[8], (a)[9], (a)[10]
#define WORDS5(a) (a)[0], (a)[1], (a)[2], (a)[3], (a)[4]

extern "C" __global__ void bend_init(const Body* old, Body* target, u32 n, u32 old_n, f32 size, f32 scale) {
  u32 i = blockIdx.x * blockDim.x + threadIdx.x;
  if (i >= n) return;
  Body body{};
  if (i < old_n) {
    const Body previous = old[i];
    spin_device_resize(Env{}, body.word, WORDS11(previous.word), f32_rewrap(size), f32_rewrap(scale));
  } else {
    spin_device_new(Env{}, body.word, i, f32_rewrap(size));
  }
  target[i] = body;
}

extern "C" __global__ void bend_bin(const Body* input, u32* heads, u32* links, u32 n, u32 width) {
  u32 i = blockIdx.x * blockDim.x + threadIdx.x;
  if (i >= n) return;
  u32 x = (u32)(f32_unbox(input[i].word[0]) * 0.125f) + 1;
  u32 y = (u32)(f32_unbox(input[i].word[1]) * 0.125f) + 1;
  links[i] = atomicExch(heads + y * width + x, i + 1);
}

extern "C" __global__ void bend_solve(const Body* input, Body* output,
    const u32* heads, const u32* links, u32 n, u32 width, f32 size,
    u32 renormalize, u32 held, f32 target_x, f32 target_y) {
  u32 i = blockIdx.x * blockDim.x + threadIdx.x;
  if (i >= n) return;

  const Body own = input[i];
  Term motion[11];
  spin_device_motion(Env{}, motion, i, WORDS11(own.word), held,
    f32_rewrap(target_x), f32_rewrap(target_y));

  Term delta[5] = {};
  f32 x = f32_unbox(own.word[0]);
  f32 y = f32_unbox(own.word[1]);
  f32 radius = f32_unbox(own.word[7]);
  f32 reach = radius + 3.60001f;
  u32 left = (u32)fmaxf(0.0f, (x - reach) * 0.125f + 1.0f);
  u32 top = (u32)fmaxf(0.0f, (y - reach) * 0.125f + 1.0f);
  u32 right = (u32)fminf((f32)(width - 1), (x + reach) * 0.125f + 1.0f);
  u32 bottom = (u32)fminf((f32)(width - 1), (y + reach) * 0.125f + 1.0f);
  for (u32 row = top; row <= bottom; ++row) {
    for (u32 col = left; col <= right; ++col) {
      for (u32 link = heads[row * width + col]; link; link = links[link - 1]) {
        u32 j = link - 1;
        if (j == i) continue;
        const Body* other = input + j;
        f32 dx = f32_unbox(other->word[0]) - x;
        f32 dy = f32_unbox(other->word[1]) - y;
        f32 r = f32_unbox(other->word[7]) + radius;
        if (dx * dx + dy * dy >= r * r) continue;
        spin_device_contact(Env{}, delta, WORDS11(motion), WORDS11(other->word), WORDS5(delta));
      }
    }
  }

  Body next{};
  spin_device_integrate(Env{}, next.word, f32_rewrap(size), renormalize, WORDS11(motion), WORDS5(delta));
  output[i] = next;
}

extern "C" __global__ void bend_pack(const Body* input, f32* output, u32 n, u32 count) {
  u32 slot = blockIdx.x * blockDim.x + threadIdx.x;
  if (slot >= count) return;
  const Body* source = input + (n == count ? slot : (u32)((u64)slot * n / count));
  f32* item = output + slot * 6;
  item[0] = f32_unbox(source->word[0]);
  item[1] = f32_unbox(source->word[1]);
  item[2] = f32_unbox(source->word[7]);
  item[3] = f32_unbox(source->word[4]);
  item[4] = f32_unbox(source->word[5]);
  item[5] = (f32)source->word[10];
}
