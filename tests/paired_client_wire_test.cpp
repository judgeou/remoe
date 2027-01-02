#include "paired_client_wire.h"

#include <array>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <vector>

namespace {
namespace client = remoe::paired_client_wire;
namespace host = remoe::paired_wire;
namespace proto = remoe::protocol;
using client::Result;
using Bytes = std::vector<std::uint8_t>;

constexpr std::string_view kMedia = "m=application 9 UDP/DTLS/SCTP webrtc-datachannel\n";
constexpr std::string_view kComplete = "v=0\r\na=x-remoe-paired:12\r\n"
    "a=x-remoe-file:FCLP\r\na=x-remoe-adaptation:1\r\nm=application 9 UDP/DTLS/SCTP webrtc-datachannel\r\n";
constexpr auto kOriginalFlags = proto::kClientClipboardText | proto::kClientLowLatencyVideo |
                                proto::kClientCodecSelection | proto::kClientDisplayModes;

void expect(bool pass, const char* message) {
    if (pass) return;
    std::cerr << message << '\n';
    std::exit(1);
}

Bytes frame(std::uint32_t magic, std::uint16_t version, std::size_t size = 16) {
    Bytes bytes(size, 0xa5);
    for (unsigned i = 0; i != 4; ++i) bytes[i] = static_cast<std::uint8_t>(magic >> (i * 8));
    host::write_version(bytes, version);
    if (magic == host::kFileMagic && size >= host::kFileHeaderSize) {
        bytes[6] = host::kFileHeaderSize; bytes[7] = 0;
        for (unsigned i = 0; i < 4; ++i) bytes[32 + i] = 0;
    }
    return bytes;
}

Bytes config_bytes(const proto::ClientConfig& config) {
    Bytes bytes(sizeof(config));
    std::memcpy(bytes.data(), &config, bytes.size());
    return bytes;
}

void check_selection(std::string_view sdp, bool files, bool weak, proto::VideoRateControl rate,
                     std::uint32_t extensions) {
    client::ClientControl session;
    expect(session.lock_answer("answer", sdp, files, weak), "initial remote answer locks");
    proto::ClientConfig config;
    config.flags = kOriginalFlags;
    config.rate_control = rate;
    auto expected = config;
    expected.version = extensions ? host::kPairedVersion : host::kLegacyVersion;
    expected.flags |= extensions;
    if (sdp == kMedia) expected.flags = proto::kClientClipboardText | proto::kClientLowLatencyVideo;
    if (extensions & host::kClientWeakNetwork) expected.flags &= ~proto::kClientLowLatencyVideo;
    expect(session.send_config(config) && config_bytes(config) == config_bytes(expected),
           "only negotiated weak mode replaces low latency with paced RTP");
    expect(session.negotiated().version == expected.version &&
           session.negotiated().client_flags == expected.flags, "publish exact first Config");
    host::HostControl real_host(true, true);
    expect(real_host.receive(config_bytes(config)) == (extensions ? Result::Rewrite : Result::Pass) &&
           real_host.negotiated().version == expected.version &&
           real_host.negotiated().client_flags == expected.flags, "real host accepts constructed Config");
}

void test_answer() {
    const auto both = client::answer_capabilities("answer", kComplete);
    expect(both.paired && both.files && both.adaptation, "one exact session attribute of each kind");
    const auto only_file = client::answer_capabilities("answer",
        "a=x-remoe-paired:12\na=x-remoe-file:FCLP\nm=video 9 RTP/AVP 96");
    expect(only_file.paired && only_file.files && !only_file.adaptation, "LF and absent optional marker");
    expect(!client::answer_capabilities("offer", kComplete).paired &&
           !client::answer_capabilities("Answer", kComplete).paired &&
           !client::answer_capabilities("answer", "a=x-remoe-paired:12\n").paired,
           "only an answer with a media section can enable extensions");

    for (const std::string bad : {
             std::string(kMedia) + "a=x-remoe-paired:12\n",
             std::string(kComplete) + "a=x-remoe-paired:12\n",
             std::string(" A \t= X-REMOE-PAIRED :12\n") + std::string(kComplete),
             std::string("a=x-remoe-paired:12 \na=x-remoe-file:FCLP\n") + std::string(kMedia),
             std::string("a=x-remoe-paired:11\n") + std::string(kMedia),
             std::string("a=x-remoe-capability:12\na=x-remoe-file:FCLP\n") + std::string(kMedia)}) {
        const auto result = client::answer_capabilities("answer", bad);
        expect(!result.paired && !result.files && !result.adaptation, "ambiguous or foreign answer is v11");
    }
    expect(!client::answer_capabilities("answer", "a=x-remoe-paired:12\na=x-remoe-file:1\nm=x").files,
           "former approval-only answer cannot enable automatic file sharing");
    auto bad_file = client::answer_capabilities("answer", std::string(kComplete) + "a=x-remoe-file:2\n");
    expect(bad_file.paired && !bad_file.files && bad_file.adaptation, "duplicate file only disables file");
    auto bad_adapt = client::answer_capabilities("answer",
        "a=x-remoe-paired:12\na=x-remoe-file:FCLP\nm=x\na=x-remoe-adaptation:1");
    expect(bad_adapt.paired && bad_adapt.files && !bad_adapt.adaptation, "media-only adaptation ignored");
}

void test_selection() {
    using Rate = proto::VideoRateControl;
    check_selection(kMedia, true, true, Rate::Cbr, 0);
    check_selection(kComplete, false, false, Rate::Cbr, 0);
    std::string hdr_host(kComplete);
    hdr_host.insert(hdr_host.find("m="), "a=x-remoe-hdr10:1\r\n");
    check_selection(hdr_host, false, false, Rate::Cbr, 0);
    check_selection(hdr_host, true, true, Rate::Cbr, host::kClientFile | host::kClientWeakNetwork);
    check_selection(kComplete, true, false, Rate::Cbr, host::kClientFile);
    check_selection(kComplete, false, true, Rate::Cbr, host::kClientWeakNetwork);
    check_selection(kComplete, true, true, Rate::Cbr, host::kClientFile | host::kClientWeakNetwork);
    check_selection(kComplete, false, true, Rate::FixedQuality, 0);
    check_selection(kComplete, true, true, Rate::FixedQuality, host::kClientFile);
    check_selection("a=x-remoe-paired:12\na=x-remoe-adaptation:1\nm=x\n", true, false, Rate::Cbr, 0);
    check_selection("a=x-remoe-paired:12\na=x-remoe-adaptation:1\nm=x\n", true, true, Rate::Cbr,
                    host::kClientWeakNetwork);
    check_selection("a=x-remoe-paired:12\na=x-remoe-file:FCLP\nm=x\n", true, true, Rate::Cbr,
                    host::kClientFile);

    client::ClientControl session;
    proto::ClientConfig cfg;
    auto before = config_bytes(cfg);
    expect(!session.lock_answer("offer", kComplete, true, true) && !session.send_config(cfg) &&
           config_bytes(cfg) == before && session.negotiated().version == 0, "no Config before answer");
    expect(session.lock_answer("answer", kMedia, true, true) &&
           !session.lock_answer("answer", kComplete, true, true), "late answer cannot change fallback");
    auto bad = cfg;
    bad.flags = host::kClientFile;
    auto wrong_header = cfg;
    wrong_header.header_size = 0;
    expect(!session.send_config(bad) && !session.send_config(wrong_header) &&
           session.negotiated().version == 0, "caller cannot insert bits or bad header before lock");
    expect(session.send_config(cfg) && !session.send_config(cfg) && config_bytes(cfg) == before,
           "first valid fallback Config stays byte-identical; duplicates rejected");
    auto v11 = frame(proto::kInputMagic, 11);
    auto v12 = frame(proto::kInputMagic, 12);
    auto file = frame(host::kFileMagic, 1, host::kFileHeaderSize);
    expect(session.send(v11) == Result::Pass && session.receive(v11) == Result::Pass &&
           session.send(v12) == Result::Reject && session.receive(v12) == Result::Reject &&
           session.send(file) == Result::Reject && session.receive(file) == Result::Reject,
           "legacy lock never crosses control versions or uses FCLP");
}

void test_control() {
    client::ClientControl session;
    auto input = frame(proto::kInputMagic, 11);
    auto stream = frame(proto::kStreamMagic, 12);
    expect(session.send(input) == Result::Reject && session.receive(stream) == Result::Reject,
           "known control needs a Config lock");
    expect(session.lock_answer("answer", kComplete, true, false), "paired answer");
    proto::ClientConfig cfg;
    expect(session.send_config(cfg), "send paired Config");
    constexpr std::array magics{proto::kStreamMagic, proto::kInputMagic, proto::kClipboardMagic,
        proto::kStreamReadyMagic, proto::kStreamStatusMagic, proto::kClockSyncMagic,
        proto::kCursorStateMagic, proto::kTextInputMagic, proto::kDisplayModesMagic,
        proto::kSelectDisplayMagic, proto::kDisplayTargetsMagic, proto::kCodecSupportMagic,
        proto::kClipboardHistoryMagic, proto::kUnlockCredentialMagic, proto::kRemoteUnlockStateMagic};
    for (auto magic : magics) {
        const auto v11 = frame(magic, 11);
        const auto v12 = frame(magic, 12);
        auto bytes = v11;
        expect(session.send(bytes) == Result::Rewrite && bytes == v12, "only output version changes");
        expect(session.send(bytes) == Result::Reject && bytes == v12, "do not widen already widened bytes");
        expect(session.receive(bytes) == Result::Rewrite && bytes == v11, "only input version changes");
        expect(session.receive(bytes) == Result::Reject && bytes == v11, "no mixed wire versions");
    }
    auto truncated = frame(proto::kInputMagic, 11);
    truncated.resize(5);
    auto rmc = config_bytes(cfg);
    auto text = frame(host::kTextMagic, 12);
    expect(session.send(truncated) == Result::Reject && session.receive(truncated) == Result::Reject &&
           session.send(rmc) == Result::RejectConfig && session.receive(rmc) == Result::RejectConfig &&
           session.send(text) == Result::Reject && session.receive(text) == Result::Reject,
           "reject short controls, bypassed Config, and unsupported author TEXT");
    auto file = frame(host::kFileMagic, 1, host::kFileHeaderSize);
    const auto pristine = file;
    expect(session.send(file) == Result::Pass && session.receive(file) == Result::Pass && file == pristine,
           "negotiated FCLP stays byte-identical v1 both ways");
    auto wrong_file_ver = frame(host::kFileMagic, 11);
    file.resize(35);
    expect(session.send(wrong_file_ver) == Result::Reject && session.receive(file) == Result::Reject,
           "FCLP must have its independent v1 base header");
    for (const auto& opaque : {frame(proto::kWebRtcSignalMagic, 11), frame(proto::kVideoChunkMagic, 11),
                               frame(0x04030201, 42), Bytes{1, 2, 3}}) {
        auto bytes = opaque;
        expect(session.send(bytes) == Result::Pass && session.receive(bytes) == Result::Pass && bytes == opaque,
               "signaling, video and independent opaque traffic are not rewritten");
    }
    client::ClientControl no_file;
    proto::ClientConfig weak;
    expect(no_file.lock_answer("answer", kComplete, false, true) && no_file.send_config(weak) &&
           weak.flags == host::kClientWeakNetwork, "weak-only v12 session");
    auto fclp = pristine;
    expect(no_file.send(fclp) == Result::Reject && no_file.receive(fclp) == Result::Reject,
           "v12 alone does not permit FCLP");
}

} // namespace

int main() {
    test_answer();
    test_selection();
    test_control();
    std::cout << "paired_client_wire: all cases passed\n";
}
