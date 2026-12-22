#include "Tailnet.h"
#include <winsock2.h>
#include <ws2tcpip.h>
#include "SettingsStore.h"
#include "WinFs.h"
#include <windows.h>
#include <shlobj.h>
#include <winsvc.h>
#include <algorithm>
#include <cctype>
#include <thread>

namespace tv {
namespace {
struct Handle {
    HANDLE h = nullptr;
    ~Handle() { if (h && h != INVALID_HANDLE_VALUE) CloseHandle(h); }
};

struct ScHandle {
    SC_HANDLE h = nullptr;
    ~ScHandle() { if (h) CloseServiceHandle(h); }
};

std::wstring queryTailscaleServiceBinaryPath() {
    ScHandle scm{OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT)};
    if (!scm.h) return {};
    ScHandle svc{OpenServiceW(scm.h, L"Tailscale", SERVICE_QUERY_CONFIG)};
    if (!svc.h) return {};
    DWORD needed = 0;
    if (QueryServiceConfigW(svc.h, nullptr, 0, &needed) ||
        GetLastError() != ERROR_INSUFFICIENT_BUFFER || needed == 0) {
        return {};
    }
    std::vector<BYTE> buf(needed);
    auto* cfg = reinterpret_cast<QUERY_SERVICE_CONFIGW*>(buf.data());
    if (!QueryServiceConfigW(svc.h, cfg, needed, &needed) || !cfg->lpBinaryPathName) {
        return {};
    }
    return cfg->lpBinaryPathName;
}

std::wstring resolveTailscaleExe() {
    PWSTR programFiles = nullptr;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_ProgramFiles, 0, nullptr, &programFiles)) && programFiles) {
        auto exe = fs::join(fs::join(programFiles, L"Tailscale"), L"tailscale.exe");
        CoTaskMemFree(programFiles);
        if (fs::isRegularFile(exe)) return exe;
    } else if (programFiles) {
        CoTaskMemFree(programFiles);
    }
    auto exe = tailscaleCliFromServiceBinaryPath(queryTailscaleServiceBinaryPath());
    if (!exe.empty() && fs::isRegularFile(exe)) return exe;
    return {};
}

std::wstring resolveTailmuxExe() {
    PWSTR programFiles = nullptr;
    std::wstring exe;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_ProgramFiles, 0, nullptr, &programFiles)) && programFiles)
        exe = fs::join(fs::join(programFiles, L"tailmux"), L"tailmux.exe");
    CoTaskMemFree(programFiles);
    return !exe.empty() && fs::isRegularFile(exe) ? exe : std::wstring();
}
} // namespace

bool isTailscaleInstalled() {
    return !resolveTailscaleExe().empty() || !resolveTailmuxExe().empty();
}

std::wstring executableDirectory() {
    std::wstring path(32768, L'\0');
    auto n = GetModuleFileNameW(nullptr, path.data(), DWORD(path.size()));
    if (!n || n == path.size()) return {};
    path.resize(n);
    return fs::parentPath(path);
}

unsigned long runningServicePid(const wchar_t* serviceName, bool* known) {
    if (known) *known = false;
    DWORD pid = 0;
    if (SC_HANDLE scm = OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT)) {
        if (SC_HANDLE svc = OpenServiceW(scm, serviceName, SERVICE_QUERY_STATUS)) {
            SERVICE_STATUS_PROCESS ssp{};
            DWORD needed = 0;
            if (QueryServiceStatusEx(svc, SC_STATUS_PROCESS_INFO, reinterpret_cast<LPBYTE>(&ssp),
                                     sizeof(ssp), &needed)) {
                // A service that is starting or stopping is in neither state yet.
                if (known)
                    *known = ssp.dwCurrentState == SERVICE_RUNNING || ssp.dwCurrentState == SERVICE_STOPPED;
                if (ssp.dwCurrentState == SERVICE_RUNNING) pid = ssp.dwProcessId;
            }
            CloseServiceHandle(svc);
        } else if (known && GetLastError() == ERROR_SERVICE_DOES_NOT_EXIST) {
            *known = true;
        }
        CloseServiceHandle(scm);
    }
    return pid;
}

