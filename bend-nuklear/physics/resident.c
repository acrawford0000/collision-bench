#include <windows.h>
#include <pthread.h>
#include <cuda.h>
#include <nvrtc.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <fcntl.h>
#include <io.h>
#include "../tools/windows-nvrtc.h"

static const char device_source[] = {
#embed "resident-device.cu"
, 0};

enum { MAX_BODIES = 250000, POSE_WORDS = 6, BODY_BYTES = 48,
       HEADER_WORDS = 12, BENCH_WORDS = 10, SLOTS = 3, BLOCK = 128, MAX_STEPS = 1000 };
enum { RESET = 1, STEP, FRAME, BENCH, RESIZE, CONFIG, DRAG };

typedef uint32_t u32;
typedef struct { u32 op, n, limit, steps, warmup, held; float x, y; } Request;
_Static_assert(sizeof(Request) == 32, "The request protocol uses eight 32-bit words");
typedef struct { u32 n, width, tick, at; float size; CUdeviceptr bodies[2], heads, links; } Scene;
typedef struct { u32 held; float x, y; } Drag;
typedef struct {
  CUdeviceptr device;
  float* host;
  CUevent packed, ready;
  bool pending;
  u32 readers, revision, n, shown, tick;
  float size;
} Snapshot;
typedef struct {
  CUcontext context;
  CUstream compute, copy;
  CUfunction init, bin, solve, pack;
  CUevent begin, done;
  Scene scene;
  Drag drag;
  Snapshot ring[SLOTS];
  bool running;
  u32 limit;
  double windowStart;
  float samples[MAX_STEPS], stepMs, p95, hz;
  u32 sampleCount, windowSteps;
} Engine;

// Metadata and reader claims are protected by the lock. Only the GPU thread
// uses CUDA, and the I/O thread releases the lock before touching the pipe.
static pthread_mutex_t mutex = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t wake = PTHREAD_COND_INITIALIZER;
static Engine engine;
static struct {
  Request request;
  bool queued, finished, quit, ready, want;
  int latest;
  u32 revision, n, tick, limit;
  float size, ms, p95, hz, result[BENCH_WORDS];
  bool running;
} shared = {.latest = -1};
static double ticksPerMs;

static void check(CUresult result, const char* operation) {
  if (result == CUDA_SUCCESS) return;
  const char* message = NULL;
  cuGetErrorString(result, &message);
  fprintf(stderr, "%s: %s (CUDA %d)\n", operation, message ? message : "driver error", result);
  exit(1);
}
#define CUDA(call) check((call), #call)

static double now_ms(void) {
  LARGE_INTEGER counter;
  QueryPerformanceCounter(&counter);
  return (double)counter.QuadPart / ticksPerMs;
}

static void* compile(const char* architecture, size_t* size) {
  nvrtcProgram program = NULL;
  const char* options[] = {architecture, "--fmad=false", "--std=c++14"};
  if (nvrtcCreateProgram(&program, device_source, "bend-device.cu", 0, NULL, NULL) != NVRTC_SUCCESS) {
    fputs("Could not initialize CUDA 12 NVRTC.\n", stderr);
    exit(1);
  }
  if (nvrtcCompileProgram(program, 3, options) != NVRTC_SUCCESS) {
    size_t bytes = 0;
    nvrtcGetProgramLogSize(program, &bytes);
    char* log = bytes ? malloc(bytes) : NULL;
    if (log && nvrtcGetProgramLog(program, log) == NVRTC_SUCCESS) fputs(log, stderr);
    else fputs("Could not compile the CUDA device code.\n", stderr);
    exit(1);
  }
  if (nvrtcGetCUBINSize(program, size) != NVRTC_SUCCESS) exit(1);
  void* image = malloc(*size);
  if (!image || nvrtcGetCUBIN(program, image) != NVRTC_SUCCESS) exit(1);
  nvrtcDestroyProgram(&program);
  return image;
}

