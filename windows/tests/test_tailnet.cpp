#include "Tailnet.h"
#include <cstdio>
#include <string>

using namespace tv;

#define CHECK(cond)                                                          \
    do {                                                                     \
        if (!(cond)) {                                                       \
            std::fprintf(stderr, "FAIL: %s (%s:%d)\n", #cond, __FILE__, __LINE__); \
            return 1;                                                        \
        }                                                                    \
    } while (0)

// tailmuxCliArgs for settings.json text, the way tailscale() reads it.
static bool cliArgs(const std::string& settingsJson, std::wstring& args) {
    auto doc = JsonDoc::parse(settingsJson);
    return tailmuxCliArgs(doc["tailmuxTailnet"], args);
}

int main() {
    std::wstring args = L"previous value";

    // No tailnet set: tailmux picks its only one.
    CHECK(cliArgs("{}", args));
    CHECK(args == L"cli ");
    CHECK(cliArgs(R"({"tailmuxTailnet":""})", args));
    CHECK(args == L"cli ");
    CHECK(cliArgs(R"({"tailmuxTailnet":null})", args));
    CHECK(args == L"cli ");

    // A tailnet name goes to -profile, in lower case like tailmux's own names.
    CHECK(cliArgs(R"({"tailmuxTailnet":"home"})", args));
    CHECK(args == L"cli -profile home ");
    CHECK(cliArgs(R"({"tailmuxTailnet":"Work_2-a"})", args));
    CHECK(args == L"cli -profile work_2-a ");
    CHECK(cliArgs(R"({"tailmuxTailnet":"Home"})", args));
    CHECK(args == L"cli -profile home ");
    CHECK(cliArgs(R"({"tailmuxTailnet":"7"})", args));
    CHECK(args == L"cli -profile 7 ");
    CHECK(cliArgs("{\"tailmuxTailnet\":\"" + std::string(63, 'a') + "\"}", args));
    CHECK(args == L"cli -profile " + std::wstring(63, L'a') + L" ");

    // Anything that is not one DNS label never reaches the command line.
    CHECK(!cliArgs("{\"tailmuxTailnet\":\"" + std::string(64, 'a') + "\"}", args));
    CHECK(!cliArgs(R"({"tailmuxTailnet":"home ns"})", args));
    CHECK(!cliArgs(R"({"tailmuxTailnet":"home\tns"})", args));
    CHECK(!cliArgs(R"({"tailmuxTailnet":"home\" serve reset"})", args));
    CHECK(!cliArgs(R"({"tailmuxTailnet":"home.ts.net"})", args));
    CHECK(!cliArgs(R"({"tailmuxTailnet":"a/b"})", args));
    CHECK(!cliArgs("{\"tailmuxTailnet\":\"\xE5\xAE\xB6\"}", args));

    // A value that is not a string is a mistake, not "unset".
    CHECK(!cliArgs(R"({"tailmuxTailnet":123})", args));
    CHECK(!cliArgs(R"({"tailmuxTailnet":false})", args));
    CHECK(!cliArgs(R"({"tailmuxTailnet":["home"]})", args));
    CHECK(!cliArgs(R"({"tailmuxTailnet":{}})", args));
    CHECK(!cliArgs(R"({"tailmuxTailnet":"home\u0000work"})", args));
    CHECK(!cliArgs(R"({"tailmuxTailnet":" home"})", args));
    CHECK(!cliArgs(R"({"tailmuxTailnet":"home "})", args));
    CHECK(!cliArgs(R"({"tailmuxTailnet":"home:work"})", args));

    // mDNS UDP candidates get the viewer's tailnet address; nothing else moves.
    const std::string offer =
        "v=0\r\n"
        "a=candidate:1163151997 1 udp 2113937151 764e3861-2398-403e-88ef-dd2231a06290.local 59894 typ host generation 0\r\n"
        "a=candidate:2 1 UDP 2113937150 ABC.LOCAL 59895 typ host\r\n"
        "a=candidate:3 1 tcp 1518280447 b0c1.local 9 typ host tcptype active\r\n"
        "a=candidate:4 1 udp 2113937149 192.168.1.20 59896 typ host\r\n"
        "a=candidate:5 1 udp 2113937148 x.local\r\n"
        "a=ice-ufrag:local\r\n";
    const std::string rewritten = tailmuxViewerCandidates(offer, "100.71.176.114");
    CHECK(rewritten ==
          "v=0\r\n"
          "a=candidate:1163151997 1 udp 2113937151 100.71.176.114 59894 typ host generation 0\r\n"
          "a=candidate:2 1 UDP 2113937150 100.71.176.114 59895 typ host\r\n"
          "a=candidate:3 1 tcp 1518280447 b0c1.local 9 typ host tcptype active\r\n"
          "a=candidate:4 1 udp 2113937149 192.168.1.20 59896 typ host\r\n"
          "a=candidate:5 1 udp 2113937148 x.local\r\n"
          "a=ice-ufrag:local\r\n");
    CHECK(tailmuxViewerCandidates("a=candidate:1 1 udp 1 a.local 5 typ host\n", "fd7a:115c:a1e0::b62c:4343") ==
          "a=candidate:1 1 udp 1 fd7a:115c:a1e0::b62c:4343 5 typ host\n");
    CHECK(tailmuxViewerCandidates("a=candidate:1 1 udp 1 a.local 5 typ host", "100.64.0.1") ==
          "a=candidate:1 1 udp 1 100.64.0.1 5 typ host");
    CHECK(tailmuxViewerCandidates("a=candidate:1 1 udp 1 .local 5 typ host\r\n", "100.64.0.1") ==
          "a=candidate:1 1 udp 1 .local 5 typ host\r\n");
    CHECK(tailmuxViewerCandidates("", "100.64.0.1").empty());
    // Runs of blanks separate fields, as tailrtc parses them, and stay as they are.
    CHECK(tailmuxViewerCandidates("a=candidate:1  1 udp 1\tabc.local  59894 typ host\r\n", "100.64.0.1") ==
          "a=candidate:1  1 udp 1\t100.64.0.1  59894 typ host\r\n");
    const std::string unrelated =
        "a=candidate:1 1 udp 1 abc.local.test 59894 typ host\r\n"
        "a=candidate:2 1 tcp4 1 abc.local 59895 typ host\r\n"
        "a=candidate:3 1 udp 1 100.64.0.2 59896 typ host\r\n"
        "a=candidate:4 1 udp 1 abc.example 59897 typ host\r\n"
        "a=candidate:5 1 udp 1 abc.local\r\n"
        "a=candidate:6 1 udp 1 abc.local \r\n";
    CHECK(tailmuxViewerCandidates(unrelated, "100.64.0.1") == unrelated);
    CHECK(tailmuxViewerCandidates(unrelated + "a=candidate:7 1 uDp 1 abc.LoCaL 59898 typ host\r\n", "100.64.0.1") ==
          unrelated + "a=candidate:7 1 uDp 1 100.64.0.1 59898 typ host\r\n");
    // A rewritten offer is left as it is.
    CHECK(tailmuxViewerCandidates(rewritten, "100.64.0.2") == rewritten);
    // Only a whole IPv4 or IPv6 address ever reaches the sdp.
    CHECK(tailmuxViewerCandidates(offer, "") == offer);
    CHECK(tailmuxViewerCandidates(offer, "unknown") == offer);
    CHECK(tailmuxViewerCandidates(offer, "100.64.0.1 9 typ host\r\na=x") == offer);
    CHECK(tailmuxViewerCandidates(offer, std::string(46, '1')) == offer);
    CHECK(tailmuxViewerCandidates(offer, "deadbeef") == offer);
    CHECK(tailmuxViewerCandidates(offer, "999.1.2.3") == offer);
    CHECK(tailmuxViewerCandidates(offer, "100.64.0") == offer);
    CHECK(tailmuxViewerCandidates(offer, ":::") == offer);
    CHECK(tailmuxViewerCandidates(offer, "fe80::1%12") == offer);
    CHECK(tailmuxViewerCandidates(offer, std::string("100.64.0.1\0\r\na=x", 16)) == offer);

    // tailmux stands in only while Tailscale is known to be stopped (or not
    // installed) and tailmux runs; a Tailscale service that is starting,
    // stopping or cannot be read keeps Tailscale.
    CHECK(!preferTailmux(101, true, 202));
    CHECK(preferTailmux(0, true, 202));
    CHECK(!preferTailmux(0, false, 202));
    CHECK(!preferTailmux(0, true, 0));
    CHECK(!preferTailmux(0, false, 0));

    // Only the tailnet server of a tailmux host rewrites offers and says so.
    Tailnet net;
    CHECK(!rewritesViewerCandidates(false, net));
    CHECK(!rewritesViewerCandidates(true, net));
    net.cli.tailmux = true;
    CHECK(rewritesViewerCandidates(false, net));
    CHECK(!rewritesViewerCandidates(true, net));

    // A viewer that reached the host over IPv6 is contacted on its IPv4
    // tailnet address, the one tailmux routes.
    net.ip = "100.100.1.11";
    net.selfIps = {"100.100.1.11", "fd7a:115c:a1e0::b62c:4343"};
    // The host answers with that IPv4 address only: no check to its IPv6
    // address gets through tailmux. A Tailscale host offers both.
    CHECK(net.candidateIps() == std::vector<std::string>{"100.100.1.11"});
    net.cli.tailmux = false;
    CHECK(net.candidateIps() == net.selfIps);
    net.cli.tailmux = true;
    {
        // Without an IPv4 address there is nothing a tailmux viewer can reach.
        Tailnet v6Only;
        v6Only.selfIps = {"fd7a:115c:a1e0::10"};
        CHECK(v6Only.candidateIps() == v6Only.selfIps);
        v6Only.cli.tailmux = true;
        CHECK(v6Only.candidateIps().empty());
    }
    TailnetPeer viewer;
    viewer.ips = {"fd7a:115c:a1e0::532c:b073", "100.71.176.114"};
    net.peers.push_back(viewer);
    TailnetPeer ipv6Only;
    ipv6Only.ips = {"fd7a:115c:a1e0::2"};
    net.peers.push_back(ipv6Only);
    CHECK(tailnetIPv4Of(net, "fd7a:115c:a1e0::532c:b073") == "100.71.176.114");
    CHECK(tailnetIPv4Of(net, "100.71.176.114") == "100.71.176.114");
    CHECK(tailnetIPv4Of(net, "fd7a:115c:a1e0::b62c:4343") == "100.100.1.11");
    CHECK(tailnetIPv4Of(net, "fd7a:115c:a1e0::2") == "fd7a:115c:a1e0::2");
    CHECK(tailnetIPv4Of(net, "fd7a:115c:a1e0::1") == "fd7a:115c:a1e0::1");

    // Blanks after the attribute name, as tailrtc accepts them.
    CHECK(tailmuxViewerCandidates("a=candidate: 1 1 udp 1 abc.local 59894 typ host\r\n", "100.64.0.11") ==
          "a=candidate: 1 1 udp 1 100.64.0.11 59894 typ host\r\n");
    // One candidate per media section, mixed line ends, extensions kept.
    CHECK(tailmuxViewerCandidates("m=video 9 UDP/TLS/RTP/SAVPF 96\r\n"
                                  "a=candidate:1 1 udp 1 a.local 1 typ host generation 0\r\n"
                                  "m=audio 9 UDP/TLS/RTP/SAVPF 111\n"
                                  "a=candidate:2 1 UDP 2 b.local 65535 typ host network-id 7",
                                  "100.64.0.11") ==
          "m=video 9 UDP/TLS/RTP/SAVPF 96\r\n"
          "a=candidate:1 1 udp 1 100.64.0.11 1 typ host generation 0\r\n"
          "m=audio 9 UDP/TLS/RTP/SAVPF 111\n"
          "a=candidate:2 1 UDP 2 100.64.0.11 65535 typ host network-id 7");

    // selectTailnetCli follows the live services.
    {
        bool tailscaleKnown = false;
        const unsigned long tailscalePid = runningServicePid(L"Tailscale", &tailscaleKnown);
        const bool expectTailmux = preferTailmux(tailscalePid, tailscaleKnown, runningServicePid(L"tailmux"));
        TailnetCli cli;
        std::string err;
        const bool selected = selectTailnetCli(cli, err);
        CHECK(cli.tailmux == expectTailmux);
        if (!expectTailmux) CHECK(selected && err.empty() && cli.args.empty());
        else CHECK(selected ? cli.args.rfind(L"cli ", 0) == 0 : !err.empty());
    }

    // A service that is not installed is known to be not running; RPCSS
    // always runs.
    bool known = false;
    CHECK(runningServicePid(L"TailRemoteNoSuchService", &known) == 0);
    CHECK(known);
    known = false;
    CHECK(runningServicePid(L"RpcSs", &known) != 0);
    CHECK(known);
    CHECK(runningServicePid(L"RpcSs") != 0);

    std::puts("test_tailnet: PASS");
    return 0;
}
