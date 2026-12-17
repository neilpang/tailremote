#pragma once
#include "Json.h"
#include "WakeOnLAN.h"
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>
namespace tv {
enum class TailnetErrKind { None, Transient, Fatal };
enum class ServeRouteState {
    AlreadyConfigured,
    NeedsConfigure,
    PublicFunnel,
    Conflict,
};

inline bool isOwnServeWebEntry(JsonVal webEntry, uint16_t localPort = 17581) {
    if (!webEntry.isObject()) return false;
    auto handlers = webEntry["Handlers"];
    if (!handlers.isObject() || handlers.size() != 1) return false;
    auto rootHandler = handlers["/"];
    if (!rootHandler.isObject()) return false;
    if (rootHandler.contains("Path") || rootHandler.contains("Text")) return false;
    const std::string proxy = rootHandler.str("Proxy");
    const std::string portStr = std::to_string(localPort);
    return proxy == ("http://127.0.0.1:" + portStr) || proxy == ("http://localhost:" + portStr);
}

inline ServeRouteState evaluateServeConfig(
    JsonVal config,
    std::string_view authority,
    uint16_t remotePort = 7443,
    uint16_t localPort = 17581) {
    const std::string portKey = std::to_string(remotePort);
    const std::string portSuffix = ":" + portKey;
    bool publicFunnel = false;
    config["AllowFunnel"].forEachObject([&](std::string_view key, JsonVal val) {
        if (key.ends_with(portSuffix) && val.boolean(false)) publicFunnel = true;
    });
    if (publicFunnel) {
        return ServeRouteState::PublicFunnel;
    }

    auto tcpMap = config["TCP"];
    const bool tcpExists = tcpMap.isObject() && tcpMap.contains(portKey);
    const bool tcpIsHttps = tcpExists && tcpMap[portKey].isObject() && tcpMap[portKey].boolean("HTTPS", false);

    if (tcpExists && !tcpIsHttps) {
        return ServeRouteState::Conflict;
    }

    size_t portWebCount = 0;
    bool hasCurrentAuthority = false;
    bool allPortWebEntriesAreOurs = true;

    config["Web"].forEachObject([&](std::string_view key, JsonVal val) {
        if (!key.ends_with(portSuffix)) return;
        ++portWebCount;
        if (key == authority) hasCurrentAuthority = true;
        if (!isOwnServeWebEntry(val, localPort)) allPortWebEntriesAreOurs = false;
    });

    if (portWebCount == 0) {
        return tcpExists ? ServeRouteState::Conflict : ServeRouteState::NeedsConfigure;
    }
    if (!allPortWebEntriesAreOurs) {
        return ServeRouteState::Conflict;
    }
    if (tcpIsHttps && hasCurrentAuthority) {
        return ServeRouteState::AlreadyConfigured;
    }
    return ServeRouteState::NeedsConfigure;
}
// Process ID of the named Windows service while it is running, else 0.
// *known is true when the service is running, stopped or not installed, and
// false while it is starting or stopping or when the service manager cannot tell.
unsigned long runningServicePid(const wchar_t* serviceName, bool* known = nullptr);
// tailmux (https://github.com/GrowlyX/tailmux) runs one Tailscale node per
// tailnet inside its own service. It stands in for Tailscale only while the
// Tailscale service is known not to be running and the tailmux service runs.
bool preferTailmux(unsigned long tailscalePid, bool tailscaleKnown, unsigned long tailmuxPid);
// The CLI that runs the tailscale commands of one refresh, chosen once so that
// the status it reads and the serve it writes go to the same node.
struct TailnetCli {
    bool tailmux = false;
    std::wstring args; // in front of every command: "cli [-profile <tailnet>] " for tailmux
};
// Chooses the CLI from the running services and settings.json. False, with
// err set, when tailmux is chosen and "tailmuxTailnet" is not a tailnet name.
bool selectTailnetCli(TailnetCli& cli, std::string& err);
// The `tailmux cli` arguments that run a tailscale command against the
// tailnet named by settings.json "tailmuxTailnet" (absent, null or empty:
// tailmux's only tailnet). False when the value is not a tailnet name.
bool tailmuxCliArgs(JsonVal tailnet, std::wstring& out);
// tailmux keeps the host's tailnet address inside its own process and hands
// no unsolicited UDP from the tailnet to this machine, so the host has to send
// the first ICE check. Browsers name their own candidates with mDNS (.local)
// host names; this gives each such UDP candidate in an offer the viewer's
// tailnet address (see tailnetIPv4Of) and keeps its port. Other lines are
// unchanged, and so is the whole sdp when viewerIp is not an IPv4 or IPv6
// address.
std::string tailmuxViewerCandidates(const std::string& sdp, const std::string& viewerIp);
bool tailscale(const TailnetCli& cli, std::wstring args, std::string& out, std::string& err,
               TailnetErrKind* kindOut = nullptr);
struct TailnetPeer {
    std::string id, name, dns, os, curAddr, relay, url, deviceType, lastSeen;
    bool online = true;
    bool active = false;
    bool available = true;
    bool viewing = false;
    std::optional<int> latencyMs;
    std::string networkPath;
    std::vector<std::string> ips;
    std::vector<LanInterface> lan;
    std::string activeNetworkPath() const;
};
struct Tailnet {
    std::string authority, ip, error;
    TailnetCli cli;
    std::vector<std::string> selfIps;
    std::vector<std::string> certDomains;
    std::vector<TailnetPeer> peers;
};
// Whether a server handles viewers as tailmuxViewerCandidates describes: only
// the tailnet server (not Direct Network) of a host that runs on tailmux.
bool rewritesViewerCandidates(bool isDirect, const Tailnet& net);
// The IPv4 tailnet address of the device (a peer or this host) that has the
// tailnet address ip, or ip itself when it is IPv4 or belongs to no known
// device. tailmux routes only the IPv4 tailnet addresses of peers, while a
// viewer may reach the host over IPv6.
std::string tailnetIPv4Of(const Tailnet& net, const std::string& ip);
struct TailnetResult {
    Tailnet net;
    TailnetErrKind errKind = TailnetErrKind::None;
    std::string error;
    bool ok() const { return errKind == TailnetErrKind::None; }
};
TailnetResult readTailnet();
std::vector<TailnetPeer> availableDesktops(
    const std::vector<TailnetPeer>& peers,
    std::function<void(const std::vector<TailnetPeer>&)> onPartial = nullptr);
bool reverseActive(const std::string& dns, bool switchDirection);
std::string deviceName();
std::string deviceType();
bool launchAtLogin();
void ensureDefaultLaunchAtLogin();
std::string resolvedLanguage();
std::string skippedUpdateVersion();
bool saveSettings(JsonVal, std::string* err = nullptr);
bool configureServe(const Tailnet&, std::string& err, TailnetErrKind* kindOut = nullptr);
std::wstring executableDirectory();
} // namespace tv
