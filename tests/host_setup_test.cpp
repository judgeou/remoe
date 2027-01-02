#include "host_setup_model.h"
#include <iostream>
#include <stdexcept>

using namespace remoe::host_setup;
static void check(bool ok, const char* message) { if (!ok) throw std::runtime_error(message); }

int main() {
    Preferences initial{};
    check(initial.signal.empty() && !initial.service && initial.manage, "no public server or automatic service");
    check(initial.audio && service_arguments(initial).back() == L"--enable-system-audio", "allow requested playback by default");
    auto server = signal_url(L" https://My-Server.example:8443/ ");
    check(server == L"wss://my-server.example:8443/signal", "site to WSS");
    check(website(*server) == L"https://my-server.example:8443/", "same-origin pairing page");
    check(signal_url(L"my-server.example:8443") == server && signal_url(*server) == server, "canonical address");
    check(signal_url(L"wss://[::1]:443/signal") == L"wss://[::1]/signal", "IPv6");
    for (auto bad : {L"", L"   ", L"example:0", L"localhost:65536", L"foo..bar", L"wss://",
                     L"ws://example", L"http://example", L"host?key=1", L"host/path", L"user@host",
                     L"wss://example/signal#invite", L"example --repair", L"example\\path", L"x\"example"})
        check(!signal_url(bad), "unsafe signal");
    for (bool service : {false,true}) for (bool manage : {false,true}) for (bool audio : {false,true}) {
        const Preferences original{*server, service, manage, audio};
        const auto saved = decode(encode(original));
        check(saved && saved->signal == *server && saved->service == service && saved->manage == manage && saved->audio == audio, "settings round trip");
        const auto args = service_arguments(*saved);
        check(args.size() == (audio ? 4u : 3u) && (args.back() == L"--enable-system-audio") == audio, "audio service argument");
        check(compatible(*saved, {*server, !service, !manage}, true), "mode change retains site");
        check(!compatible(*saved, {L"wss://other.example/signal"}, true), "no credential transfer");
    }
    check(std::wstring_view(primary_action(true, false, true)) == L"保存并启动", "stopped service editable");
    check(std::wstring_view(primary_action(true, true, true)) == L"保存并重启服务", "active service restart");
    check(std::wstring_view(primary_action(true, false, false)) == L"切换为手动启动", "manual switch");
    const auto updated = updated_arguments({*server, true, false, true},
        {L"--manage-vdd", L"--signal-url", *server, L"--max-fps", L"60", L"--enable-file-clipboard"});
    check(updated && *updated == std::vector<std::wstring>{L"--signal-url", *server, L"--no-manage-vdd",
        L"--enable-system-audio", L"--max-fps", L"60", L"--enable-file-clipboard"}, "only change exposed settings");
    check(updated_arguments({*server, true, true, false}, *updated) == std::vector<std::wstring>{
        L"--signal-url", *server, L"--manage-vdd", L"--max-fps", L"60", L"--enable-file-clipboard"}, "disable audio");
    check(!updated_arguments(initial, {L"--direct"}) && !updated_arguments(initial, {L"--signal-url"}), "reject other modes");
    check(decode(L"M1:wss://example.test/signal")->audio && !decode(L"M1A!x"), "previous settings use new default");
    check(!decode(L"M9:https://x") && !decode(L"M1:broken") && !decode(L"S0:"), "invalid saved data");
    std::cout << "Host setup settings OK\n";
}
