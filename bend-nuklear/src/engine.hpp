#pragma once
#include <windows.h>
#include <array>
#include <condition_variable>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

constexpr unsigned MaxBodies = 250000;
enum Operation : unsigned { Reset = 1, Step, Frame, Bench, Resize, Config, Drag };

struct Request {
    Operation op;
    unsigned count = 0, limit = 0, steps = 0, warmup = 0, held = 0;
    float x = 0, y = 0;
};
struct Pose { float x, y, radius, cosine, sine, shape; };
struct Header {
    float world = 0, count = 0, shown = 0, ms = 0, unused1 = 0, p95 = 0, hz = 0;
    float unused2 = 0, unused3 = 0, poseTick = 0;
    unsigned revision = 0;
    float physicsTick = 0;
};
static_assert(sizeof(Pose) == 24 && sizeof(Header) == 48 && sizeof(Request) == 32);

struct Snapshot { Header header; std::vector<Pose> poses; };
using BenchResult = std::array<float, 10>;

struct Status {
    Header header;
    std::shared_ptr<const Snapshot> snapshot;
    std::optional<BenchResult> result;
    Operation completed = Frame;
    std::uint64_t queries = 0, responses = 0;
    bool active = false;
    std::string error;
};

class Engine {
public:
    explicit Engine(const std::filesystem::path& exe);
    ~Engine();
    Engine(const Engine&) = delete;
    Engine& operator=(const Engine&) = delete;
    bool control(Request request);
    void drag(Request request);
    void poll(bool notify = false);
    void holdFrames();
    Status status();
    HANDLE event() const { return changed_; }

private:
    void run(Request request, std::optional<BenchResult>& result);
    void work();
    HANDLE input_ = nullptr, output_ = nullptr, process_ = nullptr, job_ = nullptr;
    HANDLE changed_ = nullptr;
    std::mutex lock_;
    std::condition_variable wake_;
    std::thread worker_;
    std::optional<Request> control_, drag_;
    Status status_;
    bool quit_ = false, poll_ = false, pollNotify_ = false;
    unsigned revision_ = ~0u, configuredLimit_ = 0;
};