static CUmodule load_module(CUdevice device) {
  char path[4096], arch[48];
  DWORD length = GetModuleFileNameA(NULL, path, sizeof(path));
  if (length && length + sizeof(".gpu") <= sizeof(path)) memcpy(path + length, ".gpu", sizeof(".gpu"));
  else path[0] = 0;
  int major, minor;
  CUDA(cuDeviceGetAttribute(&major, CU_DEVICE_ATTRIBUTE_COMPUTE_CAPABILITY_MAJOR, device));
  CUDA(cuDeviceGetAttribute(&minor, CU_DEVICE_ATTRIBUTE_COMPUTE_CAPABILITY_MINOR, device));
  snprintf(arch, sizeof(arch), "--gpu-architecture=sm_%d%d", major, minor);
  uint64_t key = UINT64_C(14695981039346656037);
  for (const char* ch = device_source; *ch; ++ch) key = (key ^ (unsigned char)*ch) * UINT64_C(1099511628211);
  for (const char* ch = arch; *ch; ++ch) key = (key ^ (unsigned char)*ch) * UINT64_C(1099511628211);

  CUmodule module;
  FILE* file = *path ? fopen(path, "rb") : NULL;
  uint64_t stored;
  u32 bytes;
  if (file) {
    if (fread(&stored, sizeof(stored), 1, file) == 1 && stored == key &&
        fread(&bytes, sizeof(bytes), 1, file) == 1 && bytes && bytes <= 16 * 1024 * 1024) {
      void* image = malloc(bytes);
      bool valid = image && fread(image, 1, bytes, file) == bytes &&
        cuModuleLoadData(&module, image) == CUDA_SUCCESS;
      free(image);
      if (valid) {
        fclose(file);
        return module;
      }
    }
    fclose(file);
  }
  size_t size;
  void* image = compile(arch, &size);
  CUDA(cuModuleLoadData(&module, image));
  if (*path && size <= UINT32_MAX && (file = fopen(path, "wb"))) {
    bytes = (u32)size;
    fwrite(&key, sizeof(key), 1, file);
    fwrite(&bytes, sizeof(bytes), 1, file);
    fwrite(image, 1, size, file);
    fclose(file);
  }
  free(image);
  return module;
}

static CUdevice initialize_cuda(void) {
  CUdevice device;
  CUDA(cuInit(0));
  CUDA(cuDeviceGet(&device, 0));
  CUDA(cuDevicePrimaryCtxRetain(&engine.context, device));
  CUDA(cuCtxSetCurrent(engine.context));
  return device;
}

static void alloc_scene(Scene* scene, u32 capacity) {
  u32 width = (u32)ceilf(sqrtf(capacity * 0.5f)) + 2;
  CUDA(cuMemAlloc(&scene->bodies[0], capacity * BODY_BYTES));
  CUDA(cuMemAlloc(&scene->bodies[1], capacity * BODY_BYTES));
  CUDA(cuMemAlloc(&scene->heads, width * width * sizeof(u32)));
  CUDA(cuMemAlloc(&scene->links, capacity * sizeof(u32)));
}

static void free_scene(Scene* scene) {
  CUDA(cuMemFree(scene->bodies[0]));
  CUDA(cuMemFree(scene->bodies[1]));
  CUDA(cuMemFree(scene->heads));
  CUDA(cuMemFree(scene->links));
}

static void kernel(CUfunction fn, u32 n, void** args) {
  CUDA(cuLaunchKernel(fn, (n + BLOCK - 1) / BLOCK, 1, 1, BLOCK, 1, 1, 0, engine.compute, args, NULL));
}

static void configure_scene(Scene* scene, u32 n, bool keep) {
  u32 side = (u32)ceilf(sqrtf(n * 0.5f)), oldN = keep ? scene->n : 0;
  float size = side * 8.0f, scale = keep ? size / scene->size : 1.0f;
  CUdeviceptr old = scene->bodies[scene->at], next = scene->bodies[scene->at ^ 1];
  void* args[] = {&old, &next, &n, &oldN, &size, &scale};
  kernel(engine.init, n, args);
  scene->at ^= 1;
  scene->n = n;
  scene->size = size;
  scene->width = side + 2;
  if (!keep) scene->tick = 0;
}

