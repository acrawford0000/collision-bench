#include "engine.hpp"
#include <algorithm>
#include <stdexcept>

namespace {
void fail(const char* operation) {
    throw std::runtime_error(std::string(operation) + " (Windows " + std::to_string(GetLastError()) + ").");
}
void closeHandle(HANDLE& handle) {
    if (handle && handle != INVALID_HANDLE_VALUE) CloseHandle(handle);
    handle = nullptr;
}
void readExact(HANDLE pipe, void* data, DWORD bytes) {
    auto* target = static_cast<char*>(data);
    while (bytes) {
        DWORD got = 0;
        if (!ReadFile(pipe, target, bytes, &got, nullptr) || !got) fail("Could not read the Bend engine reply");
        target += got;
        bytes -= got;
    }
}
}

Engine::Engine(const std::filesystem::path& exe) {
    HANDLE stdinRead = nullptr, stdoutWrite = nullptr, errors = nullptr;
    try {
        SECURITY_ATTRIBUTES inherit{sizeof(inherit), nullptr, TRUE};
        if (!CreatePipe(&stdinRead, &input_, &inherit, 0) || !CreatePipe(&output_, &stdoutWrite, &inherit, 0) ||
            !SetHandleInformation(input_, HANDLE_FLAG_INHERIT, 0) ||
            !SetHandleInformation(output_, HANDLE_FLAG_INHERIT, 0)) fail("Could not create Bend engine pipes");
        std::error_code ignored;
        auto log = std::filesystem::temp_directory_path(ignored) /
            (L"Bend-Nuklear-engine-" + std::to_wstring(GetCurrentProcessId()) + L".log");
        errors = CreateFileW(log.c_str(), GENERIC_WRITE, FILE_SHARE_READ, &inherit,
                             CREATE_ALWAYS, FILE_ATTRIBUTE_TEMPORARY, nullptr);
        if (errors == INVALID_HANDLE_VALUE) {
            errors = CreateFileW(L"NUL", GENERIC_WRITE, FILE_SHARE_WRITE, &inherit, OPEN_EXISTING, 0, nullptr);
            if (errors == INVALID_HANDLE_VALUE) fail("Could not open the Bend engine error stream");
            log.clear();
        }
        changed_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        if (!changed_) fail("Could not create the Bend engine notification event");
        job_ = CreateJobObjectW(nullptr, nullptr);
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
        limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        if (job_ && !SetInformationJobObject(job_, JobObjectExtendedLimitInformation, &limits, sizeof(limits)))
            closeHandle(job_);
        STARTUPINFOW startup{};
        startup.cb = sizeof(startup);
        startup.dwFlags = STARTF_USESTDHANDLES;
        startup.hStdInput = stdinRead;
        startup.hStdOutput = stdoutWrite;
        startup.hStdError = errors;
        PROCESS_INFORMATION child{};
        if (!CreateProcessW(exe.c_str(), nullptr, nullptr, nullptr, TRUE, CREATE_NO_WINDOW,
                            nullptr, nullptr, &startup, &child)) fail("Could not launch bin\\BendPhysics.exe");
        process_ = child.hProcess;
        CloseHandle(child.hThread);
        if (job_ && !AssignProcessToJobObject(job_, process_)) closeHandle(job_);
        closeHandle(stdinRead);
        closeHandle(stdoutWrite);
        closeHandle(errors);
        worker_ = std::thread([this, log] {
            work();
            if (!log.empty()) {
                std::lock_guard guard(lock_);
                if (!status_.error.empty()) status_.error += " Engine log: " + log.u8string();
                else {
                    std::error_code error;
                    std::filesystem::remove(log, error);
                }
            }
            SetEvent(changed_);
        });
    } catch (...) {
        closeHandle(stdinRead); closeHandle(stdoutWrite); closeHandle(errors);
        closeHandle(input_); closeHandle(output_); closeHandle(process_); closeHandle(job_); closeHandle(changed_);
        throw;
    }
}

Engine::~Engine() {
    {
        std::lock_guard guard(lock_);
        quit_ = true;
        poll_ = pollNotify_ = false;
        wake_.notify_one();
    }
    if (worker_.joinable()) worker_.join();
    closeHandle(input_);
    if (WaitForSingleObject(process_, 3000) == WAIT_TIMEOUT) {
        TerminateProcess(process_, 1);
        WaitForSingleObject(process_, 1000);
    }
    closeHandle(output_); closeHandle(process_); closeHandle(job_); closeHandle(changed_);
}