bool preferTailmux(unsigned long tailscalePid, bool tailscaleKnown, unsigned long tailmuxPid) {
    return tailscalePid == 0 && tailscaleKnown && tailmuxPid != 0;
}

bool selectTailnetCli(TailnetCli& cli, std::string& err) {
    cli = {};
    bool tailscaleKnown = false;
    const unsigned long tailscalePid = runningServicePid(L"Tailscale", &tailscaleKnown);
    if (!preferTailmux(tailscalePid, tailscaleKnown, runningServicePid(L"tailmux"))) return true;
    cli.tailmux = true;
    auto settingsDoc = settings::read();
    if (tailmuxCliArgs(settingsDoc["tailmuxTailnet"], cli.args)) return true;
    err = "Invalid tailmuxTailnet in TailRemote settings.json (one tailnet name: letters, digits, '-' or '_')";
    return false;
}

bool rewritesViewerCandidates(bool isDirect, const Tailnet& net) {
    return !isDirect && net.cli.tailmux;
}

std::string tailnetIPv4Of(const Tailnet& net, const std::string& ip) {
    if (ip.find(':') == std::string::npos) return ip;
    auto has = [&](const std::vector<std::string>& ips) { return std::find(ips.begin(), ips.end(), ip) != ips.end(); };
    auto firstIPv4 = [](const std::vector<std::string>& ips) {
        for (const auto& address : ips)
            if (!address.empty() && address.find(':') == std::string::npos) return address;
        return std::string();
    };
    std::string found;
    if (has(net.selfIps)) found = net.ip;
    for (const auto& peer : net.peers)
        if (found.empty() && has(peer.ips)) found = firstIPv4(peer.ips);
    return found.empty() ? ip : found;
}

bool tailmuxCliArgs(JsonVal tailnet, std::wstring& out) {
    out = L"cli ";
    if (tailnet.isNull()) return true;
    if (!tailnet.isString()) return false;
    const std::string name = tailnet.str();
    if (name.empty()) return true;
    // tailmux names a tailnet with one DNS label and matches it in lower case.
    if (name.size() > 63) return false;
    std::wstring profile;
    for (char c : name) {
        if (!std::isalnum(static_cast<unsigned char>(c)) && c != '-' && c != '_') return false;
        profile.push_back(static_cast<wchar_t>(std::tolower(static_cast<unsigned char>(c))));
    }
    out += L"-profile " + profile + L" ";
    return true;
}

std::string tailmuxViewerCandidates(const std::string& sdp, const std::string& viewerIp) {
    in6_addr parsed{};
    if (viewerIp.find('\0') != std::string::npos ||
        (InetPtonA(AF_INET, viewerIp.c_str(), &parsed) != 1 && InetPtonA(AF_INET6, viewerIp.c_str(), &parsed) != 1))
        return sdp;
    auto lowerEquals = [](std::string_view a, std::string_view b) {
        if (a.size() != b.size()) return false;
        for (size_t i = 0; i < a.size(); ++i)
            if (std::tolower(static_cast<unsigned char>(a[i])) != std::tolower(static_cast<unsigned char>(b[i])))
                return false;
        return true;
    };
    auto blank = [](char c) { return c == ' ' || c == '\t'; };
    const std::string_view all(sdp);
    std::string out;
    out.reserve(sdp.size() + 64);
    size_t pos = 0;
    while (pos < all.size()) {
        size_t next = all.find('\n', pos);
        next = next == std::string_view::npos ? all.size() : next + 1;
        const std::string_view line = all.substr(pos, next - pos);
        pos = next;
        // a=candidate:<foundation> <component> <transport> <priority> <address> <port> typ <type> ...
        if (line.starts_with("a=candidate:")) {
            const size_t end = line.find_last_not_of("\r\n") + 1;
            std::string_view field[6];
            size_t addressStart = 0;
            int fields = 0;
            for (size_t i = std::string_view("a=candidate:").size(); fields < 6;) {
                while (i < end && blank(line[i])) ++i;
                if (i == end) break;
                size_t j = i;
                while (j < end && !blank(line[j])) ++j;
                if (fields == 4) addressStart = i;
                field[fields++] = line.substr(i, j - i);
                i = j;
            }
            if (fields == 6 && lowerEquals(field[2], "udp") && field[4].size() > 6 &&
                lowerEquals(field[4].substr(field[4].size() - 6), ".local")) {
                out.append(line.substr(0, addressStart));
                out.append(viewerIp);
                out.append(line.substr(addressStart + field[4].size()));
                continue;
            }
        }
        out.append(line);
    }
    return out;
}