static void enqueue_step(Scene* scene, Drag drag) {
  CUdeviceptr in = scene->bodies[scene->at], out = scene->bodies[scene->at ^ 1];
  u32 normalize = (scene->tick & 63) == 63;
  CUDA(cuEventRecord(engine.begin, engine.compute));
  CUDA(cuMemsetD32Async(scene->heads, 0, scene->width * scene->width, engine.compute));
  void* binArgs[] = {&in, &scene->heads, &scene->links, &scene->n, &scene->width};
  kernel(engine.bin, scene->n, binArgs);
  void* solveArgs[] = {&in, &out, &scene->heads, &scene->links, &scene->n, &scene->width,
    &scene->size, &normalize, &drag.held, &drag.x, &drag.y};
  kernel(engine.solve, scene->n, solveArgs);
  CUDA(cuEventRecord(engine.done, engine.compute));
  scene->tick++;
  scene->at ^= 1;
}

static float finish_step(void) {
  float elapsed;
  CUDA(cuEventSynchronize(engine.done));
  CUDA(cuEventElapsedTime(&elapsed, engine.begin, engine.done));
  return elapsed;
}

static int compare_samples(const void* a, const void* b) {
  float x = *(const float*)a, y = *(const float*)b;
  return (x > y) - (x < y);
}

static void publish_metrics(void) {
  pthread_mutex_lock(&mutex);
  shared.n = engine.scene.n;
  shared.tick = engine.scene.tick;
  shared.size = engine.scene.size;
  shared.ms = engine.stepMs;
  shared.p95 = engine.p95;
  shared.hz = engine.hz;
  shared.limit = engine.limit;
  shared.running = engine.running;
  pthread_mutex_unlock(&mutex);
}

static void reset_window(void) {
  engine.windowStart = now_ms();
  engine.sampleCount = engine.windowSteps = 0;
  engine.hz = engine.p95 = 0.0f;
}

static void measure_live(float elapsed) {
  engine.stepMs = elapsed;
  engine.samples[engine.windowSteps % MAX_STEPS] = elapsed;
  if (engine.sampleCount < MAX_STEPS) engine.sampleCount++;
  engine.windowSteps++;
  double end = now_ms(), window = end - engine.windowStart;
  if (window >= 500.0) {
    qsort(engine.samples, engine.sampleCount, sizeof(float), compare_samples);
    engine.p95 = engine.samples[(95 * engine.sampleCount + 99) / 100 - 1];
    engine.hz = (float)(engine.windowSteps * 1000.0 / window);
    engine.windowStart = end;
    engine.sampleCount = engine.windowSteps = 0;
  }
}

static void publish_ready(void) {
  for (int i = 0; i < SLOTS; ++i) {
    Snapshot* slot = &engine.ring[i];
    if (!slot->pending) continue;
    CUresult result = cuEventQuery(slot->ready);
    if (result == CUDA_ERROR_NOT_READY) continue;
    check(result, "cuEventQuery(snapshot)");
    slot->pending = false;
    pthread_mutex_lock(&mutex);
    if (shared.latest < 0 ||
        (int32_t)(slot->revision - engine.ring[shared.latest].revision) > 0) shared.latest = i;
    pthread_mutex_unlock(&mutex);
  }
}

