#include <windows.h>

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <mutex>
#include <string>
#include <thread>

#include "config.h"
#include "console.h"
#include "control.h"
#include "hooks.h"
#include "log.h"
#include "crashlog.h"
#include "tunnel.h"

namespace {

std::mutex g_mutex;
std::atomic<bool> g_started{false};
std::atomic<bool> g_stopRequested{false};
std::atomic<bool> g_enabled{false};

// Allocated once and never destroyed: the detours keep a raw pointer to it, so
// freeing it on stop would be a use-after-free. stop() makes it inert.
sn2lan::Tunnel* g_tunnel = nullptr;
sn2lan::Config g_config;
std::wstring g_moduleDir;
std::wstring g_configPath;
std::wstring g_logPath;
std::thread g_supervisor;
sn2lan::control::Server g_control;

std::atomic<int> g_probeStatus{0};  // 0=unknown, 1=not ready, 2=ready

std::string trim(const std::string& text) {
    const size_t first = text.find_first_not_of(" \t\r\n");
    if (first == std::string::npos) {
        return std::string();
    }
    const size_t last = text.find_last_not_of(" \t\r\n");
    return text.substr(first, last - first + 1);
}

std::string lower(std::string text) {
    for (char& c : text) {
        if (c >= 'A' && c <= 'Z') {
            c = static_cast<char>(c - 'A' + 'a');
        }
    }
    return text;
}

bool parseHostPort(const std::string& target, std::string* host, uint16_t* port) {
    const size_t colon = target.rfind(':');
    if (colon == std::string::npos || colon == 0 || colon + 1 >= target.size()) {
        if (target.empty()) {
            return false;
        }
        *host = target;
    } else {
        *host = target.substr(0, colon);
        const long value = std::strtol(target.c_str() + colon + 1, nullptr, 10);
        if (value <= 0 || value > 65535) {
            return false;
        }
        *port = static_cast<uint16_t>(value);
    }
    return !host->empty();
}

std::wstring envPath(const wchar_t* name) {
    wchar_t buffer[32768] = {0};
    const DWORD len = GetEnvironmentVariableW(name, buffer, static_cast<DWORD>(std::size(buffer)));
    if (len == 0 || len >= std::size(buffer)) {
        return std::wstring();
    }
    return std::wstring(buffer, len);
}

std::wstring moduleDir() {
    HMODULE module = nullptr;
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                       reinterpret_cast<LPCWSTR>(&moduleDir), &module);
    wchar_t path[MAX_PATH] = {0};
    if (module == nullptr || GetModuleFileNameW(module, path, MAX_PATH) == 0) {
        return L".";
    }
    std::wstring dir(path);
    const size_t slash = dir.find_last_of(L"\\/");
    if (slash == std::wstring::npos) {
        return L".";
    }
    return dir.substr(0, slash);
}

std::wstring joinPath(const std::wstring& dir, const wchar_t* name) {
    std::wstring out = dir;
    if (!out.empty() && out.back() != L'\\' && out.back() != L'/') {
        out += L'\\';
    }
    out += name;
    return out;
}

void printHelp() {
    sn2lan::consolePrintf("commands:");
    sn2lan::consolePrintf("  join <ip[:port]>  connect to a host, e.g. join 118.190.134.70:7777");
    sn2lan::consolePrintf("  status            show mode, listen state, peers, identity");
    sn2lan::consolePrintf("  port <n>          change the handshake port (default 7777)");
    sn2lan::consolePrintf("  version           print the mod version");
    sn2lan::consolePrintf("  clear             clear this window");
    sn2lan::consolePrintf("to host: just click Create multiplayer in the game.");
}

void printStatus() {
    const bool ready = g_tunnel != nullptr && g_tunnel->hostReady();
    const size_t peers = g_tunnel != nullptr ? g_tunnel->peerCount() : 0;
    sn2lan::consolePrintf("mode      : %s", g_config.forceIpDriver ? "ip (plain UDP)" : "eos tunnel");
    sn2lan::consolePrintf("handshake : tcp %u %s", g_config.controlPort,
                          g_control.running() ? "(listening)" : "(not listening)");
    sn2lan::consolePrintf("host room : %s", ready ? "open (this machine hosts)" : "closed - click Create multiplayer in game");
    sn2lan::consolePrintf("peers     : %zu", peers);
    sn2lan::consolePrintf("identity  : %s", sn2lan::loginOptionsPreview().empty()
                                                   ? "waiting for account login (SteamID only)"
                                                   : "ready (SonarPlayerId + SteamID)");
    sn2lan::consolePrintf("hooks     : %s", sn2lan::hooksInstalled() ? "installed" : "not installed");
}

