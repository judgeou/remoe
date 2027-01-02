#include "input_desktop_thread.h"
#include <atomic>
#include <iostream>
#include <stdexcept>
#include <vector>

void require(bool value, const char* message) {
    if (!value) throw std::runtime_error(message);
}
int main() {
    try {
        const auto suffix = std::to_wstring(GetCurrentProcessId());
        const auto first_name = L"remoe-test-a-" + suffix;
        const auto second_name = L"remoe-test-b-" + suffix;
        static_assert((remoe::InputDesktopThread::kInputAccess & DESKTOP_JOURNALPLAYBACK) != 0);
        static_assert((remoe::InputDesktopThread::kCaptureAccess & DESKTOP_JOURNALPLAYBACK) == 0);
        constexpr DWORD rights = remoe::InputDesktopThread::kInputAccess | DESKTOP_CREATEWINDOW;
        HDESK first = CreateDesktopW(first_name.c_str(), nullptr, nullptr, 0, GENERIC_ALL, nullptr);
        HDESK second = CreateDesktopW(second_name.c_str(), nullptr, nullptr, 0, GENERIC_ALL, nullptr);
        require(first && second, "Create private test desktops");
        std::atomic_int selected{0};
        std::atomic_int leaves{0};
        unsigned long long generation = 0;
        DWORD worker_id = 0;
        const DWORD caller_id = GetCurrentThreadId();
        const HDESK caller_desktop = GetThreadDesktop(caller_id);
        {
            remoe::InputDesktopThread worker([&] { ++leaves; }, [&]() -> HDESK {
                if (selected == 2) { SetLastError(ERROR_ACCESS_DENIED); return nullptr; }
                return OpenDesktopW(selected == 0 ? first_name.c_str() : second_name.c_str(),
                                    0, FALSE, rights);
            }, remoe::InputDesktopThread::kInputAccess, "input-test");
            worker.run([&](auto state) {
                require(state.available && !state.default_desktop, "Initial attachment");
                generation = state.generation;
                worker_id = GetCurrentThreadId();
                require(worker_id != caller_id, "Dedicated thread");
            });
            worker.run([&](auto state) { require(state.generation == generation, "Stable generation"); });
            selected = 1;
            worker.run([&](auto state) {
                require(state.available && state.generation > generation, "Desktop switch");
                require(leaves == 1, "Release old inputs before switch");
                require(GetCurrentThreadId() == worker_id, "Stable worker thread");
                generation = state.generation;
            });
            selected = 2;
            worker.run([&](auto state) {
                require(!state.available && !state.default_desktop, "Fail closed on denied desktop");
                require(state.generation > generation && leaves == 2, "Release on access loss");
                generation = state.generation;
            });
            worker.run([&](auto state) { require(!state.available && leaves == 2, "No repeated release"); });
            int deliveries = 0;
            worker.dispatch_input([&](auto) { ++deliveries; });
            require(deliveries == 0, "Discard input while no desktop is available");
            selected = 0;
            worker.run([&](auto state) {
                require(state.available && state.generation > generation, "Recover after denial");
            });
            require(deliveries == 0, "Do not replay rejected input after recovery");
            worker.dispatch_input([&](auto) { ++deliveries; });
            require(deliveries == 1, "Only a new event reaches the recovered desktop");
            bool exception_seen = false;
            try { worker.run([](auto) { throw std::runtime_error("task error"); }); }
            catch (const std::runtime_error&) { exception_seen = true; }
            require(exception_seen, "Propagate task exceptions");
            worker.run([](auto state) { require(state.available, "Worker survives task error"); });
            std::vector<std::thread> callers;
            int count = 0;
            for (int i = 0; i < 4; ++i) callers.emplace_back([&] {
                for (int j = 0; j < 25; ++j) worker.run([&](auto) { ++count; });
            });
            for (auto& caller : callers) caller.join();
            require(count == 100, "Concurrent callers serialized");
            HWND blocker = nullptr;
            worker.run([&](auto) {
                blocker = CreateWindowExW(0, L"STATIC", L"", 0, 0, 0, 0, 0,
                                           HWND_MESSAGE, nullptr, GetModuleHandleW(nullptr), nullptr);
                require(blocker != nullptr, "Create invisible busy-thread test window");
            });
            selected = 1;
            worker.run([&](auto state) {
                // A thread with a USER window cannot change desktop. Fail closed,
                // and release old input exactly once even when attachment fails.
                DestroyWindow(blocker);
                require(!state.available && leaves == 3, "Failed attachment cleans up once");
            });
            worker.run([](auto state) { require(state.available, "Retry after busy-thread failure"); });
        }
        require(leaves == 4, "Final cleanup");
        require(GetThreadDesktop(caller_id) == caller_desktop, "Never change caller desktop");
        require(CloseDesktop(first) && CloseDesktop(second), "Release desktop handles");
        std::cout << "Private-desktop switch, denial, recovery, cleanup and serialization passed.\n";
        return 0;
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