static void enqueue_snapshot(void) {
  if (!engine.limit) return;
  pthread_mutex_lock(&mutex);
  int freeSlot = -1;
  if (shared.want) {
    for (int i = 0; i < SLOTS; ++i) {
      if (i != shared.latest && !engine.ring[i].readers && !engine.ring[i].pending) {
        freeSlot = i;
        break;
      }
    }
  }
  if (freeSlot < 0) {
    pthread_mutex_unlock(&mutex);
    return;
  }
  shared.want = false;
  Snapshot* slot = &engine.ring[freeSlot];
  slot->revision = ++shared.revision;
  pthread_mutex_unlock(&mutex);

  const Scene* scene = &engine.scene;
  slot->n = scene->n;
  slot->size = scene->size;
  slot->tick = scene->tick;
  slot->shown = engine.limit < scene->n ? engine.limit : scene->n;
  CUdeviceptr input = scene->bodies[scene->at];
  void* args[] = {&input, &slot->device, &slot->n, &slot->shown};
  kernel(engine.pack, slot->shown, args);
  CUDA(cuEventRecord(slot->packed, engine.compute));
  CUDA(cuStreamWaitEvent(engine.copy, slot->packed, 0));
  CUDA(cuMemcpyDtoHAsync(slot->host, slot->device, slot->shown * POSE_WORDS * sizeof(float), engine.copy));
  CUDA(cuEventRecord(slot->ready, engine.copy));
  slot->pending = true;
}

static void drain_snapshots(void) {
  CUDA(cuStreamSynchronize(engine.copy));
  publish_ready();
}

static void request_snapshot(bool invalidate, bool wait) {
  if (wait) drain_snapshots();
  pthread_mutex_lock(&mutex);
  if (invalidate) {
    shared.latest = -1;
    shared.revision++;
  }
  shared.want = engine.limit != 0;
  pthread_mutex_unlock(&mutex);
  if (wait) {
    enqueue_snapshot();
    drain_snapshots();
  }
}

static void benchmark(Request req, float* result) {
  // A separate scene uses the same kernels. No live dispatch or packing runs here.
  CUDA(cuStreamSynchronize(engine.compute));
  drain_snapshots();
  Scene bench = {0};
  alloc_scene(&bench, req.n);
  configure_scene(&bench, req.n, false);
  CUDA(cuStreamSynchronize(engine.compute));
  float samples[MAX_STEPS], gpuSamples[MAX_STEPS];
  double total = 0.0;
  for (u32 i = 0; i < req.warmup + req.steps; ++i) {
    double start = now_ms();
    enqueue_step(&bench, (Drag){0});
    float gpu = finish_step();
    double dt = now_ms() - start;
    if (i >= req.warmup) {
      samples[i - req.warmup] = (float)dt;
      gpuSamples[i - req.warmup] = gpu;
      total += dt;
    }
  }
  qsort(samples, req.steps, sizeof(float), compare_samples);
  qsort(gpuSamples, req.steps, sizeof(float), compare_samples);
  u32 p50 = (50 * req.steps + 99) / 100 - 1;
  u32 p95 = (95 * req.steps + 99) / 100 - 1;
  const float values[] = {req.n, req.steps, req.warmup, (float)(total / req.steps),
    samples[p50], samples[p95], (float)total, (float)(1000.0 * req.n * req.steps / total),
    gpuSamples[p50], gpuSamples[p95]};
  memcpy(result, values, sizeof(values));
  free_scene(&bench);
  reset_window();
}

static void apply_request(Request req, float* result) {
  if (req.op == BENCH) {
    engine.drag = (Drag){0};
    benchmark(req, result);
  } else if (req.op == CONFIG || req.op == RESET || req.op == RESIZE) {
    bool reconfigure = req.op != CONFIG || req.limit != engine.limit;
    if (reconfigure) {
      CUDA(cuStreamSynchronize(engine.compute));
      drain_snapshots();
    }
    if (req.op != CONFIG) {
      configure_scene(&engine.scene, req.n, req.op == RESIZE);
      engine.stepMs = 0.0f;
    }
    if (engine.running != (req.steps != 0) || reconfigure) reset_window();
    engine.running = req.steps != 0;
    engine.limit = req.limit;
    engine.drag = (Drag){0};
    if (reconfigure || !engine.running) request_snapshot(reconfigure, !engine.running);
  } else {
    if (req.op == DRAG) engine.drag = (Drag){req.held, req.x, req.y};
    if (!engine.running && (req.op == STEP || req.held)) {
      enqueue_step(&engine.scene, engine.drag);
      engine.stepMs = finish_step();
      request_snapshot(engine.limit == 0, true);
    }
  }
  publish_metrics();
}