void handleJoinRequest(const std::string& target);

bool startControlServer(uint16_t port) {
    g_control.stop();
    const bool ok = g_control.start(port, []() {
        return g_tunnel != nullptr && g_tunnel->hostReady();
    });
    if (ok) {
        SN2_LOG_INFO("handshake port %u (tcp) is listening", port);
    } else {
        SN2_LOG_WARN("control server failed to bind TCP %u (in use? firewall?)", port);
    }
    return ok;
}

void consoleCommand(const std::string& raw) {
    const std::string line = trim(raw);
    if (line.empty()) {
        return;
    }
    const size_t space = line.find(' ');
    const std::string command = lower(line.substr(0, space));
    const std::string args = space == std::string::npos ? std::string() : trim(line.substr(space + 1));

    if (command == "help" || command == "?") {
        printHelp();
    } else if (command == "join" || command == "connect") {
        if (args.empty()) {
            sn2lan::consolePrintf("usage: join <ip[:port]>   e.g. join 118.190.134.70:7777");
            return;
        }
        handleJoinRequest(args);
    } else if (command == "status") {
        printStatus();
    } else if (command == "port") {
        const long value = std::strtol(args.c_str(), nullptr, 10);
        if (args.empty() || value <= 0 || value > 65535) {
            sn2lan::consolePrintf("usage: port <1-65535>");
            return;
        }
        g_config.controlPort = static_cast<uint16_t>(value);
        startControlServer(g_config.controlPort);
        sn2lan::consolePrintf("handshake port set to %u", g_config.controlPort);
    } else if (command == "version" || command == "ver") {
        sn2lan::consolePrintf("SN2LAN 0.1.0 (%s mode)", g_config.forceIpDriver ? "ip" : "eos");
    } else if (command == "clear" || command == "cls") {
        sn2lan::consoleClear();
    } else {
        sn2lan::consolePrintf("unknown command '%s' - type help", command.c_str());
    }
}

void supervisorLoop() {
    int attempt = 0;
    uint64_t lastHealthLog = GetTickCount64();
    while (!g_stopRequested.load(std::memory_order_relaxed)) {
        if (g_enabled.load(std::memory_order_relaxed) && !sn2lan::hooksInstalled()) {
            ++attempt;
            if (sn2lan::installHooks(g_tunnel)) {
                SN2_LOG_INFO("hooks ready after %d attempt(s)", attempt);
            } else {
                SN2_LOG_WARN("hook attempt %d failed, retrying in 1s", attempt);
            }
        }

        if (g_tunnel != nullptr) {
            static bool lastReady = false;
            const bool ready = g_tunnel->hostReady();
            if (ready != lastReady) {
                lastReady = ready;
                if (ready) {
                    SN2_LOG_INFO("room: open (this machine is listening) - friends can join now");
                } else {
                    SN2_LOG_INFO("room: closed");
                }
            }
        }

        const uint64_t now = GetTickCount64();
        if (g_enabled.load(std::memory_order_relaxed) && now - lastHealthLog >= 60000 && g_tunnel) {
            lastHealthLog = now;
            const sn2lan::Tunnel::Stats stats = g_tunnel->stats();
            SN2_LOG_DEBUG("health: sent=%llu recv=%llu bytes_out=%llu bytes_in=%llu parse_errors=%llu queue_drops=%llu %s",
                          static_cast<unsigned long long>(stats.datagramsSent),
                          static_cast<unsigned long long>(stats.datagramsReceived),
                          static_cast<unsigned long long>(stats.bytesSent),
                          static_cast<unsigned long long>(stats.bytesReceived),
                          static_cast<unsigned long long>(stats.parseErrors),
                          static_cast<unsigned long long>(stats.queueDrops),
                          sn2lan::hookStatus().c_str());
        }

        const int steps = sn2lan::hooksInstalled() ? 50 : 10;
        for (int i = 0; i < steps && !g_stopRequested.load(std::memory_order_relaxed); ++i) {
            Sleep(100);
        }
    }
}

