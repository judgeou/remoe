#pragma once
#include <Windows.h>
#include <chrono>
#include <cstdio>
#include <condition_variable>
#include <deque>
#include <functional>
#include <future>
#include <iostream>
#include <mutex>
#include <string>
#include <thread>
#include <utility>

namespace remoe {
// Only this window/hook-free thread changes its desktop. Never change the
// desktop of a libdatachannel callback, UI thread or clipboard owner window.
class InputDesktopThread {
public:
    static constexpr DWORD kCaptureAccess =
        DESKTOP_READOBJECTS | DESKTOP_WRITEOBJECTS | DESKTOP_SWITCHDESKTOP;
    // SendInput on Winlogon additionally needs journal-playback access even
    // when the caller is SYSTEM and SetThreadDesktop has already succeeded.
    // This requests an access right; it does NOT install a journaling hook.
    static constexpr DWORD kInputAccess = kCaptureAccess | DESKTOP_JOURNALPLAYBACK;
    struct State {
        bool available = false;
        bool default_desktop = false;
        unsigned long long generation = 0;
    };
    // The optional opener lets tests attach to private, non-visible desktops
    // without locking the workstation or calling SwitchDesktop.
    explicit InputDesktopThread(std::function<void()> before_leave = {},
                                std::function<HDESK()> opener = {},
                                DWORD desired_access = kCaptureAccess,
                                const char* role = "capture")
        : before_leave_(std::move(before_leave)), opener_(std::move(opener)),
          desired_access_(desired_access), role_(role), thread_([this] { loop(); }) {}
    ~InputDesktopThread() {
        { std::lock_guard lock(mutex_); stopping_ = true; }
        changed_.notify_one();
        thread_.join();
    }
    InputDesktopThread(const InputDesktopThread&) = delete;
    InputDesktopThread& operator=(const InputDesktopThread&) = delete;

    // Synchronous and serialized: never replay buffered credentials after a
    // desktop becomes accessible again. Exceptions propagate to the caller.
    void run(std::function<void(State)> function) {
        std::packaged_task<void(State)> task(std::move(function));
        auto done = task.get_future();
        { std::lock_guard lock(mutex_); tasks_.push_back(std::move(task)); }
        changed_.notify_one();
        done.get();
    }
    // Never queue a rejected event for the next desktop. run() refreshes the
    // attachment first and waits until the callback has returned.
    template <typename Fn>
    void dispatch_input(Fn&& fn) {
        run([&](State desktop) {
            if (desktop.available) fn(desktop);
        });
    }

private:
    static std::wstring name(HDESK desktop) {
        wchar_t value[256]{};
        DWORD needed = 0;
        if (!GetUserObjectInformationW(desktop, UOI_NAME, value, sizeof(value), &needed)) return {};
        return value;
    }
    void leave() {
        if (state_.available) {
            if (before_leave_) before_leave_();
            ++state_.generation;
        }
        state_.available = false;
        state_.default_desktop = false;
    }
    void unavailable(DWORD error) {
        leave();
        if (last_error_ != error) {
            std::fprintf(stderr, "Desktop worker [%s] unavailable, Win32=%lu; access=0x%08lX\n",
                         role_.c_str(), error, desired_access_);
            last_error_ = error;
        }
    }
    void refresh() {
        HDESK next = opener_ ? opener_() : OpenInputDesktop(0, FALSE,
            desired_access_);
        if (!next) { unavailable(GetLastError()); return; }
        const auto next_name = name(next);
        if (next_name.empty()) {
            const DWORD error = GetLastError();
            CloseDesktop(next);
            unavailable(error);
            return;
        }
        if (state_.available && next_name == current_name_) {
            CloseDesktop(next);
            return;
        }
        leave();
        if (!SetThreadDesktop(next)) {
            const DWORD error = GetLastError();
            CloseDesktop(next);
            unavailable(error);
            return;
        }
        if (owned_) CloseDesktop(owned_);
        owned_ = next;
        current_name_ = next_name;
        state_.available = true;
        state_.default_desktop = _wcsicmp(next_name.c_str(), L"Default") == 0;
        ++state_.generation;
        last_error_ = ERROR_SUCCESS;
        std::fprintf(stderr, "Desktop worker [%s] attached to %ls; access=0x%08lX; thread=%lu\n",
                     role_.c_str(), next_name.c_str(), desired_access_, GetCurrentThreadId());
    }
    void loop() {
        HDESK original = GetThreadDesktop(GetCurrentThreadId()); // borrowed
        for (;;) {
            std::packaged_task<void(State)> task;
            {
                std::unique_lock lock(mutex_);
                changed_.wait_for(lock, std::chrono::milliseconds(100),
                    [this] { return stopping_ || !tasks_.empty(); });
                if (stopping_ && tasks_.empty()) break;
                if (!tasks_.empty()) { task = std::move(tasks_.front()); tasks_.pop_front(); }
            }
            refresh();
            if (task.valid()) task(state_);
        }
        if (before_leave_) before_leave_();
        SetThreadDesktop(original);
        if (owned_) CloseDesktop(owned_);
    }
    std::function<void()> before_leave_;
    std::function<HDESK()> opener_;
    DWORD desired_access_;
    std::string role_;
    std::mutex mutex_;
    std::condition_variable changed_;
    std::deque<std::packaged_task<void(State)>> tasks_;
    bool stopping_ = false;
    State state_;
    HDESK owned_ = nullptr;
    std::wstring current_name_;
    DWORD last_error_ = ERROR_SUCCESS;
    std::thread thread_;
};
} // namespace remoe