static void* gpu_loop(void* ignored) {
  (void)ignored;
  CUdevice device = initialize_cuda();
  CUmodule module = load_module(device);
  CUDA(cuStreamCreate(&engine.compute, CU_STREAM_NON_BLOCKING));
  CUDA(cuStreamCreate(&engine.copy, CU_STREAM_NON_BLOCKING));
  CUDA(cuModuleGetFunction(&engine.init, module, "bend_init"));
  CUDA(cuModuleGetFunction(&engine.bin, module, "bend_bin"));
  CUDA(cuModuleGetFunction(&engine.solve, module, "bend_solve"));
  CUDA(cuModuleGetFunction(&engine.pack, module, "bend_pack"));
  CUDA(cuEventCreate(&engine.begin, CU_EVENT_DEFAULT));
  CUDA(cuEventCreate(&engine.done, CU_EVENT_BLOCKING_SYNC));
  alloc_scene(&engine.scene, MAX_BODIES);
  for (int i = 0; i < SLOTS; ++i) {
    Snapshot* slot = &engine.ring[i];
    size_t bytes = MAX_BODIES * POSE_WORDS * sizeof(float);
    CUDA(cuMemAlloc(&slot->device, bytes));
    CUDA(cuMemHostAlloc((void**)&slot->host, bytes, 0));
    CUDA(cuEventCreate(&slot->packed, CU_EVENT_DISABLE_TIMING));
    CUDA(cuEventCreate(&slot->ready, CU_EVENT_DISABLE_TIMING));
  }
  configure_scene(&engine.scene, 4000, false);
  CUDA(cuStreamSynchronize(engine.compute));
  publish_metrics();
  pthread_mutex_lock(&mutex);
  shared.ready = true;
  pthread_cond_broadcast(&wake);
  pthread_mutex_unlock(&mutex);

  while (true) {
    pthread_mutex_lock(&mutex);
    while (!shared.queued && !shared.quit && !engine.running) pthread_cond_wait(&wake, &mutex);
    bool quit = shared.quit, queued = shared.queued;
    Request req = shared.request;
    shared.queued = false;
    pthread_mutex_unlock(&mutex);
    if (quit) break;
    if (queued) {
      float result[BENCH_WORDS] = {0};
      apply_request(req, result);
      pthread_mutex_lock(&mutex);
      memcpy(shared.result, result, sizeof(result));
      shared.finished = true;
      pthread_cond_broadcast(&wake);
      pthread_mutex_unlock(&mutex);
    }
    if (!engine.running) continue;
    publish_ready();
    enqueue_step(&engine.scene, engine.drag);
    enqueue_snapshot();
    measure_live(finish_step());
    publish_metrics();
  }

  CUDA(cuStreamSynchronize(engine.compute));
  drain_snapshots();
  for (int i = 0; i < SLOTS; ++i) {
    Snapshot* slot = &engine.ring[i];
    CUDA(cuEventDestroy(slot->packed));
    CUDA(cuEventDestroy(slot->ready));
    CUDA(cuMemFree(slot->device));
    CUDA(cuMemFreeHost(slot->host));
  }
  free_scene(&engine.scene);
  CUDA(cuEventDestroy(engine.begin));
  CUDA(cuEventDestroy(engine.done));
  CUDA(cuStreamDestroy(engine.compute));
  CUDA(cuStreamDestroy(engine.copy));
  CUDA(cuModuleUnload(module));
  CUDA(cuDevicePrimaryCtxRelease(device));
  return NULL;
}

static bool send_packet(const float* header, u32 words, const Snapshot* slot) {
  u32 poses = slot ? slot->shown * POSE_WORDS : 0;
  u32 bytes = (words + poses) * sizeof(float);
  return fwrite(&bytes, sizeof(bytes), 1, stdout) == 1 &&
    fwrite(header, sizeof(float), words, stdout) == words &&
    (!poses || fwrite(slot->host, sizeof(float), poses, stdout) == poses) && fflush(stdout) == 0;
}