void handleJoinRequest(const std::string& target) {
    if (!g_config.forceIpDriver) {
        sn2lan::requestJoin(target);
        return;
    }
    std::thread([target]() {
        std::string host;
        uint16_t port = g_config.controlPort;
        if (!parseHostPort(target, &host, &port)) {
            sn2lan::consolePrintf("usage: join <ip[:port]>   e.g. join 118.190.134.70:7777");
            return;
        }
        sn2lan::consolePrintf("connecting to %s:%u ...", host.c_str(), port);
        SN2_LOG_INFO("probe %s:%u (tcp handshake)", host.c_str(), port);
        sn2lan::control::Status status = sn2lan::control::Status::NotReady;
        std::string error;
        if (!sn2lan::control::probe(host, port, &status, &error)) {
            SN2_LOG_WARN("handshake with %s:%u failed: %s", host.c_str(), port, error.c_str());
            g_probeStatus.store(0);
            sn2lan::consolePrintf("handshake failed: %s (check the address, frp mapping and firewall)", error.c_str());
            return;
        }
        if (status == sn2lan::control::Status::NotReady) {
            g_probeStatus.store(1);
            SN2_LOG_INFO("host %s:%u is online but has not created a multiplayer session yet",
                         host.c_str(), port);
            sn2lan::consolePrintf("host is online, but it has not clicked Create multiplayer yet");
            return;
        }
        if (status == sn2lan::control::Status::VersionMismatch) {
            sn2lan::consolePrintf("host runs a different mod version - update both sides");
            return;
        }
        SN2_LOG_INFO("handshake ok, joining %s:%u", host.c_str(), port);
        g_probeStatus.store(2);
        sn2lan::consolePrintf("handshake ok, joining %s:%u ...", host.c_str(), port);
        sn2lan::requestJoin(host + ":" + std::to_string(port));
    }).detach();
}

bool startInternal() {
    std::lock_guard<std::mutex> lock(g_mutex);
    if (g_started.load(std::memory_order_relaxed)) {
        return true;
    }

    sn2lan::consoleStart();

    g_moduleDir = moduleDir();
    // Env overrides keep multiple instances (and the Wine integration test)
    // from sharing one config/log file.
    g_configPath = envPath(L"SN2LAN_CONFIG");
    if (g_configPath.empty()) {
        g_configPath = joinPath(g_moduleDir, L"config.ini");
    }
    g_logPath = envPath(L"SN2LAN_LOG");
    if (g_logPath.empty()) {
        g_logPath = joinPath(g_moduleDir, L"sn2lan.log");
    }

    std::string error;
    const bool configOk = sn2lan::loadConfig(g_configPath, &g_config, &error);
    sn2lan::logInit(g_logPath, g_config.debug);
    sn2lan::installCrashLogger();
    sn2lan::consoleSetCommandHandler(&consoleCommand);

    sn2lan::consolePrintf("SN2LAN 0.1.0 (%s mode)", g_config.forceIpDriver ? "ip" : "eos");
    sn2lan::consolePrintf("host: click Create multiplayer in the game.");
    sn2lan::consolePrintf("join: type  join <ip[:port]>   e.g.  join 118.190.134.70:7777");
    sn2lan::consolePrintf("type help for the command list. log file: sn2lan.log");

    if (!configOk) {
        if (error == "config file not found") {
            SN2_LOG_INFO("no config.ini; running with built-in defaults (ip mode, handshake tcp %u)",
                         g_config.controlPort);
        } else {
            SN2_LOG_WARN("no usable config.ini (%s); using defaults", error.c_str());
        }
    }

    if (!g_config.enabled) {
        SN2_LOG_INFO("tunnel disabled in config.ini, staying idle");
        g_started.store(true);
        return true;
    }

    sn2lan::Tunnel::Options options;
    options.isHost = g_config.isHost;
    options.socketName = g_config.socketName;
    options.bindAddress = g_config.bindAddress;
    options.bindPort = g_config.bindPort;
    options.hostAddress = g_config.hostAddress;
    options.hostPort = g_config.hostPort;
    options.mtu = g_config.mtu;
    options.debug = g_config.debug;
    options.passthroughUntilSeen = g_config.passthroughUntilSeen;
    options.peerTimeoutMs = g_config.peerTimeoutMs;
    options.forceIpDriver = g_config.forceIpDriver;
    options.autoConnect = g_config.autoConnect;
    options.loginOptions = g_config.loginOptions;
    options.autoConnectDelaySec = g_config.autoConnectDelaySec;
    options.skipEosHooks = g_config.skipEosHooks;

    if (g_tunnel == nullptr) {
        g_tunnel = new sn2lan::Tunnel();
    }
    if (g_config.forceIpDriver) {
        // IP mode: TCP 7777 is the control channel, UDP 7777 belongs to the
        // game's IpNetDriver. The tunnel only carries options and identity.
        g_tunnel->configure(options);
    } else if (!g_tunnel->start(options)) {
        SN2_LOG_ERROR("tunnel failed to start");
        return false;
    }

    g_stopRequested.store(false);
    g_enabled.store(true);
    g_started.store(true);
    g_supervisor = std::thread(supervisorLoop);
    // Try once synchronously; the supervisor keeps retrying if the exe is not
    // ready yet.
    sn2lan::installHooks(g_tunnel);

    // Every instance can host: the handshake listener is cheap and answering
    // "not ready" is what tells a friend whether the room exists.
    startControlServer(g_config.controlPort);

    SN2_LOG_INFO("SN2LAN started (mode=%s, handshake tcp %u, passthrough_until_seen=%d)",
                 g_config.forceIpDriver ? "ip" : "eos", g_config.controlPort,
                 g_config.passthroughUntilSeen ? 1 : 0);
    return true;
}

