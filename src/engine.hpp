#pragma once
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>

#include <atomic>
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <vector>

// Where the local CONNECT proxy sends its traffic.
// Auto = probe WARP, then the Windows system proxy, then common local proxy ports.
enum class UpstreamKind { Auto, Warp, Socks5, HttpConnect, Direct };

struct UpstreamConfig {
    UpstreamKind kind = UpstreamKind::Auto;
    std::string host = "127.0.0.1";
    uint16_t port = 0;
    std::string user;
    std::string pass;
    bool autoDetected = false;

    std::wstring Describe() const;
    std::string ToSpec() const;
    static const wchar_t* KindName(UpstreamKind k);
    static bool Parse(const std::wstring& spec, UpstreamConfig& out);
};

struct EngineStatus {
    bool warpInstalled = false;
    bool warpServiceRunning = false;
    bool warpConnected = false;
    bool warpSocksActive = false;
    bool proxyActive = false;
    bool serviceJsonWired = false;
    bool autoSwitch = true;
    bool upstreamResolved = false;
    std::wstring egressIp = L"N/A";
    std::wstring warpCliPath;
    std::wstring opencodeCliPath;
    std::wstring opencodeDbPath;
    std::wstring upstreamLabel = L"Auto-detect";
    std::wstring upstreamSpec = L"auto";
};

class OpenCodeEngine {
public:
    static constexpr uint16_t kLocalProxyPort = 41987;
    static constexpr uint16_t kWarpSocksPort = 40000;

    OpenCodeEngine();
    ~OpenCodeEngine();

    OpenCodeEngine(const OpenCodeEngine&) = delete;
    OpenCodeEngine& operator=(const OpenCodeEngine&) = delete;

    void SetLogCallback(std::function<void(const std::wstring&)> cb);
    void SetStatusCallback(std::function<void()> cb);

    bool StartProtection();
    void StopProtection();
    void SwitchFreshAddressAsync();
    int ClearLockout();
    void SetAutoSwitch(bool enabled);
    bool IsProxyActive() const { return proxyActive_.load(); }
    EngineStatus GetStatus();

    // Upstream selection (WARP is only one option now).
    void SetUpstream(const std::wstring& spec);
    std::wstring GetUpstreamSpec();
    std::wstring DetectUpstream();
    std::wstring TestUpstream(const std::wstring& spec);

private:
    void Log(const std::wstring& msg);
    void NotifyStatus();

    // Path discovery
    std::wstring FindWarpCli();
    std::wstring FindOpenCodeCli();
    std::wstring FindOpenCodeDb();
    std::wstring FindOpenCodeLog();
    std::wstring FindServiceJson();
    std::vector<std::wstring> FindDraftsSqliteCandidates();

    // Process & WARP helpers
    bool RunCommand(const std::wstring& exe, const std::wstring& args, std::string& out, DWORD timeoutMs);
    bool IsWarpServiceRunning(const std::wstring& warpCli);
    bool EnsureWarpServiceStarted(const std::wstring& warpCli);
    bool IsWarpConnected(const std::wstring& warpCli);
    bool EnsureWarpProxyMode(const std::wstring& warpCli);
    bool RotateWarp(std::string& oldIp, std::string& newIp);

    // Upstream config storage / resolution
    std::wstring UpstreamConfigPath();
    UpstreamConfig LoadConfiguredUpstream();
    void SaveConfiguredUpstream(const UpstreamConfig& cfg);
    UpstreamConfig ResolveUpstream(bool forceReprobe);
    UpstreamConfig AutoDetectUpstream(bool verbose);
    UpstreamConfig SystemProxyUpstream();

    // Networking & Proxy
    bool TestTcpConnect(const char* host, uint16_t port, int timeoutMs);
    SOCKET TcpConnectTo(const std::string& host, uint16_t port, int timeoutMs);
    SOCKET Socks5ConnectEx(const std::string& host, uint16_t port,
                           const std::string& proxyHost, uint16_t proxyPort,
                           const std::string& user, const std::string& pass, int timeoutMs);
    SOCKET HttpConnectEx(const std::string& host, uint16_t port,
                         const std::string& proxyHost, uint16_t proxyPort,
                         const std::string& user, const std::string& pass, int timeoutMs);
    SOCKET ConnectViaProxy(const UpstreamConfig& cfg, const std::string& host, uint16_t port, int timeoutMs);
    SOCKET ConnectUpstream(const std::string& host, uint16_t port, bool allowDirect, bool* viaUpstream);
    bool GetWarpIpv6Address(IN6_ADDR& outAddr);
    bool IsOpenCodeHost(const std::string& host);
    bool ProbeUpstream(const UpstreamConfig& cfg, std::string& egressIp, int timeoutMs);
    std::string GetEgressIp(int timeoutMs);
    bool RotateUpstream(std::string& oldIp, std::string& newIp);

    static DWORD WINAPI AcceptThreadProc(LPVOID param);
    static DWORD WINAPI ClientThreadProc(LPVOID param);
    static DWORD WINAPI MonitorThreadProc(LPVOID param);
    static DWORD WINAPI RotateThreadProc(LPVOID param);

    void AcceptLoop();
    void HandleProxyClient(SOCKET clientSock);
    void RelaySockets(SOCKET a, SOCKET b, int64_t generation);
    void MonitorLoop();
    void PerformAddressSwitch();

    // OpenCode config & DB
    bool WireOpenCodeServiceJson();
    void UnwireOpenCodeServiceJson();
    std::string GetStuckSessionId(int lookbackSeconds);
    std::string GetLatestSessionId();
    bool DispatchContinue(const std::string& sessionHint);

    std::function<void(const std::wstring&)> logCb_;
    std::function<void()> statusCb_;
    std::mutex cbMutex_;

    std::mutex upstreamMutex_;
    UpstreamConfig configuredUpstream_;
    UpstreamConfig resolvedUpstream_;
    std::atomic<bool> upstreamDirty_{true};

    std::atomic<bool> proxyActive_{false};
    std::atomic<bool> stopping_{false};
    std::atomic<bool> autoSwitch_{true};
    std::atomic<bool> rotating_{false};
    std::atomic<int64_t> generation_{0};

    SOCKET listenSock_ = INVALID_SOCKET;
    HANDLE acceptThread_ = nullptr;
    HANDLE monitorThread_ = nullptr;
    bool wsaInitialized_ = false;
};
