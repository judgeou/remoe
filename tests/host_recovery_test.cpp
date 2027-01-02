#include "host_recovery.h"
#include "capture_fast_retry.h"
#include "paired_link_liveness.h"
#include <iostream>
#include <stdexcept>
using namespace std::chrono_literals;
void require(bool ok, const char* message) { if (!ok) throw std::runtime_error(message); }
int main() {
    try {
        using Guard = remoe::SessionSwitchGuard;
        const auto t = Guard::Clock::time_point{};
        using Link = remoe::PairedLinkLiveness;
        Link link;
        link.received(t);
        link.clock_request(Link::arm, 1, t);
        require(!link.expired(t + 20s) && !link.expired(t + 21s), "No fast expiry for legacy clients");
        link.clock_request(Link::hello, 2, t + 22s);
        link.clock_request(Link::hello + 1, 3, t + 23s);
        link.clock_request(Link::arm, 4, t + 29s);
        require(!link.expired(t + 36s) && !link.expired(t + 37s), "No stale or ordinary CCLK opt-in");
        link.clock_request(Link::hello, 5, t + 38s);
        link.clock_request(Link::arm, 6, t + 39s);
        require(!link.expired(t + 44999ms), "Allow transient loss");
        require(!link.expired(t + 45s), "First silent tick needs confirmation");
        link.received(t + 45300ms);
        require(!link.expired(t + 46s), "Incoming RTCP or input rescues an idle desktop");
        require(!link.expired(t + 52s) && !link.expired(t + 62s), "No immediate expiry after host sleep");
        require(!link.expired(t + 62499ms), "Allow callbacks to drain");
        require(link.expired(t + 62500ms), "Silence after opt-in releases the old session");
        auto stable = [&](Link& fast) {
            fast.clock_request(Link::hello, 1, t);
            for (int i = 1; i <= 6; ++i) {
                fast.received(t + i * 500ms);
                fast.clock_request(Link::arm, i * 500000ULL, t + i * 500ms);
            }
        };
        Link fast;
        stable(fast);
        require(!fast.expired(t + 6499ms) && !fast.expired(t + 6500ms), "Fast grace needs confirmation");
        require(fast.expired(t + 7000ms), "Stable half-second cadence allows four second expiry");
        Link delayed;
        stable(delayed);
        delayed.received(t + 4s);
        delayed.clock_request(Link::arm, 3500000ULL, t + 4s);
        require(!delayed.expired(t + 8s) && !delayed.expired(t + 9s), "Delayed packet returns to normal grace");
        Link recovered;
        stable(recovered);
        require(!recovered.expired(t + 6500ms), "Do not expire on first poll");
        recovered.received(t + 6800ms);
        require(!recovered.expired(t + 7s) && !recovered.expired(t + 11s) &&
                !recovered.expired(t + 12s), "Receiver feedback cancels fast expiry even without probes");


        remoe::CaptureFastRetry retry;
        require(!retry.try_next_frame(t, false, false, true), "Resize uses geometry rebuild");
        require(!retry.try_next_frame(t, true, true, true), "Respect rebuild holdoff");
        require(!retry.try_next_frame(t, true, false, false), "Unknown failure uses full recovery");
        require(retry.try_next_frame(t, true, false, true), "Transient capture loss: no 100 ms sleep");
        require(retry.try_next_frame(t + 33ms, true, false, true), "Second paced attempt at 30 FPS");
        require(!retry.try_next_frame(t + 66ms, true, false, true), "Persistent failure must escalate");
        require(!retry.try_next_frame(t + 1499ms, true, false, true), "Do not flood an unstable output");
        require(retry.try_next_frame(t + 1500ms, true, false, true), "Fresh budget after cooldown");

        Guard guard;
        require(guard.should_change({}, 1, t), "Start initial worker immediately");
        require(!guard.should_change(1, {}, t), "Do not stop on transient missing WTS session");
        require(!guard.should_change(1, {}, t + 9s), "Missing session grace");
        require(!guard.should_change(1, 1, t + 9500ms), "Unlock returns to same worker");
        require(!guard.should_change(1, {}, t + 10s), "Reset missing-session timer");
        require(guard.should_change(1, {}, t + 20s), "Stop after persistent missing session");
        require(!guard.should_change(1, 2, t + 21s), "Debounce genuine session change");
        require(!guard.should_change(1, 3, t + 22s), "Unstable target resets debounce");
        require(!guard.should_change(1, 3, t + 23s), "Still debounce");
        require(guard.should_change(1, 3, t + 24s), "Switch to stable different session");
        require(!guard.should_change(3, 3, t + 25s), "No restart after switch");

        remoe::MediaRecovery media;
        require(media.ready(t), "Initial media work allowed");
        require(media.failed(t), "First media failure does not close transport");
        require(!media.ready(t + 249ms) && media.ready(t + 250ms), "Back off retries");
        auto now = t + 250ms;
        for (unsigned i = 1; i < remoe::MediaRecovery::kMaxFailures; ++i) {
            const bool retryMedia = media.failed(now);
            require(retryMedia == (i + 1 < remoe::MediaRecovery::kMaxFailures), "Bound consecutive failures");
            now += 2s;
        }
        require(media.exhausted() && !media.ready(now + 1h), "Do not retry permanently broken media forever");
        media.succeeded();
        require(media.failures() == 0 && media.ready(now), "Successful frame resets retry budget");
        require(media.failed(now) && !media.exhausted(), "Recovery budget reusable after success");
        std::cout << "Transient WTS unlock, stable session change and bounded media retry tests passed.\n";
        return 0;
    } catch (const std::exception& e) { std::cerr << e.what() << '\n'; return 1; }
}