static void frame_header(float* out, u32 revision, const Snapshot* slot) {
  out[0] = slot ? slot->size : shared.size;
  out[1] = (float)(slot ? slot->n : shared.n);
  out[2] = (float)(slot ? slot->shown : 0);
  out[3] = shared.ms;
  out[5] = shared.p95;
  out[6] = shared.running ? shared.hz : 0.0f;
  out[9] = (float)(slot ? slot->tick : shared.tick);
  memcpy(&out[10], &revision, sizeof(revision));
  out[11] = (float)shared.tick;
}

static bool read_frame(u32 after) {
  float header[HEADER_WORDS] = {0};
  Snapshot* slot = NULL;
  pthread_mutex_lock(&mutex);
  if (shared.running && shared.limit) shared.want = true;
  u32 revision = shared.latest >= 0 ? engine.ring[shared.latest].revision : shared.revision;
  if (shared.latest >= 0 && revision != after) {
    slot = &engine.ring[shared.latest];
    slot->readers++;
  }
  frame_header(header, revision, slot);
  pthread_mutex_unlock(&mutex);
  bool ok = send_packet(header, HEADER_WORDS, slot);
  if (slot) {
    pthread_mutex_lock(&mutex);
    slot->readers--;
    pthread_mutex_unlock(&mutex);
  }
  return ok;
}

static bool control(Request req) {
  float header[HEADER_WORDS] = {0};
  pthread_mutex_lock(&mutex);
  shared.request = req;
  shared.finished = false;
  shared.queued = true;
  pthread_cond_broadcast(&wake);
  while (!shared.finished) pthread_cond_wait(&wake, &mutex);
  if (req.op == BENCH) memcpy(header, shared.result, sizeof(shared.result));
  else frame_header(header, shared.revision, NULL);
  pthread_mutex_unlock(&mutex);
  return send_packet(header, req.op == BENCH ? BENCH_WORDS : HEADER_WORDS, NULL);
}

static bool valid(Request req) {
  if (req.op < RESET || req.op > DRAG || req.limit > MAX_BODIES) return false;
  if ((req.op == RESET || req.op == RESIZE || req.op == BENCH) &&
      (req.n < 100 || req.n > MAX_BODIES)) return false;
  return req.op != BENCH || (req.steps >= 1 && req.steps <= MAX_STEPS && req.warmup <= 120);
}

int main(int argc, char** argv) {
  if (argc == 2 && strcmp(argv[1], "--compile-only") == 0) {
    CUdevice device = initialize_cuda();
    CUDA(cuModuleUnload(load_module(device)));
    CUDA(cuDevicePrimaryCtxRelease(device));
    return 0;
  }
  _setmode(_fileno(stdin), _O_BINARY);
  _setmode(_fileno(stdout), _O_BINARY);
  LARGE_INTEGER frequency;
  QueryPerformanceFrequency(&frequency);
  ticksPerMs = (double)frequency.QuadPart / 1000.0;

  pthread_t worker;
  if (pthread_create(&worker, NULL, gpu_loop, NULL)) {
    fputs("Could not start the CUDA worker.\n", stderr);
    return 1;
  }
  pthread_mutex_lock(&mutex);
  while (!shared.ready) pthread_cond_wait(&wake, &mutex);
  pthread_mutex_unlock(&mutex);
  Request req;
  while (fread(&req, sizeof(req), 1, stdin) == 1 && req.op) {
    if (!valid(req)) {
      fputs("Invalid Bend physics request.\n", stderr);
      break;
    }
    if (!(req.op == FRAME ? read_frame(req.steps) : control(req))) break;
  }
  pthread_mutex_lock(&mutex);
  shared.quit = true;
  pthread_cond_broadcast(&wake);
  pthread_mutex_unlock(&mutex);
  pthread_join(worker, NULL);
  return 0;
}
