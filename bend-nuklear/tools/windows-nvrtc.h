// The loader opens NVRTC only when the precompiled CUDA image needs rebuilding.
static FARPROC bend_nvrtc_symbol(const char* name) {
  static HMODULE toolkit;
  if (!toolkit) toolkit = LoadLibraryA("nvrtc64_120_0.dll");
  if (!toolkit) {
    fputs("Bend CUDA cache needs CUDA 12 NVRTC. Add the CUDA bin folder to PATH.\n", stderr);
    return NULL;
  }
  return GetProcAddress(toolkit, name);
}

#define NVRTC_PROXY(name, parameters, ...) \
  static nvrtcResult bend_win_##name parameters { \
    __typeof__(&name) fn = (__typeof__(&name))bend_nvrtc_symbol(#name); \
    return fn ? fn(__VA_ARGS__) : NVRTC_ERROR_INTERNAL_ERROR; \
  }

NVRTC_PROXY(nvrtcCreateProgram,
  (nvrtcProgram* p, const char* source, const char* name, int n, const char* const* headers,
    const char* const* includes), p, source, name, n, headers, includes)
NVRTC_PROXY(nvrtcCompileProgram, (nvrtcProgram p, int n, const char* const* flags), p, n, flags)
NVRTC_PROXY(nvrtcGetProgramLogSize, (nvrtcProgram p, size_t* n), p, n)
NVRTC_PROXY(nvrtcGetProgramLog, (nvrtcProgram p, char* log), p, log)
NVRTC_PROXY(nvrtcGetCUBINSize, (nvrtcProgram p, size_t* n), p, n)
NVRTC_PROXY(nvrtcGetCUBIN, (nvrtcProgram p, char* image), p, image)
NVRTC_PROXY(nvrtcDestroyProgram, (nvrtcProgram* p), p)

#undef NVRTC_PROXY
#define nvrtcCreateProgram bend_win_nvrtcCreateProgram
#define nvrtcCompileProgram bend_win_nvrtcCompileProgram
#define nvrtcGetProgramLogSize bend_win_nvrtcGetProgramLogSize
#define nvrtcGetProgramLog bend_win_nvrtcGetProgramLog
#define nvrtcGetCUBINSize bend_win_nvrtcGetCUBINSize
#define nvrtcGetCUBIN bend_win_nvrtcGetCUBIN
#define nvrtcDestroyProgram bend_win_nvrtcDestroyProgram