bool Engine::control(Request request) {
    std::lock_guard guard(lock_);
    if (status_.active || !status_.error.empty()) return false;
    status_.active = true;
    status_.result.reset();
    control_ = request;
    if (request.op != Step) drag_.reset();
    poll_ = pollNotify_ = false;
    wake_.notify_one();
    return true;
}

void Engine::drag(Request request) {
    std::lock_guard guard(lock_);
    if (status_.active || !status_.error.empty()) return;
    drag_ = request;
    wake_.notify_one();
}

void Engine::poll(bool notify) {
    std::lock_guard guard(lock_);
    if (status_.active || !status_.error.empty()) return;
    poll_ = true;
    pollNotify_ |= notify;
    wake_.notify_one();
}

void Engine::holdFrames() {
    std::lock_guard guard(lock_);
    poll_ = pollNotify_ = false;
}
Status Engine::status() {
    std::lock_guard guard(lock_);
    return status_;
}

void Engine::run(Request request, std::optional<BenchResult>& result) {
    if (request.op == Frame) request.steps = revision_;
    DWORD written = 0;
    if (!WriteFile(input_, &request, sizeof(request), &written, nullptr) || written != sizeof(request))
        fail("Could not send the Bend engine request");
    DWORD bytes = 0;
    readExact(output_, &bytes, sizeof(bytes));
    if (request.op == Bench) {
        result.emplace();
        if (bytes != sizeof(BenchResult)) throw std::runtime_error("Invalid Bend benchmark packet.");
        readExact(output_, result->data(), bytes);
        return;
    }
    Header header;
    if (bytes < sizeof(header) || bytes > sizeof(header) + MaxBodies * sizeof(Pose))
        throw std::runtime_error("Invalid Bend snapshot size.");
    readExact(output_, &header, sizeof(header));
    if (!(header.shown >= 0 && header.shown <= MaxBodies) ||
        bytes != sizeof(header) + static_cast<unsigned>(header.shown) * sizeof(Pose))
        throw std::runtime_error("Invalid Bend pose count.");
    std::shared_ptr<Snapshot> snapshot;
    if (header.shown) {
        snapshot = std::make_shared<Snapshot>();
        snapshot->header = header;
        snapshot->poses.resize(static_cast<unsigned>(header.shown));
        readExact(output_, snapshot->poses.data(), bytes - sizeof(header));
        revision_ = header.revision;
    }
    std::lock_guard guard(lock_);
    status_.header = header;
    if (request.op == Frame) ++status_.responses;
    if (request.op == Reset || request.op == Resize ||
        (request.op == Config && status_.snapshot && request.limit != configuredLimit_)) {
        status_.snapshot.reset();
        revision_ = ~0u;
    }
    if (request.op == Reset || request.op == Resize || request.op == Config) configuredLimit_ = request.limit;
    if (snapshot) status_.snapshot = std::move(snapshot);
}

void Engine::work() {
    try {
        for (;;) {
            Request request{Frame};
            bool control = false, notify = false;
            {
                std::unique_lock guard(lock_);
                wake_.wait(guard, [this] { return quit_ || control_ || drag_ || poll_; });
                if (quit_) break;
                if (control_ && (control_->op != Step || !drag_)) {
                    request = *control_;
                    control_.reset();
                    control = true;
                } else if (drag_) {
                    request = *drag_;
                    drag_.reset();
                } else {
                    notify = pollNotify_;
                    poll_ = pollNotify_ = false;
                    ++status_.queries;
                }
            }
            std::optional<BenchResult> result;
            run(request, result);
            if (notify) SetEvent(changed_);
            if (control) {
                std::lock_guard guard(lock_);
                status_.active = false;
                status_.completed = request.op;
                status_.result = result;
                SetEvent(changed_);
            }
        }
    } catch (const std::exception& error) {
        std::lock_guard guard(lock_);
        status_.active = false;
        status_.error = error.what();
    }
    closeHandle(input_);
    if (WaitForSingleObject(process_, 3000) == WAIT_TIMEOUT) TerminateProcess(process_, 1);
}