void stopInternal() {
    std::lock_guard<std::mutex> lock(g_mutex);
    if (!g_started.exchange(false, std::memory_order_relaxed)) {
        return;
    }
    g_enabled.store(false);
    g_stopRequested.store(true);
    if (g_supervisor.joinable()) {
        g_supervisor.join();
    }
    // Detach the detours from the tunnel but leave them installed, then stop
    // the socket. The Tunnel object stays alive until process exit.
    sn2lan::removeHooks();
    g_control.stop();
    if (g_tunnel != nullptr) {
        g_tunnel->stop();
    }
    SN2_LOG_INFO("SN2LAN stopped");
    sn2lan::logShutdown();
}

}  // namespace

extern "C" __declspec(dllexport) int luaopen_sn2lan(void* /*lua_State*/) {
    // Initialise without touching the Lua stack; the Lua mod only needs this
    // call to happen once the loader has brought us up.
    startInternal();
    return 0;
}

extern "C" __declspec(dllexport) void sn2lan_start() {
    startInternal();
}

extern "C" __declspec(dllexport) void sn2lan_stop() {
    stopInternal();
}

extern "C" __declspec(dllexport) const char* sn2lan_status() {
    static thread_local char buffer[512];
    std::lock_guard<std::mutex> lock(g_mutex);
    const bool running = g_tunnel && g_tunnel->running();
    if (!g_started.load(std::memory_order_relaxed)) {
        std::snprintf(buffer, sizeof(buffer), "state=stopped enabled=%d", g_enabled.load() ? 1 : 0);
        return buffer;
    }
    if (!g_enabled.load(std::memory_order_relaxed)) {
        std::snprintf(buffer, sizeof(buffer), "state=idle (disabled in config)");
        return buffer;
    }
    const sn2lan::Tunnel::Stats stats = g_tunnel ? g_tunnel->stats() : sn2lan::Tunnel::Stats{};
    std::snprintf(buffer, sizeof(buffer),
                  "state=%s mode=%s hooks=%d host_ready=%d peers=%zu sent=%llu recv=%llu parse_errors=%llu %s",
                  running ? "running" : "starting", g_config.forceIpDriver ? "ip" : "eos",
                  sn2lan::hooksInstalled() ? 1 : 0, (g_tunnel && g_tunnel->hostReady()) ? 1 : 0,
                  g_tunnel ? g_tunnel->peerCount() : 0,
                  static_cast<unsigned long long>(stats.datagramsSent),
                  static_cast<unsigned long long>(stats.datagramsReceived),
                  static_cast<unsigned long long>(stats.parseErrors), sn2lan::hookStatus().c_str());
    return buffer;
}

extern "C" __declspec(dllexport) const char* sn2lan_version() {
    return "0.1.0";
}

BOOL APIENTRY DllMain(HMODULE module, DWORD reason, LPVOID /*reserved*/) {
    if (reason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(module);
#if defined(SN2LAN_STANDALONE)
        // Loaded as the dwmapi proxy while the process is starting. Do the
        // real work (file IO, sockets, MinHook) on a worker thread because
        // DllMain runs under the loader lock.
        CreateThread(nullptr, 0, [](LPVOID) -> DWORD { startInternal(); return 0; }, nullptr, 0, nullptr);
#endif
    } else if (reason == DLL_PROCESS_DETACH) {
        // Runs under the loader lock. Do not call MinHook or join threads here
        // (MH_DisableHook freezes every thread and would deadlock); just make
        // the detours inert and let process teardown reclaim everything.
        g_stopRequested.store(true);
        g_enabled.store(false);
        sn2lan::removeHooks();
    }
    return TRUE;
}
