// Real local WebRTC control channel: old and new clients, one answerer implementation.
#include "protocol.h"
#include "paired_link_liveness.h"
#include "paired_wire.h"
#include "webrtc_transport.h"
#include <rtc/rtc.hpp>
#include <array>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <deque>
#include <iostream>
#include <mutex>
#include <stdexcept>
#include <thread>

namespace {
using namespace std::chrono_literals;
using Transport = remoe::WebRtcTransport;
struct Event { bool answer, description; std::string body, metadata; };
struct State {
    std::mutex mutex;
    std::condition_variable changed;
    std::deque<Event> signals;
    bool failed = false, video = false, config = false, header = false, ready = false;
    bool chunk = false;
    bool offered = false, selected = false, paused = false, stopped = false, resumed = false, reselected = false;
    remoe::protocol::ClockSyncRequest probe{};
    bool got_probe = false, got_echo = false;
    void post(Event e) {
        std::lock_guard guard(mutex);
        signals.push_back(std::move(e));
        changed.notify_one();
    }
    void mark(bool& flag) {
        std::lock_guard guard(mutex);
        flag = true;
        changed.notify_one();
    }
};

void run(std::uint16_t wire, bool files, bool independent = false, bool hdr = false, bool tagged = false) {
    const auto state = std::make_shared<State>();
    remoe::protocol::ClientConfig config;
    config.version = wire;
    config.flags = wire == 11 ? 0x3bu : (files ? 0x7fbu : 0x17bu);
    if (independent) config.flags = 0x8efu;
    if (hdr) config.flags |= remoe::paired_wire::kClientHdr10;
    if (tagged) config.flags |= remoe::paired_wire::kClientHdrSwitch;
    Transport::Configuration serverConfig;
    serverConfig.video_direction = Transport::VideoDirection::SendOnly;
    serverConfig.paired_control = true;
    serverConfig.paired_file = files;
    serverConfig.paired_hdr10 = hdr;
    serverConfig.enable_video_data_channel = hdr;
    if (independent) {
        serverConfig.enable_video_data_channel = true;
        serverConfig.video_codecs = {Transport::VideoCodec::H265, Transport::VideoCodec::H264};
    }
    serverConfig.bind_address = "127.0.0.1";
    Transport::Callbacks cb;
    cb.on_local_description = [state](auto d) { state->post({true, true, d.sdp, d.type}); };
    cb.on_local_candidate = [state](auto c) { state->post({true, false, c.candidate, c.mid}); };
    cb.on_error = [state](auto) { state->mark(state->failed); };
    cb.on_closed = [state] { state->mark(state->failed); };
    cb.on_video_open = [state] { state->mark(state->video); };
    cb.on_binary = [state, config](const auto& data) {
        using namespace remoe::protocol;
        if (data.size() == sizeof(remoe::paired_wire::HdrMessage) &&
            remoe::paired_wire::read_u32(data, 0) == remoe::paired_wire::kHdrMagic &&
            remoe::paired_wire::read_u16(data, 4) == 11) {
            switch (remoe::paired_wire::read_u32(data, 8)) {
            case 1: case 0x10001: state->mark(state->selected); return;
            case 0x18000: state->mark(state->paused); return;
            case 0x30002: state->mark(state->reselected); return;
            default: state->mark(state->failed); return;
            }
        }
        if (data.size() == sizeof(ClockSyncRequest) && config.version == 12) {
            ClockSyncRequest request;
            std::memcpy(&request, data.data(), sizeof(request));
            if (request.magic == kClockSyncMagic && request.version == kVersion &&
                request.header_size == sizeof(request) && request.reserved == 0) {
                std::lock_guard guard(state->mutex);
                state->probe = request;
                state->got_probe = true;
                state->changed.notify_one();
                return;
            }
        }
        if (data.size() == sizeof(ClientConfig)) {
            auto expected = config;
            expected.version = kVersion;
            if (!std::memcmp(data.data(), &expected, sizeof(expected))) { state->mark(state->config); return; }
        } else if (data.size() == sizeof(StreamReady)) {
            StreamReady ack;
            if (!std::memcmp(data.data(), &ack, sizeof(ack))) { state->mark(state->ready); return; }
        }
        state->mark(state->failed);
    };
    Transport host(serverConfig, std::move(cb));
    rtc::Configuration clientConfig;
    clientConfig.bindAddress = "127.0.0.1";
    clientConfig.disableAutoNegotiation = true;
    rtc::PeerConnection peer(clientConfig);
    peer.onLocalDescription([state](auto d) { state->post({false, true, std::string(d), d.typeString()}); });
    peer.onLocalCandidate([state](auto c) { state->post({false, false, std::string(c), c.mid()}); });
    rtc::Description::Video video("0", rtc::Description::Direction::RecvOnly);
    if (independent) video.addH264Codec(96);
    else video.addAV1Codec(96);
    auto picture = peer.addTrack(video);
    remoe::protocol::StreamHeader stream;
    if (independent) stream.codec = remoe::protocol::kCodecH265;
    std::shared_ptr<rtc::DataChannel> video_data;
    const auto attach_video = [&] {
        video_data = peer.createDataChannel(serverConfig.video_data_channel_label);
        video_data->onMessage([state](rtc::message_variant message) {
            const auto* payload = std::get_if<rtc::binary>(&message);
            if (payload && payload->size() == 4 && !std::memcmp(payload->data(), "VCHK", 4))
                state->mark(state->chunk);
            else state->mark(state->failed);
        });
    };
    if (independent) attach_video();
    stream.width = 3440; stream.height = 1440; stream.fps_num = 60; stream.bitrate_bps = 20000000;
    auto control = peer.createDataChannel(serverConfig.data_channel_label);
    control->onMessage([state, stream, wire](rtc::message_variant message) {
        const auto* payload = std::get_if<rtc::binary>(&message);
        if (payload && payload->size() == sizeof(remoe::paired_wire::HdrMessage)) {
            remoe::paired_wire::HdrMessage msg;
            std::memcpy(&msg, payload->data(), sizeof(msg));
            if (msg.magic == remoe::paired_wire::kHdrMagic && msg.version == wire &&
                (msg.codecs == 3 || msg.codecs == 0x10003 || msg.codecs == 0x30003) &&
                msg.width == 1720 && msg.height == 720) {
                state->mark(msg.codecs == 0x30003 ? state->resumed : state->offered); return;
            }
            if (msg.magic == remoe::paired_wire::kHdrMagic && msg.version == wire &&
                msg.codecs == 0x20000 && !msg.width && !msg.height) {
                state->mark(state->stopped); return;
            }
        }
        if (payload && wire == 12 && payload->size() == sizeof(remoe::protocol::ClockSyncResponse)) {
            remoe::protocol::ClockSyncResponse echo;
            std::memcpy(&echo, payload->data(), sizeof(echo));
            std::lock_guard guard(state->mutex);
            state->got_echo = echo.magic == remoe::protocol::kClockSyncMagic && echo.version == wire &&
                echo.header_size == sizeof(echo) && echo.reserved == 0 &&
                echo.sequence == state->probe.sequence && echo.client_send_us == state->probe.client_send_us;
            if (!state->got_echo) state->failed = true;
            state->changed.notify_one();
            return;
        }
        auto expected = stream;
        expected.version = wire;
        if (payload && payload->size() == sizeof(expected) &&
            std::memcmp(payload->data(), &expected, sizeof(expected)) == 0) state->mark(state->header);
        else state->mark(state->failed);
    });
    host.start();
    peer.setLocalDescription();
    auto pump = [&](auto done, const char* why) {
        const auto limit = std::chrono::steady_clock::now() + 8s;
        std::unique_lock lock(state->mutex);
        while (!done() && !state->failed) {
            if (std::chrono::steady_clock::now() >= limit) throw std::runtime_error(why);
            if (state->signals.empty()) { state->changed.wait_for(lock, 25ms); continue; }
            auto ev = std::move(state->signals.front());
            state->signals.pop_front();
            lock.unlock();
            if (ev.answer && ev.description) {
                const auto beforeMedia = ev.body.substr(0, ev.body.find("m="));
                const auto marker = beforeMedia.find("a=x-remoe-paired:12\r\n");
                if (marker == std::string::npos || beforeMedia.find("a=x-remoe-adaptation:1\r\n") == std::string::npos ||
                    (beforeMedia.find("a=x-remoe-webcodecs:1\r\n") != std::string::npos) != (independent || hdr) ||
                    (beforeMedia.find("a=x-remoe-hdr10:1\r\n") != std::string::npos) != hdr ||
                    (beforeMedia.find("a=x-remoe-hdr-switch:1\r\n") != std::string::npos) != hdr ||
                    (beforeMedia.find("a=x-remoe-file:FCLP\r\n") != std::string::npos) != files)
                    throw std::runtime_error("invalid SDP capability advertisement");
                peer.setRemoteDescription(rtc::Description(ev.body, ev.metadata));
            }
            else if (ev.answer) peer.addRemoteCandidate(rtc::Candidate(ev.body, ev.metadata));
            else if (ev.description) host.set_remote_description(ev.body, ev.metadata);
            else host.add_remote_candidate(ev.body, ev.metadata);
            lock.lock();
        }
        if (state->failed) throw std::runtime_error("unexpected paired-control message");
    };
    pump([&] { return state->video && host.is_open() && control->isOpen() && picture->isOpen(); },
         "control or video not ready");
    control->send(reinterpret_cast<const rtc::byte*>(&config), sizeof(config));
    pump([&] { return state->config; }, "configuration never reached answerer");
    if (host.paired_version() != wire || host.paired_client_flags() != config.flags)
        throw std::runtime_error("wrong negotiated version or flags");
    if (independent) {
        using namespace remoe::protocol;
        pump([&] { return host.is_video_data_open() && video_data->isOpen(); }, "video channel not ready");
        if (host.negotiated_video_codec() != Transport::VideoCodec::H264 ||
            remoe::paired_wire::stream_codec({host.paired_version(), host.paired_client_flags()},
                kCodecBitH265, kCodecBitH265 | kCodecBitH264, kCodecH264) != stream.codec)
            throw std::runtime_error("AVC track must allow an independent HEVC stream");
    }
    if (!host.send_binary({reinterpret_cast<const std::uint8_t*>(&stream), sizeof(stream)}))
        throw std::runtime_error("stream header rejected");
    pump([&] { return state->header; }, "bad wire version or desktop size in stream header");
    remoe::protocol::StreamReady ready;
    ready.version = wire;
    control->send(reinterpret_cast<const rtc::byte*>(&ready), sizeof(ready));
    pump([&] { return state->ready; }, "ready never reached host");
    if (hdr) {
        remoe::paired_wire::HdrMessage offer;
        offer.codecs = tagged ? 0x10003 : 3; offer.width = 1720; offer.height = 720;
        if (!host.send_binary({reinterpret_cast<const std::uint8_t*>(&offer), sizeof(offer)}))
            throw std::runtime_error("HDR offer rejected");
        pump([&] { return state->offered; }, "HDR offer not received");
        // Android creates the optional channel only after SDR is ready.
        attach_video();
        pump([&] { return host.is_video_data_open() && video_data->isOpen(); }, "late HDR channel failed");
        auto choice = offer; choice.version = 12; choice.codecs = tagged ? 0x10001 : 1;
        control->send(reinterpret_cast<const rtc::byte*>(&choice), sizeof(choice));
        pump([&] { return state->selected; }, "HDR confirmation not received");
        if (tagged) {
            choice.codecs = 0x18000; choice.width = choice.height = 0;
            control->send(reinterpret_cast<const rtc::byte*>(&choice), sizeof(choice));
            pump([&] { return state->paused; }, "missing HDR pause");
            remoe::paired_wire::HdrMessage sdr; sdr.codecs = 0x20000;
            if (!host.send_binary({reinterpret_cast<const std::uint8_t*>(&sdr), sizeof(sdr)}))
                throw std::runtime_error("SDR monitor rejected");
            pump([&] { return state->stopped; }, "missing SDR switch");
            offer.codecs = 0x30003;
            if (!host.send_binary({reinterpret_cast<const std::uint8_t*>(&offer), sizeof(offer)}))
                throw std::runtime_error("HDR reoffer rejected");
            pump([&] { return state->resumed; }, "missing HDR resume");
            choice = offer; choice.version = 12; choice.codecs = 0x30002;
            control->send(reinterpret_cast<const rtc::byte*>(&choice), sizeof(choice));
            pump([&] { return state->reselected; }, "missing new choice");
            if (!host.is_video_data_open() || !video_data->isOpen() || !picture->isOpen())
                throw std::runtime_error("HDR resume replaced transport");
        }
    }
    if (independent || hdr) {
        const std::uint8_t fragment[] = {'V', 'C', 'H', 'K'};
        if (!host.send_video_binary(fragment)) throw std::runtime_error("channel send failed");
        pump([&] { return state->chunk; }, "data channel not delivered");
    }
    if (hdr) {
        video_data->close();
        pump([&] { return !host.is_video_data_open(); }, "optional channel failed to close");
        if (!host.is_open() || !picture->isOpen() || !control->isOpen())
            throw std::runtime_error("closing HDR also closed SDR");
        // The heartbeat exchange below must still work on this exact connection.
    }
    if (wire == 12) {
        using Link = remoe::PairedLinkLiveness;
        Link link;
        const auto start = Link::Clock::time_point{};
        for (auto tag : {Link::hello, Link::arm}) {
            remoe::protocol::ClockSyncRequest request;
            request.version = wire;
            request.sequence = tag;
            request.client_send_us = tag == Link::hello ? 1000000 : 2000000;
            {
                std::lock_guard guard(state->mutex);
                state->got_probe = state->got_echo = false;
            }
            control->send(reinterpret_cast<const rtc::byte*>(&request), sizeof(request));
            pump([&] { return state->got_probe; }, "v12 CCLK probe not delivered");
            remoe::protocol::ClockSyncResponse response;
            {
                std::lock_guard guard(state->mutex);
                response.sequence = state->probe.sequence;
                response.client_send_us = state->probe.client_send_us;
            }
            if (response.sequence != tag || response.client_send_us != request.client_send_us)
                throw std::runtime_error("unexpected CCLK payload");
            link.clock_request(response.sequence, response.client_send_us, start + (tag == Link::hello ? 1s : 2s));
            if (!host.send_binary({reinterpret_cast<const std::uint8_t*>(&response), sizeof(response)}))
                throw std::runtime_error("v12 CCLK response rejected");
            pump([&] { return state->got_echo; }, "v12 CCLK response not delivered");
        }
        if (link.expired(start + 8s) || !link.expired(start + 8500ms))
            throw std::runtime_error("paired probes did not arm session expiry");
    }
    host.close();
    peer.close();
    std::cout << "Wire v" << wire << " files=" << files << " OK\n";
}
} // namespace

int main() {
    try {
        run(11, false); run(12, false); run(12, true); run(12, true, true);
        run(12, false, false, true); run(12, false, false, true, true);
    }
    catch (const std::exception& e) { std::cerr << e.what() << "\n"; return 1; }
    return 0;
}
