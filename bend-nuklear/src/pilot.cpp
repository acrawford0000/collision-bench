#include "graphics.hpp"
#include <chrono>
#include <fstream>
#include <stdexcept>

using Clock = std::chrono::steady_clock;
static LRESULT CALLBACK windowProc(HWND window, UINT message, WPARAM w, LPARAM l) {
    if (message == WM_DESTROY) { PostQuitMessage(0); return 0; }
    return DefWindowProcW(window, message, w, l);
}
int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR, int) {
    std::ofstream log("pilot.txt");
    try {
        WNDCLASSW cls{};
        cls.hInstance = instance; cls.lpszClassName = L"BendPilot"; cls.lpfnWndProc = windowProc;
        cls.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        RegisterClassW(&cls);
        RECT bounds{0, 0, 480, 480};
        AdjustWindowRect(&bounds, WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU, FALSE);
        HWND window = CreateWindowW(cls.lpszClassName, L"Bend resident snapshot pilot",
            WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU, 100, 100,
            bounds.right-bounds.left, bounds.bottom-bounds.top, nullptr, nullptr, instance, nullptr);
        if (!window) throw std::runtime_error("Window creation failed.");
        Graphics graphics(window, 480, 480);
        wchar_t image[32768]{};
        GetModuleFileNameW(nullptr, image, ARRAYSIZE(image));
        Engine engine(std::filesystem::path(image).parent_path() / L"bin" / L"BendPhysics.exe");
        ShowWindow(window, SW_SHOW);
        engine.control({Reset, 128000, 20000, 1});
        auto start = Clock::now();
        float tickBefore = 0, tickAfter = 0;
        unsigned frames = 0, snapshots = 0, revision = ~0u, queryBefore = 0, queryAfter = 0;
        bool closing = false;
        while (!closing) {
            auto handle = graphics.pacing();
            const auto wait = MsgWaitForMultipleObjectsEx(1, &handle, 200, QS_ALLINPUT, MWMO_INPUTAVAILABLE);
            MSG msg{};
            while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
                if (msg.message == WM_QUIT) closing = true;
                TranslateMessage(&msg);
                DispatchMessageW(&msg);
            }
            if (closing || wait != WAIT_OBJECT_0) continue;
            const auto elapsed = std::chrono::duration<double>(Clock::now() - start).count();
            auto state = engine.status();
            if (!state.error.empty()) throw std::runtime_error(state.error);
            if (elapsed < 2 || elapsed >= 3) engine.poll();
            if (!tickBefore && elapsed >= 2) {
                tickBefore = state.header.physicsTick;
                queryBefore = state.queries;
            }
            if (!tickAfter && elapsed >= 3 && state.queries > queryBefore && state.responses == state.queries) {
                tickAfter = state.header.physicsTick;
                queryAfter = state.queries;
            }
            graphics.clear();
            if (state.snapshot) {
                graphics.bodies(*state.snapshot, {0, 0, 480}, 1, 1);
                ++frames;
                if (state.snapshot->header.revision != revision) {
                    revision = state.snapshot->header.revision;
                    ++snapshots;
                }
            }
            graphics.present();
            if (elapsed >= 4) break;
        }
        log << "presented_body_frames=" << frames << " unique_snapshots=" << snapshots
            << " tick_before=" << tickBefore << " tick_after=" << tickAfter
            << " queries_before=" << queryBefore << " queries_after_recovery=" << queryAfter << '\n';
        return frames && snapshots && tickAfter > tickBefore ? 0 : 2;
    } catch (const std::exception& e) { log << e.what() << '\n'; return 1; }
}