bool tailscale(const TailnetCli& cli, std::wstring args, std::string& output, std::string& err,
               TailnetErrKind* kindOut) {
    output.clear();
    if (kindOut) *kindOut = TailnetErrKind::None;
    auto fail = [&](TailnetErrKind kind, const char* msg) {
        if (kindOut) *kindOut = kind;
        err = msg;
        return false;
    };
    const bool tailmux = cli.tailmux;
    args = cli.args + args;
    auto exe = tailmux ? resolveTailmuxExe() : resolveTailscaleExe();
    if (exe.empty())
        return fail(TailnetErrKind::Fatal, tailmux ? "Cannot find tailmux.exe" : "Install Tailscale for Windows");
    SECURITY_ATTRIBUTES sa{sizeof(sa), nullptr, TRUE};
    Handle reader, writer;
    if (!CreatePipe(&reader.h, &writer.h, &sa, 0))
        return fail(TailnetErrKind::Fatal, "Cannot create Tailscale pipe");
    SetHandleInformation(reader.h, HANDLE_FLAG_INHERIT, 0);
    STARTUPINFOW si{sizeof(si)};
    si.dwFlags = STARTF_USESTDHANDLES;
    Handle discard{CreateFileW(L"NUL", GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
                               &sa, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr)};
    si.hStdError = discard.h;
    si.hStdOutput = writer.h;
    PROCESS_INFORMATION pi{};
    auto cmd = L"\"" + exe + L"\" " + args;
    if (!CreateProcessW(exe.c_str(), cmd.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi))
        return fail(TailnetErrKind::Fatal, tailmux ? "Cannot start tailmux.exe" : "Install Tailscale for Windows");
    Handle proc{pi.hProcess}, thread{pi.hThread};
    CloseHandle(writer.h); writer.h = nullptr;
    auto end = GetTickCount64() + 8000;
    for (;;) {
        DWORD available = 0, read = 0;
        if (!PeekNamedPipe(reader.h, nullptr, 0, nullptr, &available, nullptr)) break;
        if (available) {
            char buf[8192];
            if (!ReadFile(reader.h, buf, std::min<DWORD>(available, sizeof(buf)), &read, nullptr)) break;
            output.append(buf, read);
        } else if (WaitForSingleObject(proc.h, 20) == WAIT_OBJECT_0) {
            // Output can arrive between PeekNamedPipe and the process exiting.
            if (!PeekNamedPipe(reader.h, nullptr, 0, nullptr, &available, nullptr) || !available) break;
        }
        if (GetTickCount64() > end || output.size() > 4 * 1024 * 1024) {
            TerminateProcess(proc.h, 1);
            return fail(TailnetErrKind::Transient, tailmux ? "tailmux timed out" : "Tailscale timed out");
        }
    }
    WaitForSingleObject(proc.h, 1000);
    DWORD status = 1;
    GetExitCodeProcess(proc.h, &status);
    if (status && tailmux)
        return fail(TailnetErrKind::Transient,
                    "tailmux command failed (with several tailnets, set tailmuxTailnet in TailRemote settings.json)");
    if (status) return fail(TailnetErrKind::Transient, "Tailscale command failed");
    return true;
}

std::string TailnetPeer::activeNetworkPath() const {
    auto trim = [](const std::string& s) -> std::string {
        size_t a = s.find_first_not_of(" \t\r\n");
        if (a == std::string::npos) return {};
        size_t b = s.find_last_not_of(" \t\r\n");
        return s.substr(a, b - a + 1);
    };
    if (!trim(curAddr).empty()) return "direct";
    if (active) {
        if (auto r = trim(relay); !r.empty()) return "relay:" + r;
    }
    return {};
}

TailnetResult readTailnet() {
    TailnetResult out;
    if (!selectTailnetCli(out.net.cli, out.error)) {
        out.errKind = TailnetErrKind::Fatal;
        return out;
    }
    std::string raw;
    if (!tailscale(out.net.cli, L"status --json", raw, out.error, &out.errKind)) return out;
    auto stateDoc = JsonDoc::parse(raw);
    auto state = stateDoc.root();
    const std::string backendState = state.isObject() ? state.str("BackendState") : std::string{};
    if (backendState == "Starting") {
        out.errKind = TailnetErrKind::Transient;
        out.error = "Tailscale is reconnecting...";
        return out;
    }
    if (backendState != "Running") {
        out.errKind = TailnetErrKind::Fatal;
        out.error = "Connect to Tailscale";
        return out;
    }
    auto self = state["Self"];
    std::string dns = self.str("DNSName");
    if (dns.ends_with('.')) dns.pop_back();
    if (dns.empty()) {
        out.errKind = TailnetErrKind::Fatal;
        out.error = "Tailscale DNS unavailable";
        return out;
    }
    out.net.authority = dns + ":7443";
    self["TailscaleIPs"].forEachArray([&](JsonVal item) {
        auto ip = item.str();
        if (ip.empty()) return;
        out.net.selfIps.push_back(ip);
        if (out.net.ip.empty() && ip.find(':') == std::string::npos) out.net.ip = std::move(ip);
    });
    if (out.net.ip.empty()) {
        out.errKind = TailnetErrKind::Fatal;
        out.error = "Tailscale IPv4 unavailable";
        return out;
    }
    if (!self.boolean("Online", true)) {
        out.errKind = TailnetErrKind::Transient;
        out.error = "Tailscale is reconnecting...";
        return out;
    }
    state["CertDomains"].forEachArray([&](JsonVal item) {
        auto domain = item.str();
        if (!domain.empty()) out.net.certDomains.push_back(std::move(domain));
    });
    state["Peer"].forEachObject([&](std::string_view, JsonVal node) {
        auto name = node.str("DNSName");
        if (name.ends_with('.')) name.pop_back();
        TailnetPeer peer;
        peer.id = node.str("ID");
        peer.hostName = node.str("HostName");
        peer.name = resolvePeerDisplayName(peer.hostName, name);
        peer.dns = name;
        peer.os = node.str("OS");
        peer.curAddr = node.str("CurAddr");
        peer.relay = node.str("Relay");
        peer.lastSeen = node.str("LastSeen");
        peer.online = node.boolean("Online", false);
        peer.active = node.boolean("Active", false);
        node["TailscaleIPs"].forEachArray([&](JsonVal ip) {
            if (ip.isString()) peer.ips.push_back(ip.str());
        });
        out.net.peers.push_back(std::move(peer));
    });
    return out;
}

bool configureServe(const Tailnet& net, std::string& err, TailnetErrKind* kindOut) {
    return configureServeWith(net, err, kindOut,
        [&](std::wstring args, std::string& output, std::string& runErr, TailnetErrKind* kind) {
            return tailscale(net.cli, std::move(args), output, runErr, kind);
        });
}
} // namespace tv
