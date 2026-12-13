#include "engine.hpp"
#include "sqlite_dyn.hpp"

#include <iphlpapi.h>
#include <shellapi.h>
#include <shlobj.h>

#include <algorithm>
#include <cctype>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <sstream>

namespace fs = std::filesystem;

namespace {

std::wstring ToWide(const std::string& s) {
    if (s.empty()) return {};
    int len = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    if (len <= 0) return {};
    std::wstring out(len, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), out.data(), len);
    return out;
}

std::string ToUtf8(const std::wstring& w) {
    if (w.empty()) return {};
    int len = WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
    if (len <= 0) return {};
    std::string out(len, '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), out.data(), len, nullptr, nullptr);
    return out;
}

std::string ToLowerAscii(std::string s) {
    for (char& c : s) {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    return s;
}

std::wstring GetEnvVarW(const wchar_t* name) {
    DWORD needed = GetEnvironmentVariableW(name, nullptr, 0);
    if (needed == 0) return {};
    std::wstring buf(needed, L'\0');
    DWORD written = GetEnvironmentVariableW(name, buf.data(), needed);
    if (written == 0) return {};
    buf.resize(written);
    return buf;
}

std::wstring GetKnownProfilePath() {
    PWSTR path = nullptr;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Profile, 0, nullptr, &path)) && path) {
        std::wstring result(path);
        CoTaskMemFree(path);
        return result;
    }
    return GetEnvVarW(L"USERPROFILE");
}

bool FileExists(const std::wstring& path) {
    if (path.empty()) return false;
    DWORD attrs = GetFileAttributesW(path.c_str());
    return attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_DIRECTORY) == 0;
}

std::string ReadWholeFile(const std::wstring& path) {
    std::ifstream ifs(fs::path(path), std::ios::binary);
    if (!ifs) return {};
    std::ostringstream oss;
    oss << ifs.rdbuf();
    return oss.str();
}

void WriteWholeFile(const std::wstring& path, const std::string& content) {
    std::ofstream ofs(fs::path(path), std::ios::binary | std::ios::trunc);
    if (ofs) {
        ofs.write(content.data(), static_cast<std::streamsize>(content.size()));
    }
}

void StripJsonEnvKey(std::string& jsonText, const std::string& key) {
    // Lightweight removal of `"KEY": "..."` inside service.json while preserving valid JSON
    std::string quoted = "\"" + key + "\"";
    size_t pos = 0;
    while ((pos = jsonText.find(quoted, pos)) != std::string::npos) {
        size_t colon = jsonText.find(':', pos + quoted.size());
        if (colon == std::string::npos) break;
        size_t valStart = jsonText.find_first_not_of(" \t\r\n", colon + 1);
        if (valStart == std::string::npos || jsonText[valStart] != '"') {
            pos += quoted.size();
            continue;
        }
        size_t valEnd = valStart + 1;
        while (valEnd < jsonText.size()) {
            if (jsonText[valEnd] == '\\' && valEnd + 1 < jsonText.size()) {
                valEnd += 2;
                continue;
            }
            if (jsonText[valEnd] == '"') {
                ++valEnd;
                break;
            }
            ++valEnd;
        }
        size_t eraseStart = pos;
        size_t eraseEnd = valEnd;
        size_t after = jsonText.find_first_not_of(" \t\r\n", eraseEnd);
        if (after != std::string::npos && jsonText[after] == ',') {
            eraseEnd = after + 1;
        } else {
            size_t before = jsonText.find_last_not_of(" \t\r\n", eraseStart > 0 ? eraseStart - 1 : 0);
            if (before != std::string::npos && jsonText[before] == ',') {
                eraseStart = before;
            }
        }
        jsonText.erase(eraseStart, eraseEnd - eraseStart);
    }
}

void UpsertJsonEnvKey(std::string& jsonText, const std::string& key, const std::string& val) {
    StripJsonEnvKey(jsonText, key);
    if (jsonText.empty()) {
        jsonText = "{}";
    }
    size_t closeBrace = jsonText.rfind('}');
    if (closeBrace == std::string::npos) {
        jsonText = "{}";
        closeBrace = 1;
    }
    size_t prevNonWs = jsonText.find_last_not_of(" \t\r\n", closeBrace > 0 ? closeBrace - 1 : 0);
    bool needsComma = (prevNonWs != std::string::npos && jsonText[prevNonWs] != '{' && jsonText[prevNonWs] != ',');
    std::string entry = (needsComma ? ",\n  \"" : "\n  \"") + key + "\": \"" + val + "\"\n";
    jsonText.insert(closeBrace, entry);
}

std::string TrimAscii(std::string s) {
    size_t begin = s.find_first_not_of(" \t\r\n");
    if (begin == std::string::npos) return {};
    size_t end = s.find_last_not_of(" \t\r\n");
    return s.substr(begin, end - begin + 1);
}

std::string Base64Encode(const std::string& in) {
    static const char* tbl = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    out.reserve(((in.size() + 2) / 3) * 4);
    size_t i = 0;
    while (i + 2 < in.size()) {
        uint32_t v = (static_cast<uint32_t>(static_cast<uint8_t>(in[i])) << 16) |
                     (static_cast<uint32_t>(static_cast<uint8_t>(in[i + 1])) << 8) |
                     static_cast<uint32_t>(static_cast<uint8_t>(in[i + 2]));
        out += tbl[(v >> 18) & 63];
        out += tbl[(v >> 12) & 63];
        out += tbl[(v >> 6) & 63];
        out += tbl[v & 63];
        i += 3;
    }
    if (i < in.size()) {
        uint32_t v = static_cast<uint32_t>(static_cast<uint8_t>(in[i])) << 16;
        if (i + 1 < in.size()) {
            v |= static_cast<uint32_t>(static_cast<uint8_t>(in[i + 1])) << 8;
        }
        out += tbl[(v >> 18) & 63];
        out += tbl[(v >> 12) & 63];
        out += (i + 1 < in.size()) ? tbl[(v >> 6) & 63] : '=';
        out += '=';
    }
    return out;
}

// Parses "host:port" / "[v6]:port" / "host".port == 0 means "caller decides".
bool SplitHostPort(const std::string& in, std::string& host, uint16_t& port, uint16_t defPort) {
    std::string s = TrimAscii(in);
    if (s.empty()) return false;
    port = defPort;
    if (s.front() == '[') {
        size_t close = s.find(']');
        if (close == std::string::npos) return false;
        host = s.substr(1, close - 1);
        if (close + 1 < s.size() && s[close + 1] == ':') {
            try { port = static_cast<uint16_t>(std::stoi(s.substr(close + 2))); } catch (...) { port = defPort; }
        }
        return !host.empty();
    }
    size_t colon = s.rfind(':');
    if (colon == std::string::npos) {
        host = s;
        return !host.empty();
    }
    host = s.substr(0, colon);
    try { port = static_cast<uint16_t>(std::stoi(s.substr(colon + 1))); } catch (...) { port = defPort; }
    return !host.empty() && port != 0;
}

struct ProbeCandidate {
    uint16_t port;
    UpstreamKind kind;
};

// Plain-HTTP egress checks. 1.1.1.1 moved to answering 301 -> https on :80,
// so we try no-TLS IP services first and keep the trace endpoint as a fallback.
struct EgressEndpoint {
    const char* host;
    const char* path;
};

const EgressEndpoint kEgressEndpoints[] = {
    {"api.ipify.org", "/"},
    {"icanhazip.com", "/"},
    {"checkip.amazonaws.com", "/"},
    {"ip-api.com", "/line/?fields=query"},
    {"1.1.1.1", "/cdn-cgi/trace"},
};

bool LooksLikeIp(const std::string& s) {
    if (s.size() < 3 || s.size() > 45) return false;
    bool hasSep = false;
    for (char c : s) {
        unsigned char uc = static_cast<unsigned char>(c);
        if (std::isdigit(uc) || c == '.') { hasSep = hasSep || c == '.'; continue; }
        if (c == ':') { hasSep = true; continue; }
        if (std::isxdigit(uc)) continue;
        return false;
    }
    return hasSep;
}

std::string ExtractEgressIpFromHttp(const std::string& resp) {
    size_t hdrEnd = resp.find("\r\n\r\n");
    std::string body = (hdrEnd == std::string::npos) ? resp : resp.substr(hdrEnd + 4);

    std::istringstream iss(body);
    std::string line;
    while (std::getline(iss, line)) {
        std::string t = TrimAscii(line);
        if (t.rfind("ip=", 0) == 0) {
            std::string v = TrimAscii(t.substr(3));
            if (LooksLikeIp(v)) return v;
        }
    }

    std::string first = TrimAscii(body.substr(0, body.find_first_of("\r\n")));
    if (LooksLikeIp(first)) return first;
    return {};
}

// Ports that common VPN / proxy clients expose locally.
// Order matters: the first one that actually reaches the internet wins.
const ProbeCandidate kProbeCandidates[] = {
    {1080,  UpstreamKind::Socks5},      // generic socks5 / ssh -D
    {1081,  UpstreamKind::Socks5},
    {1086,  UpstreamKind::Socks5},
    {7891,  UpstreamKind::Socks5},      // Clash mixed/socks
    {7898,  UpstreamKind::Socks5},      // Clash Verge socks
    {2080,  UpstreamKind::Socks5},      // v2rayN
    {10808, UpstreamKind::Socks5},      // v2ray / xray
    {10810, UpstreamKind::Socks5},
    {9050,  UpstreamKind::Socks5},      // Tor
    {9150,  UpstreamKind::Socks5},      // Tor Browser
    {7890,  UpstreamKind::HttpConnect}, // Clash http
    {7897,  UpstreamKind::HttpConnect}, // Clash Verge
    {2081,  UpstreamKind::HttpConnect}, // v2rayN http
    {10809, UpstreamKind::HttpConnect}, // v2ray http
    {10801, UpstreamKind::HttpConnect},
    {7890,  UpstreamKind::Socks5},      // Clash mixed port also speaks socks5
    {7891,  UpstreamKind::HttpConnect},
    {8118,  UpstreamKind::HttpConnect}, // privoxy
    {3128,  UpstreamKind::HttpConnect}, // squid
    {8080,  UpstreamKind::HttpConnect},
    {8888,  UpstreamKind::HttpConnect},
};

struct ClientThreadArg {
    OpenCodeEngine* engine;
    SOCKET sock;
};

} // namespace

const wchar_t* UpstreamConfig::KindName(UpstreamKind k) {
    switch (k) {
    case UpstreamKind::Auto: return L"Auto";
    case UpstreamKind::Warp: return L"WARP";
    case UpstreamKind::Socks5: return L"SOCKS5";
    case UpstreamKind::HttpConnect: return L"HTTP";
    case UpstreamKind::Direct: return L"Direct";
    }
    return L"?";
}

std::wstring UpstreamConfig::Describe() const {
    switch (kind) {
    case UpstreamKind::Auto:
        return L"Auto-detect (WARP -> system proxy -> local ports)";
    case UpstreamKind::Direct:
        return L"Direct (no upstream)";
    case UpstreamKind::Warp:
        return L"WARP SOCKS5 127.0.0.1:40000";
    default:
        break;
    }
    std::wstring label = std::wstring(KindName(kind)) + L" " + ToWide(host) + L":" + std::to_wstring(port);
    if (!user.empty()) label += L" (auth)";
    if (autoDetected) label += L" (auto)";
    return label;
}

std::string UpstreamConfig::ToSpec() const {
    switch (kind) {
    case UpstreamKind::Auto: return "auto";
    case UpstreamKind::Warp: return "warp";
    case UpstreamKind::Direct: return "direct";
    default: break;
    }
    std::string scheme = (kind == UpstreamKind::Socks5) ? "socks5://" : "http://";
    std::string cred;
    if (!user.empty()) {
        cred = user;
        if (!pass.empty()) cred += ":" + pass;
        cred += "@";
    }
    return scheme + cred + host + ":" + std::to_string(port);
}

bool UpstreamConfig::Parse(const std::wstring& spec, UpstreamConfig& out) {
    const std::string raw = TrimAscii(ToUtf8(spec));
    const std::string s = ToLowerAscii(raw); // for scheme/keyword matching only
    if (s.empty() || s == "auto" || s == "detect") {
        out = UpstreamConfig{};
        out.kind = UpstreamKind::Auto;
        return true;
    }
    if (s == "warp" || s == "warp://" || s == "cloudflare" || s == "cloudflarewarp") {
        out = UpstreamConfig{};
        out.kind = UpstreamKind::Warp;
        out.port = 40000;
        return true;
    }
    if (s == "direct" || s == "none" || s == "off") {
        out = UpstreamConfig{};
        out.kind = UpstreamKind::Direct;
        return true;
    }

    UpstreamConfig cfg;
    std::string rest = raw; // keep original case for credentials
    bool socks = false;
    bool http = false;
    size_t prefixLen = 0;
    if (s.rfind("socks5h://", 0) == 0) { socks = true; prefixLen = 10; }
    else if (s.rfind("socks5://", 0) == 0) { socks = true; prefixLen = 9; }
    else if (s.rfind("socks://", 0) == 0) { socks = true; prefixLen = 8; }
    else if (s.rfind("https://", 0) == 0) { http = true; prefixLen = 8; }
    else if (s.rfind("connect://", 0) == 0) { http = true; prefixLen = 10; }
    else if (s.rfind("http://", 0) == 0) { http = true; prefixLen = 7; }
    if (prefixLen > 0) rest = raw.substr(prefixLen);

    size_t slash = rest.find('/');
    if (slash != std::string::npos) rest = rest.substr(0, slash);

    std::string creds;
    size_t at = rest.rfind('@');
    if (at != std::string::npos) {
        creds = rest.substr(0, at);
        rest = rest.substr(at + 1);
    }

    std::string host;
    uint16_t port = 0;
    if (!SplitHostPort(rest, host, port, 0)) return false;

    if (!socks && !http) {
        // Bare "host:port" — guess the protocol from the port.
        switch (port) {
        case 40000: cfg.kind = UpstreamKind::Warp; break;
        case 1080: case 1081: case 1086: case 7891: case 7898: case 2080:
        case 10808: case 10810: case 9050: case 9150:
            cfg.kind = UpstreamKind::Socks5;
            break;
        default:
            cfg.kind = UpstreamKind::HttpConnect;
            break;
        }
        if (cfg.kind == UpstreamKind::Warp) {
            cfg.host = "127.0.0.1";
            cfg.port = 40000;
            out = cfg;
            return true;
        }
    } else {
        cfg.kind = socks ? UpstreamKind::Socks5 : UpstreamKind::HttpConnect;
    }

    cfg.host = host;
    cfg.port = port;
    if (!creds.empty()) {
        size_t colon = creds.find(':');
        if (colon == std::string::npos) {
            cfg.user = creds;
        } else {
            cfg.user = creds.substr(0, colon);
            cfg.pass = creds.substr(colon + 1);
        }
    }
    out = cfg;
    return true;
}

OpenCodeEngine::OpenCodeEngine() {
    WSADATA wsa{};
    wsaInitialized_ = (WSAStartup(MAKEWORD(2, 2), &wsa) == 0);
}

OpenCodeEngine::~OpenCodeEngine() {
    StopProtection();
    if (wsaInitialized_) {
        WSACleanup();
        wsaInitialized_ = false;
    }
}

void OpenCodeEngine::SetLogCallback(std::function<void(const std::wstring&)> cb) {
    std::lock_guard<std::mutex> lock(cbMutex_);
    logCb_ = std::move(cb);
}

void OpenCodeEngine::SetStatusCallback(std::function<void()> cb) {
    std::lock_guard<std::mutex> lock(cbMutex_);
    statusCb_ = std::move(cb);
}

void OpenCodeEngine::Log(const std::wstring& msg) {
    std::function<void(const std::wstring&)> cb;
    {
        std::lock_guard<std::mutex> lock(cbMutex_);
        cb = logCb_;
    }
    if (cb) cb(msg);
}

void OpenCodeEngine::NotifyStatus() {
    std::function<void()> cb;
    {
        std::lock_guard<std::mutex> lock(cbMutex_);
        cb = statusCb_;
    }
    if (cb) cb();
}

void OpenCodeEngine::SetAutoSwitch(bool enabled) {
    autoSwitch_.store(enabled);
}

std::wstring OpenCodeEngine::FindWarpCli() {
    WCHAR found[MAX_PATH]{};
    if (SearchPathW(nullptr, L"warp-cli.exe", nullptr, MAX_PATH, found, nullptr) > 0) {
        return found;
    }
    std::vector<std::wstring> candidates;
    if (auto pf = GetEnvVarW(L"ProgramFiles"); !pf.empty()) {
        candidates.push_back(pf + L"\\Cloudflare\\Cloudflare WARP\\warp-cli.exe");
    }
    if (auto pf86 = GetEnvVarW(L"ProgramFiles(x86)"); !pf86.empty()) {
        candidates.push_back(pf86 + L"\\Cloudflare\\Cloudflare WARP\\warp-cli.exe");
    }
    if (auto local = GetEnvVarW(L"LOCALAPPDATA"); !local.empty()) {
        candidates.push_back(local + L"\\Cloudflare\\Cloudflare WARP\\warp-cli.exe");
    }
    candidates.push_back(L"C:\\Program Files\\Cloudflare\\Cloudflare WARP\\warp-cli.exe");
    for (const auto& c : candidates) {
        if (FileExists(c)) return c;
    }
    return {};
}

std::wstring OpenCodeEngine::FindOpenCodeCli() {
    WCHAR found[MAX_PATH]{};
    if (SearchPathW(nullptr, L"opencode.exe", nullptr, MAX_PATH, found, nullptr) > 0) {
        return found;
    }
    std::vector<std::wstring> candidates;
    if (auto local = GetEnvVarW(L"LOCALAPPDATA"); !local.empty()) {
        candidates.push_back(local + L"\\Programs\\ai.opencode.desktop\\resources\\opencode-cli.exe");
        candidates.push_back(local + L"\\opencode\\opencode.exe");
    }
    if (auto profile = GetKnownProfilePath(); !profile.empty()) {
        candidates.push_back(profile + L"\\.opencode\\bin\\opencode.exe");
        candidates.push_back(profile + L"\\.bun\\bin\\opencode.exe");
    }
    if (auto appdata = GetEnvVarW(L"APPDATA"); !appdata.empty()) {
        candidates.push_back(appdata + L"\\npm\\opencode.cmd");
    }
    for (const auto& c : candidates) {
        if (FileExists(c)) return c;
    }
    return {};
}

std::wstring OpenCodeEngine::FindOpenCodeDb() {
    std::wstring profile = GetKnownProfilePath();
    if (profile.empty()) return {};
    fs::path dir = fs::path(profile) / L".local" / L"share" / L"opencode";
    std::error_code ec;
    if (!fs::exists(dir, ec) || !fs::is_directory(dir, ec)) return {};

    fs::path best;
    fs::file_time_type bestTime{};
    for (const auto& entry : fs::directory_iterator(dir, ec)) {
        if (ec || !entry.is_regular_file(ec)) continue;
        if (entry.path().extension() == L".db") {
            auto t = entry.last_write_time(ec);
            if (!ec && (best.empty() || t > bestTime)) {
                best = entry.path();
                bestTime = t;
            }
        }
    }
    return best.wstring();
}

std::wstring OpenCodeEngine::FindOpenCodeLog() {
    std::wstring profile = GetKnownProfilePath();
    if (profile.empty()) return {};
    return (fs::path(profile) / L".local" / L"share" / L"opencode" / L"opencode.log").wstring();
}

std::wstring OpenCodeEngine::FindServiceJson() {
    std::wstring profile = GetKnownProfilePath();
    if (profile.empty()) return {};
    return (fs::path(profile) / L".config" / L"opencode" / L"service.json").wstring();
}

std::vector<std::wstring> OpenCodeEngine::FindDraftsSqliteCandidates() {
    std::vector<std::wstring> out;
    if (auto appdata = GetEnvVarW(L"APPDATA"); !appdata.empty()) {
        out.push_back((fs::path(appdata) / L"ai.opencode.desktop" / L"drafts.sqlite").wstring());
    }
    if (auto profile = GetKnownProfilePath(); !profile.empty()) {
        out.push_back((fs::path(profile) / L".config" / L"ai.opencode.desktop" / L"drafts.sqlite").wstring());
        out.push_back((fs::path(profile) / L".local" / L"share" / L"opencode" / L"drafts.sqlite").wstring());
    }
    return out;
}

bool OpenCodeEngine::RunCommand(const std::wstring& exe, const std::wstring& args, std::string& out, DWORD timeoutMs) {
    out.clear();
    if (exe.empty()) return false;

    SECURITY_ATTRIBUTES sa{};
    sa.nLength = sizeof(sa);
    sa.bInheritHandle = TRUE;

    HANDLE hRead = nullptr;
    HANDLE hWrite = nullptr;
    if (!CreatePipe(&hRead, &hWrite, &sa, 0)) return false;
    SetHandleInformation(hRead, HANDLE_FLAG_INHERIT, 0);

    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;
    si.hStdOutput = hWrite;
    si.hStdError = hWrite;

    PROCESS_INFORMATION pi{};
    std::wstring cmdLine = L"\"" + exe + L"\"";
    if (!args.empty()) {
        cmdLine += L" " + args;
    }

    BOOL ok = CreateProcessW(
        nullptr,
        cmdLine.data(),
        nullptr,
        nullptr,
        TRUE,
        CREATE_NO_WINDOW,
        nullptr,
        nullptr,
        &si,
        &pi
    );

    CloseHandle(hWrite);
    if (!ok) {
        CloseHandle(hRead);
        return false;
    }

    DWORD startTick = GetTickCount();
    char buf[4096];
    for (;;) {
        DWORD avail = 0;
        while (PeekNamedPipe(hRead, nullptr, 0, nullptr, &avail, nullptr) && avail > 0) {
            DWORD readBytes = 0;
            if (!ReadFile(hRead, buf, sizeof(buf), &readBytes, nullptr) || readBytes == 0) break;
            out.append(buf, readBytes);
        }

        if (WaitForSingleObject(pi.hProcess, 50) == WAIT_OBJECT_0) {
            while (PeekNamedPipe(hRead, nullptr, 0, nullptr, &avail, nullptr) && avail > 0) {
                DWORD readBytes = 0;
                if (!ReadFile(hRead, buf, sizeof(buf), &readBytes, nullptr) || readBytes == 0) break;
                out.append(buf, readBytes);
            }
            break;
        }

        if (GetTickCount() - startTick > timeoutMs) {
            TerminateProcess(pi.hProcess, 1);
            CloseHandle(hRead);
            CloseHandle(pi.hProcess);
            CloseHandle(pi.hThread);
            return false;
        }
    }

    DWORD exitCode = 1;
    GetExitCodeProcess(pi.hProcess, &exitCode);
    CloseHandle(hRead);
    CloseHandle(pi.hProcess);
    CloseHandle(pi.hThread);
    return exitCode == 0;
}

bool OpenCodeEngine::IsWarpServiceRunning(const std::wstring& warpCli) {
    std::string out;
    if (!RunCommand(warpCli, L"status", out, 3000)) return false;
    std::string lower = ToLowerAscii(out);
    return lower.find("daemon") == std::string::npos || lower.find("not running") == std::string::npos;
}

bool OpenCodeEngine::EnsureWarpServiceStarted(const std::wstring& warpCli) {
    if (IsWarpServiceRunning(warpCli)) return true;

    Log(L"[!] CloudflareWARP daemon is stopped. Requesting UAC to start service...");
    SHELLEXECUTEINFOW sei{};
    sei.cbSize = sizeof(sei);
    sei.fMask = SEE_MASK_NOCLOSEPROCESS;
    sei.lpVerb = L"runas";
    sei.lpFile = L"sc.exe";
    sei.lpParameters = L"start CloudflareWARP";
    sei.nShow = SW_HIDE;

    if (!ShellExecuteExW(&sei)) {
        Log(L"[-] UAC declined or failed to launch sc.exe.");
        return false;
    }
    if (sei.hProcess) {
        WaitForSingleObject(sei.hProcess, 15000);
        CloseHandle(sei.hProcess);
    }

    for (int i = 0; i < 12; ++i) {
        Sleep(700);
        if (IsWarpServiceRunning(warpCli)) {
            Log(L"[+] CloudflareWARP service started.");
            return true;
        }
    }
    Log(L"[-] CloudflareWARP service did not respond in time.");
    return false;
}

bool OpenCodeEngine::IsWarpConnected(const std::wstring& warpCli) {
    std::string out;
    if (!RunCommand(warpCli, L"status", out, 3000)) return false;
    std::string lower = ToLowerAscii(out);
    return lower.find("connected") != std::string::npos && lower.find("disconnected") == std::string::npos;
}

bool OpenCodeEngine::EnsureWarpProxyMode(const std::wstring& warpCli) {
    if (!EnsureWarpServiceStarted(warpCli)) return false;

    std::string settings;
    RunCommand(warpCli, L"settings", settings, 5000);
    std::string lower = ToLowerAscii(settings);

    std::string portMarker = "proxy port " + std::to_string(kWarpSocksPort);
    std::string warpProxyMarker = "warpproxy on port " + std::to_string(kWarpSocksPort);
    if (lower.find(warpProxyMarker) == std::string::npos) {
        if (lower.find(portMarker) == std::string::npos) {
            std::string tmp;
            RunCommand(warpCli, L"proxy port " + std::to_wstring(kWarpSocksPort), tmp, 5000);
        }
        if (lower.find("mode: proxy") == std::string::npos && lower.find("operation mode: proxy") == std::string::npos) {
            std::string tmp;
            RunCommand(warpCli, L"mode proxy", tmp, 5000);
        }
    }

    if (!IsWarpConnected(warpCli)) {
        std::string tmp;
        RunCommand(warpCli, L"connect", tmp, 5000);
        for (int i = 0; i < 14; ++i) {
            Sleep(900);
            if (IsWarpConnected(warpCli) && TestTcpConnect("127.0.0.1", kWarpSocksPort, 500)) {
                return true;
            }
        }
        std::string st;
        if (RunCommand(warpCli, L"status", st, 3000) && !st.empty()) {
            Log(L"[!] WARP status: " + ToWide(st));
        }
    }

    return IsWarpConnected(warpCli) && TestTcpConnect("127.0.0.1", kWarpSocksPort, 500);
}

bool OpenCodeEngine::TestTcpConnect(const char* host, uint16_t port, int timeoutMs) {
    SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (s == INVALID_SOCKET) return false;

    u_long nonBlocking = 1;
    ioctlsocket(s, FIONBIO, &nonBlocking);

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    inet_pton(AF_INET, host, &addr.sin_addr);

    connect(s, reinterpret_cast<sockaddr*>(&addr), sizeof(addr));

    fd_set writeSet;
    FD_ZERO(&writeSet);
    FD_SET(s, &writeSet);
    timeval tv{timeoutMs / 1000, (timeoutMs % 1000) * 1000};
    int sel = select(0, nullptr, &writeSet, nullptr, &tv);
    bool ok = false;
    if (sel > 0) {
        int err = 0;
        int len = sizeof(err);
        if (getsockopt(s, SOL_SOCKET, SO_ERROR, reinterpret_cast<char*>(&err), &len) == 0 && err == 0) {
            ok = true;
        }
    }
    closesocket(s);
    return ok;
}

SOCKET OpenCodeEngine::TcpConnectTo(const std::string& host, uint16_t port, int timeoutMs) {
    addrinfo hints{};
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    addrinfo* res = nullptr;
    std::string portStr = std::to_string(port);
    if (getaddrinfo(host.c_str(), portStr.c_str(), &hints, &res) != 0 || !res) {
        return INVALID_SOCKET;
    }

    SOCKET out = INVALID_SOCKET;
    DWORD tv = static_cast<DWORD>(timeoutMs > 0 ? timeoutMs : 5000);
    for (addrinfo* p = res; p != nullptr; p = p->ai_next) {
        SOCKET s = socket(p->ai_family, p->ai_socktype, p->ai_protocol);
        if (s == INVALID_SOCKET) continue;
        setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&tv), sizeof(tv));
        setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char*>(&tv), sizeof(tv));
        if (connect(s, p->ai_addr, static_cast<int>(p->ai_addrlen)) == 0) {
            out = s;
            break;
        }
        closesocket(s);
    }
    freeaddrinfo(res);
    return out;
}

SOCKET OpenCodeEngine::Socks5ConnectEx(const std::string& host, uint16_t port,
                                       const std::string& proxyHost, uint16_t proxyPort,
                                       const std::string& user, const std::string& pass,
                                       int timeoutMs) {
    if (host.empty() || proxyHost.empty() || proxyPort == 0) return INVALID_SOCKET;

    SOCKET s = TcpConnectTo(proxyHost, proxyPort, timeoutMs);
    if (s == INVALID_SOCKET) return INVALID_SOCKET;

    const bool useAuth = !user.empty();
    char greeting[4]{};
    int glen = 0;
    greeting[glen++] = 0x05;
    if (useAuth) {
        greeting[glen++] = 0x02; // NMETHODS
        greeting[glen++] = 0x00; // no auth
        greeting[glen++] = 0x02; // user/pass
    } else {
        greeting[glen++] = 0x01;
        greeting[glen++] = 0x00;
    }

    char resp[2]{};
    if (send(s, greeting, glen, 0) != glen ||
        recv(s, resp, 2, 0) != 2 || resp[0] != 0x05) {
        closesocket(s);
        return INVALID_SOCKET;
    }

    if (resp[1] == 0x02) {
        if (user.size() > 255 || pass.size() > 255) {
            closesocket(s);
            return INVALID_SOCKET;
        }
        std::vector<uint8_t> auth;
        auth.push_back(0x01);
        auth.push_back(static_cast<uint8_t>(user.size()));
        auth.insert(auth.end(), user.begin(), user.end());
        auth.push_back(static_cast<uint8_t>(pass.size()));
        auth.insert(auth.end(), pass.begin(), pass.end());
        if (send(s, reinterpret_cast<const char*>(auth.data()), static_cast<int>(auth.size()), 0) !=
            static_cast<int>(auth.size())) {
            closesocket(s);
            return INVALID_SOCKET;
        }
        char ar[2]{};
        if (recv(s, ar, 2, 0) != 2 || ar[1] != 0x00) {
            closesocket(s);
            return INVALID_SOCKET;
        }
    } else if (resp[1] != 0x00) {
        closesocket(s);
        return INVALID_SOCKET;
    }

    // Request: VER=5, CMD=CONNECT, RSV=0, ATYP domain or IPv6
    std::vector<uint8_t> req;
    req.push_back(0x05);
    req.push_back(0x01);
    req.push_back(0x00);
    if (host.find(':') != std::string::npos) {
        IN6_ADDR addr{};
        if (InetPtonA(AF_INET6, host.c_str(), &addr) != 1) {
            closesocket(s);
            return INVALID_SOCKET;
        }
        req.push_back(0x04);
        req.insert(req.end(), addr.u.Byte, addr.u.Byte + 16);
    } else {
        if (host.size() > 255) {
            closesocket(s);
            return INVALID_SOCKET;
        }
        req.push_back(0x03);
        req.push_back(static_cast<uint8_t>(host.size()));
        req.insert(req.end(), host.begin(), host.end());
    }
    req.push_back(static_cast<uint8_t>((port >> 8) & 0xFF));
    req.push_back(static_cast<uint8_t>(port & 0xFF));

    if (send(s, reinterpret_cast<const char*>(req.data()), static_cast<int>(req.size()), 0) !=
        static_cast<int>(req.size())) {
        closesocket(s);
        return INVALID_SOCKET;
    }

    uint8_t hdr[4]{};
    if (recv(s, reinterpret_cast<char*>(hdr), 4, 0) != 4 || hdr[1] != 0x00) {
        closesocket(s);
        return INVALID_SOCKET;
    }

    int remain = 0;
    if (hdr[3] == 0x01) {
        remain = 4 + 2;
    } else if (hdr[3] == 0x04) {
        remain = 16 + 2;
    } else if (hdr[3] == 0x03) {
        uint8_t dlen = 0;
        if (recv(s, reinterpret_cast<char*>(&dlen), 1, 0) != 1) {
            closesocket(s);
            return INVALID_SOCKET;
        }
        remain = dlen + 2;
    }
    if (remain > 0) {
        std::vector<char> discard(remain);
        int got = 0;
        while (got < remain) {
            int n = recv(s, discard.data() + got, remain - got, 0);
            if (n <= 0) {
                closesocket(s);
                return INVALID_SOCKET;
            }
            got += n;
        }
    }

    return s;
}

SOCKET OpenCodeEngine::HttpConnectEx(const std::string& host, uint16_t port,
                                     const std::string& proxyHost, uint16_t proxyPort,
                                     const std::string& user, const std::string& pass,
                                     int timeoutMs) {
    if (host.empty() || proxyHost.empty() || proxyPort == 0) return INVALID_SOCKET;

    SOCKET s = TcpConnectTo(proxyHost, proxyPort, timeoutMs);
    if (s == INVALID_SOCKET) return INVALID_SOCKET;

    std::string authority = host;
    if (host.find(':') != std::string::npos && host.front() != '[') {
        authority = "[" + host + "]";
    }
    authority += ":" + std::to_string(port);

    std::string req = "CONNECT " + authority + " HTTP/1.1\r\n";
    req += "Host: " + authority + "\r\n";
    req += "Proxy-Connection: Keep-Alive\r\n";
    req += "User-Agent: opencode-unlimited/2.1\r\n";
    if (!user.empty()) {
        req += "Proxy-Authorization: Basic " + Base64Encode(user + ":" + pass) + "\r\n";
    }
    req += "\r\n";

    if (send(s, req.data(), static_cast<int>(req.size()), 0) != static_cast<int>(req.size())) {
        closesocket(s);
        return INVALID_SOCKET;
    }

    std::string head;
    char buf[1024];
    while (head.find("\r\n\r\n") == std::string::npos && head.size() < 16384) {
        int n = recv(s, buf, sizeof(buf), 0);
        if (n <= 0) {
            closesocket(s);
            return INVALID_SOCKET;
        }
        head.append(buf, n);
    }

    if (head.rfind("HTTP/1.", 0) != 0) {
        closesocket(s);
        return INVALID_SOCKET;
    }
    size_t sp = head.find(' ');
    if (sp == std::string::npos) {
        closesocket(s);
        return INVALID_SOCKET;
    }
    int code = 0;
    try {
        code = std::stoi(head.substr(sp + 1, 3));
    } catch (...) {
        code = 0;
    }
    if (code != 200) {
        closesocket(s);
        return INVALID_SOCKET;
    }
    return s;
}

SOCKET OpenCodeEngine::ConnectViaProxy(const UpstreamConfig& cfg, const std::string& host,
                                       uint16_t port, int timeoutMs) {
    switch (cfg.kind) {
    case UpstreamKind::Socks5:
        return Socks5ConnectEx(host, port, cfg.host, cfg.port, cfg.user, cfg.pass, timeoutMs);
    case UpstreamKind::HttpConnect:
        return HttpConnectEx(host, port, cfg.host, cfg.port, cfg.user, cfg.pass, timeoutMs);
    case UpstreamKind::Warp:
        return Socks5ConnectEx(host, port, "127.0.0.1", kWarpSocksPort, "", "", timeoutMs);
    default:
        return INVALID_SOCKET;
    }
}

bool OpenCodeEngine::GetWarpIpv6Address(IN6_ADDR& outAddr) {
    ULONG bufLen = 16384;
    std::vector<uint8_t> buffer(bufLen);
    auto* addrs = reinterpret_cast<IP_ADAPTER_ADDRESSES*>(buffer.data());
    ULONG ret = GetAdaptersAddresses(AF_INET6, GAA_FLAG_INCLUDE_PREFIX, nullptr, addrs, &bufLen);
    if (ret == ERROR_BUFFER_OVERFLOW) {
        buffer.resize(bufLen);
        addrs = reinterpret_cast<IP_ADAPTER_ADDRESSES*>(buffer.data());
        ret = GetAdaptersAddresses(AF_INET6, GAA_FLAG_INCLUDE_PREFIX, nullptr, addrs, &bufLen);
    }
    if (ret != NO_ERROR) return false;

    for (auto* a = addrs; a != nullptr; a = a->Next) {
        if (!a->FriendlyName) continue;
        std::wstring friendly(a->FriendlyName);
        if (friendly.find(L"CloudflareWARP") == std::wstring::npos) continue;

        for (auto* u = a->FirstUnicastAddress; u != nullptr; u = u->Next) {
            if (!u->Address.lpSockaddr || u->Address.lpSockaddr->sa_family != AF_INET6) continue;
            auto* sin6 = reinterpret_cast<sockaddr_in6*>(u->Address.lpSockaddr);
            const auto& bytes = sin6->sin6_addr.u.Byte;
            // Skip link-local fe80::/10 and loopback ::1
            if (bytes[0] == 0xFE && (bytes[1] & 0xC0) == 0x80) continue;
            bool isLoopback = true;
            for (int i = 0; i < 15; ++i) {
                if (bytes[i] != 0) { isLoopback = false; break; }
            }
            if (isLoopback && bytes[15] == 1) continue;
            outAddr = sin6->sin6_addr;
            return true;
        }
    }
    return false;
}

bool OpenCodeEngine::IsOpenCodeHost(const std::string& host) {
    std::string h = ToLowerAscii(host);
    if (h.size() >= 2 && h.front() == '[' && h.back() == ']') {
        h = h.substr(1, h.size() - 2);
    }
    if (h == "opencode.ai" || h == "www.opencode.ai" || h == "api.opencode.ai" ||
        h == "opencode.com" || h == "www.opencode.com" || h == "api.opencode.com" ||
        h == "inference.opencode.ai") {
        return true;
    }
    auto endsWith = [&](const std::string& suffix) {
        return h.size() > suffix.size() && h.compare(h.size() - suffix.size(), suffix.size(), suffix) == 0;
    };
    return endsWith(".opencode.ai") || endsWith(".opencode.com");
}

SOCKET OpenCodeEngine::ConnectUpstream(const std::string& host, uint16_t port, bool allowDirect, bool* viaUpstream) {
    if (viaUpstream) *viaUpstream = false;

    UpstreamConfig cfg = ResolveUpstream(false);

    if (cfg.kind == UpstreamKind::Direct) {
        return TcpConnectTo(host, port, 15000); // explicit user choice
    }

    if (cfg.kind == UpstreamKind::Socks5 || cfg.kind == UpstreamKind::HttpConnect) {
        SOCKET s = ConnectViaProxy(cfg, host, port, 12000);
        if (s != INVALID_SOCKET) {
            if (viaUpstream) *viaUpstream = true;
            return s;
        }
        return INVALID_SOCKET; // explicit upstream failing must not silently go direct
    }

    // WARP path: SOCKS5 first, then bound-IPv6 fallback through the WARP adapter.
    SOCKET s = ConnectViaProxy(UpstreamConfig{UpstreamKind::Warp, "127.0.0.1", kWarpSocksPort, {}, {}, false}, host, port, 10000);
    if (s != INVALID_SOCKET) {
        if (viaUpstream) *viaUpstream = true;
        return s;
    }

    IN6_ADDR warpV6{};
    if (GetWarpIpv6Address(warpV6)) {
        std::string cleanHost = host;
        if (cleanHost.size() >= 2 && cleanHost.front() == '[' && cleanHost.back() == ']') {
            cleanHost = cleanHost.substr(1, cleanHost.size() - 2);
        }
        addrinfo hints{};
        hints.ai_family = AF_INET6;
        hints.ai_socktype = SOCK_STREAM;
        addrinfo* res = nullptr;
        std::string portStr = std::to_string(port);
        if (getaddrinfo(cleanHost.c_str(), portStr.c_str(), &hints, &res) == 0 && res) {
            SOCKET v6 = socket(AF_INET6, SOCK_STREAM, IPPROTO_TCP);
            if (v6 != INVALID_SOCKET) {
                DWORD tv = 10000;
                setsockopt(v6, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&tv), sizeof(tv));
                setsockopt(v6, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char*>(&tv), sizeof(tv));
                sockaddr_in6 bindAddr{};
                bindAddr.sin6_family = AF_INET6;
                bindAddr.sin6_addr = warpV6;
                if (bind(v6, reinterpret_cast<sockaddr*>(&bindAddr), sizeof(bindAddr)) == 0 &&
                    connect(v6, res->ai_addr, static_cast<int>(res->ai_addrlen)) == 0) {
                    freeaddrinfo(res);
                    if (viaUpstream) *viaUpstream = true;
                    return v6;
                }
                closesocket(v6);
            }
            freeaddrinfo(res);
        }
    }

    if (allowDirect && !IsOpenCodeHost(host)) {
        return TcpConnectTo(host, port, 15000);
    }
    return INVALID_SOCKET;
}

bool OpenCodeEngine::ProbeUpstream(const UpstreamConfig& cfg, std::string& egressIp, int timeoutMs) {
    egressIp.clear();
    if (cfg.kind == UpstreamKind::Auto || cfg.kind == UpstreamKind::Direct) return false;

    bool sawHttpResponse = false;
    for (const auto& ep : kEgressEndpoints) {
        SOCKET s = ConnectViaProxy(cfg, ep.host, 80, timeoutMs);
        if (s == INVALID_SOCKET) continue;

        DWORD tv = static_cast<DWORD>(timeoutMs);
        setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&tv), sizeof(tv));
        setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char*>(&tv), sizeof(tv));

        std::string req = std::string("GET ") + ep.path + " HTTP/1.1\r\n";
        req += std::string("Host: ") + ep.host + "\r\n";
        req += "User-Agent: opencode-unlimited/2.1\r\nAccept: */*\r\nConnection: close\r\n\r\n";

        std::string resp;
        if (send(s, req.data(), static_cast<int>(req.size()), 0) > 0) {
            char buf[2048];
            int n = 0;
            while (resp.size() < 65536 && (n = recv(s, buf, sizeof(buf), 0)) > 0) {
                resp.append(buf, n);
            }
        }
        closesocket(s);

        if (resp.rfind("HTTP/1.", 0) != 0) continue;
        sawHttpResponse = true;

        std::string ip = ExtractEgressIpFromHttp(resp);
        if (!ip.empty()) {
            egressIp = ip;
            return true;
        }
    }

    // Tunnel works (we got a real HTTP response) but no endpoint reported an IP.
    return sawHttpResponse;
}

std::string OpenCodeEngine::GetEgressIp(int timeoutMs) {
    UpstreamConfig cfg = ResolveUpstream(false);
    if (cfg.kind == UpstreamKind::Auto) return "N/A";

    std::string ip;
    if (!ProbeUpstream(cfg, ip, timeoutMs)) return "N/A";
    return ip.empty() ? "Unknown" : ip;
}

std::wstring OpenCodeEngine::UpstreamConfigPath() {
    std::wstring appdata = GetEnvVarW(L"APPDATA");
    if (appdata.empty()) return {};
    return (fs::path(appdata) / L"opencode_unlimited" / L"upstream.txt").wstring();
}

UpstreamConfig OpenCodeEngine::LoadConfiguredUpstream() {
    UpstreamConfig cfg;
    cfg.kind = UpstreamKind::Auto;
    std::wstring path = UpstreamConfigPath();
    if (path.empty() || !FileExists(path)) return cfg;

    std::string raw = TrimAscii(ReadWholeFile(path));
    if (raw.empty()) return cfg;
    UpstreamConfig parsed;
    if (UpstreamConfig::Parse(ToWide(raw), parsed)) {
        return parsed;
    }
    return cfg;
}

void OpenCodeEngine::SaveConfiguredUpstream(const UpstreamConfig& cfg) {
    std::wstring path = UpstreamConfigPath();
    if (path.empty()) return;
    std::error_code ec;
    fs::create_directories(fs::path(path).parent_path(), ec);
    WriteWholeFile(path, cfg.ToSpec() + "\n");
}

UpstreamConfig OpenCodeEngine::SystemProxyUpstream() {
    UpstreamConfig none;
    none.kind = UpstreamKind::Auto;

    HKEY key = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER,
                      L"Software\\Microsoft\\Windows\\CurrentVersion\\Internet Settings",
                      0, KEY_READ, &key) != ERROR_SUCCESS) {
        return none;
    }

    DWORD enable = 0;
    DWORD size = sizeof(enable);
    DWORD type = 0;
    RegQueryValueExW(key, L"ProxyEnable", nullptr, &type, reinterpret_cast<LPBYTE>(&enable), &size);

    wchar_t buf[1024]{};
    DWORD bufSize = sizeof(buf);
    type = 0;
    RegQueryValueExW(key, L"ProxyServer", nullptr, &type, reinterpret_cast<LPBYTE>(buf), &bufSize);
    RegCloseKey(key);

    if (!enable) return none;

    std::string spec = TrimAscii(ToUtf8(buf));
    if (spec.empty()) return none;

    // ProxyServer may be "host:port" or "http=host:port;https=host:port;socks=host:port"
    bool socksScheme = false;
    if (spec.find('=') != std::string::npos) {
        std::string chosen;
        std::istringstream iss(spec);
        std::string token;
        while (std::getline(iss, token, ';')) {
            std::string t = TrimAscii(token);
            size_t eq = t.find('=');
            if (eq == std::string::npos) continue;
            std::string scheme = ToLowerAscii(t.substr(0, eq));
            if (chosen.empty()) chosen = t.substr(eq + 1);
            if (scheme.rfind("socks", 0) == 0) {
                chosen = t.substr(eq + 1);
                socksScheme = true;
                break;
            }
        }
        spec = TrimAscii(chosen);
    }
    if (spec.empty()) return none;

    UpstreamConfig cfg;
    if (!UpstreamConfig::Parse(ToWide(spec), cfg)) return none;
    if (cfg.kind == UpstreamKind::Warp) return none;
    if (socksScheme) cfg.kind = UpstreamKind::Socks5;
    if (cfg.kind == UpstreamKind::Auto || cfg.kind == UpstreamKind::Direct) return none;
    return cfg;
}

UpstreamConfig OpenCodeEngine::AutoDetectUpstream(bool verbose) {
    std::string ip;

    UpstreamConfig warp;
    warp.kind = UpstreamKind::Warp;
    warp.host = "127.0.0.1";
    warp.port = kWarpSocksPort;
    if (TestTcpConnect("127.0.0.1", kWarpSocksPort, 400) && ProbeUpstream(warp, ip, 6000)) {
        if (verbose) Log(L"[+] WARP responds on :40000 (egress " + ToWide(ip) + L").");
        return warp;
    }
    if (verbose) Log(L"[!] WARP :40000 not usable (blocked, stopped, or not connected).");

    UpstreamConfig sys = SystemProxyUpstream();
    if (sys.kind != UpstreamKind::Auto) {
        ip.clear();
        if (ProbeUpstream(sys, ip, 6000)) {
            sys.autoDetected = true;
            if (verbose) Log(L"[+] Windows system proxy works: " + sys.Describe() + L" (egress " + ToWide(ip) + L").");
            return sys;
        }
        if (verbose) Log(L"[!] System proxy " + sys.Describe() + L" did not answer.");
    }

    for (const auto& cand : kProbeCandidates) {
        UpstreamConfig cfg;
        cfg.kind = cand.kind;
        cfg.host = "127.0.0.1";
        cfg.port = cand.port;
        cfg.autoDetected = true;
        ip.clear();
        if (ProbeUpstream(cfg, ip, 3500)) {
            if (verbose) Log(L"[+] Found local upstream: " + cfg.Describe() + L" (egress " + ToWide(ip) + L").");
            return cfg;
        }
    }

    if (verbose) Log(L"[-] No usable upstream on this machine.");
    return warp;
}

UpstreamConfig OpenCodeEngine::ResolveUpstream(bool forceReprobe) {
    {
        std::lock_guard<std::mutex> lock(upstreamMutex_);
        if (!forceReprobe && !upstreamDirty_.load() && resolvedUpstream_.kind != UpstreamKind::Auto) {
            return resolvedUpstream_;
        }
    }

    UpstreamConfig cfg = LoadConfiguredUpstream();
    UpstreamConfig resolved = cfg;
    if (cfg.kind == UpstreamKind::Auto) {
        resolved = AutoDetectUpstream(false);
    }

    {
        std::lock_guard<std::mutex> lock(upstreamMutex_);
        configuredUpstream_ = cfg;
        resolvedUpstream_ = resolved;
        upstreamDirty_.store(false);
    }
    return resolved;
}

void OpenCodeEngine::SetUpstream(const std::wstring& spec) {
    UpstreamConfig cfg;
    if (!UpstreamConfig::Parse(spec, cfg)) {
        Log(L"[-] Could not parse upstream: " + spec);
        Log(L"    Try: auto | warp | socks5://127.0.0.1:1080 | http://127.0.0.1:7890 | user:pass@127.0.0.1:1080");
        return;
    }
    SaveConfiguredUpstream(cfg);
    {
        std::lock_guard<std::mutex> lock(upstreamMutex_);
        configuredUpstream_ = cfg;
        resolvedUpstream_ = UpstreamConfig{};
        upstreamDirty_.store(true);
    }
    Log(L"[*] Upstream set to: " + cfg.Describe());
    NotifyStatus();
}

std::wstring OpenCodeEngine::GetUpstreamSpec() {
    UpstreamConfig cfg = LoadConfiguredUpstream();
    return ToWide(cfg.ToSpec());
}

std::wstring OpenCodeEngine::TestUpstream(const std::wstring& spec) {
    UpstreamConfig cfg;
    if (spec.empty()) {
        cfg = LoadConfiguredUpstream();
    } else if (!UpstreamConfig::Parse(spec, cfg)) {
        Log(L"[-] Could not parse upstream: " + spec);
        return L"invalid spec";
    }

    if (cfg.kind == UpstreamKind::Auto) {
        cfg = AutoDetectUpstream(true);
    }
    if (cfg.kind == UpstreamKind::Direct) {
        Log(L"[*] Direct mode selected; no upstream to test.");
        return L"direct";
    }

    std::string ip;
    if (ProbeUpstream(cfg, ip, 8000)) {
        std::wstring shown = ip.empty() ? std::wstring(L"unknown") : ToWide(ip);
        Log(L"[+] Upstream OK: " + cfg.Describe() + L" | Egress IP: " + shown);
        std::lock_guard<std::mutex> lock(upstreamMutex_);
        configuredUpstream_ = cfg;
        resolvedUpstream_ = cfg;
        upstreamDirty_.store(false);
        return L"OK " + shown;
    }

    Log(L"[-] Upstream FAILED: " + cfg.Describe() + L" (no route to the internet through it).");
    return L"failed";
}

std::wstring OpenCodeEngine::DetectUpstream() {
    Log(L"[*] Probing upstreams: WARP -> Windows system proxy -> local proxy ports...");
    UpstreamConfig best = AutoDetectUpstream(true);

    {
        std::lock_guard<std::mutex> lock(upstreamMutex_);
        resolvedUpstream_ = best;
        upstreamDirty_.store(false);
    }

    if (best.kind == UpstreamKind::Warp) {
        Log(L"[!] Nothing better than WARP found; leaving setting on auto.");
    } else {
        SaveConfiguredUpstream(best);
        {
            std::lock_guard<std::mutex> lock(upstreamMutex_);
            configuredUpstream_ = best;
        }
        Log(L"[+] Upstream set to: " + best.Describe());
    }
    NotifyStatus();
    return ToWide(best.ToSpec());
}


bool OpenCodeEngine::WireOpenCodeServiceJson() {
    std::wstring path = FindServiceJson();
    if (!path.empty()) {
        std::error_code ec;
        fs::create_directories(fs::path(path).parent_path(), ec);
        std::string content = ReadWholeFile(path);
        std::string proxyUrl = "http://127.0.0.1:" + std::to_string(kLocalProxyPort);
        UpsertJsonEnvKey(content, "HTTPS_PROXY", proxyUrl);
        UpsertJsonEnvKey(content, "HTTP_PROXY", proxyUrl);
        UpsertJsonEnvKey(content, "NO_PROXY", "127.0.0.1,localhost,::1");
        WriteWholeFile(path, content);
    }

    std::wstring cli = FindOpenCodeCli();
    if (!cli.empty()) {
        std::string out;
        std::wstring proxyUrlW = L"http://127.0.0.1:" + std::to_wstring(kLocalProxyPort);
        RunCommand(cli, L"service set env HTTPS_PROXY " + proxyUrlW, out, 4000);
        RunCommand(cli, L"service set env HTTP_PROXY " + proxyUrlW, out, 4000);
        RunCommand(cli, L"service set env NO_PROXY 127.0.0.1,localhost,::1", out, 4000);
        RunCommand(cli, L"service restart", out, 6000);
    }
    return !path.empty();
}

void OpenCodeEngine::UnwireOpenCodeServiceJson() {
    std::wstring path = FindServiceJson();
    if (!path.empty() && FileExists(path)) {
        std::string content = ReadWholeFile(path);
        StripJsonEnvKey(content, "HTTPS_PROXY");
        StripJsonEnvKey(content, "HTTP_PROXY");
        StripJsonEnvKey(content, "https_proxy");
        StripJsonEnvKey(content, "http_proxy");
        StripJsonEnvKey(content, "NO_PROXY");
        StripJsonEnvKey(content, "no_proxy");
        WriteWholeFile(path, content);
    }

    std::wstring cli = FindOpenCodeCli();
    if (!cli.empty()) {
        std::string out;
        for (const wchar_t* key : {L"HTTPS_PROXY", L"HTTP_PROXY", L"https_proxy", L"http_proxy", L"NO_PROXY", L"no_proxy"}) {
            RunCommand(cli, std::wstring(L"service unset env ") + key, out, 4000);
        }
        RunCommand(cli, L"service restart", out, 6000);
    }
}

int OpenCodeEngine::ClearLockout() {
    const auto& sq = WinSqlite3::Get();
    if (!sq.IsLoaded()) return 0;

    int totalCleared = 0;
    for (const auto& dbPath : FindDraftsSqliteCandidates()) {
        if (!FileExists(dbPath)) continue;
        sqlite3* db = nullptr;
        std::string utf8 = ToUtf8(dbPath);
        if (sq.open_v2(utf8.c_str(), &db, SQLITE_OPEN_READWRITE, nullptr) == SQLITE_OK && db) {
            sq.busy_timeout(db, 3000);
            const char* sql =
                "DELETE FROM state WHERE key IN ('free-limit', 'go-upsell') "
                "OR key LIKE '%free%limit%' OR key LIKE '%quota%exceeded%' OR key LIKE '%upsell%'";
            if (sq.exec(db, sql, nullptr, nullptr, nullptr) == SQLITE_OK) {
                totalCleared += sq.changes(db);
            }
            sq.close(db);
        } else if (db) {
            sq.close(db);
        }
    }
    return totalCleared;
}

std::string OpenCodeEngine::GetStuckSessionId(int lookbackSeconds) {
    const auto& sq = WinSqlite3::Get();
    if (!sq.IsLoaded()) return {};

    std::wstring dbPath = FindOpenCodeDb();
    if (dbPath.empty() || !FileExists(dbPath)) return {};

    sqlite3* db = nullptr;
    std::string utf8 = ToUtf8(dbPath);
    if (sq.open_v2(utf8.c_str(), &db, SQLITE_OPEN_READONLY, nullptr) != SQLITE_OK || !db) {
        if (db) sq.close(db);
        return {};
    }

    sq.busy_timeout(db, 2000);
    const char* sql =
        "SELECT m.session_id, m.data FROM session_message m JOIN ("
        "  SELECT session_id, MAX(seq) AS s FROM session_message WHERE session_id IN ("
        "    SELECT DISTINCT session_id FROM session_message WHERE type = 'idle' AND time_created >= ?"
        "  ) GROUP BY session_id"
        ") last ON m.session_id = last.session_id AND m.seq = last.s "
        "WHERE m.type = 'idle' AND m.time_created >= ? "
        "AND m.session_id NOT IN (SELECT id FROM session_v2 WHERE time_archived IS NOT NULL)";

    std::string result;
    sqlite3_stmt* stmt = nullptr;
    if (sq.prepare_v2(db, sql, -1, &stmt, nullptr) == SQLITE_OK && stmt) {
        FILETIME ft{};
        GetSystemTimeAsFileTime(&ft);
        ULARGE_INTEGER uli{};
        uli.LowPart = ft.dwLowDateTime;
        uli.HighPart = ft.dwHighDateTime;
        // Convert Windows FILETIME (100ns since 1601) to Unix ms
        int64_t nowMs = static_cast<int64_t>((uli.QuadPart - 116444736000000000ULL) / 10000ULL);
        double cutoff = static_cast<double>(nowMs - static_cast<int64_t>(lookbackSeconds) * 1000LL);
        sq.bind_double(stmt, 1, cutoff);
        sq.bind_double(stmt, 2, cutoff);

        while (sq.step(stmt) == SQLITE_ROW) {
            const unsigned char* sid = sq.column_text(stmt, 0);
            const unsigned char* data = sq.column_text(stmt, 1);
            if (sid && data) {
                std::string dataStr(reinterpret_cast<const char*>(data));
                if (dataStr.find("provider.free-limit") != std::string::npos) {
                    result = reinterpret_cast<const char*>(sid);
                    break;
                }
            }
        }
        sq.finalize(stmt);
    }
    sq.close(db);
    return result;
}

std::string OpenCodeEngine::GetLatestSessionId() {
    const auto& sq = WinSqlite3::Get();
    if (!sq.IsLoaded()) return {};

    std::wstring dbPath = FindOpenCodeDb();
    if (dbPath.empty() || !FileExists(dbPath)) return {};

    sqlite3* db = nullptr;
    std::string utf8 = ToUtf8(dbPath);
    if (sq.open_v2(utf8.c_str(), &db, SQLITE_OPEN_READONLY, nullptr) != SQLITE_OK || !db) {
        if (db) sq.close(db);
        return {};
    }

    sq.busy_timeout(db, 2000);
    const char* sql = "SELECT id FROM session_v2 WHERE time_archived IS NULL ORDER BY time_updated DESC LIMIT 1";
    std::string result;
    sqlite3_stmt* stmt = nullptr;
    if (sq.prepare_v2(db, sql, -1, &stmt, nullptr) == SQLITE_OK && stmt) {
        if (sq.step(stmt) == SQLITE_ROW) {
            const unsigned char* sid = sq.column_text(stmt, 0);
            if (sid) result = reinterpret_cast<const char*>(sid);
        }
        sq.finalize(stmt);
    }
    sq.close(db);
    return result;
}

bool OpenCodeEngine::DispatchContinue(const std::string& sessionHint) {
    std::wstring cli = FindOpenCodeCli();
    if (cli.empty()) return false;

    std::string sid = sessionHint;
    if (sid.empty()) sid = GetStuckSessionId(1800);
    if (sid.empty()) sid = GetLatestSessionId();
    if (sid.empty()) return false;

    std::string out;
    std::wstring args = L"run --session " + ToWide(sid) + L" continue";
    return RunCommand(cli, args, out, 8000);
}

bool OpenCodeEngine::StartProtection() {
    if (proxyActive_.load()) return true;

    UpstreamConfig cfg = ResolveUpstream(true);
    if (cfg.kind == UpstreamKind::Auto) {
        cfg = AutoDetectUpstream(true);
        std::lock_guard<std::mutex> lock(upstreamMutex_);
        resolvedUpstream_ = cfg;
    }

    if (cfg.kind == UpstreamKind::Warp) {
        std::wstring warpCli = FindWarpCli();
        if (warpCli.empty()) {
            Log(L"[-] No upstream available: Cloudflare WARP is not installed.");
            Log(L"    Install WARP, or point this at a local proxy (Click 'Detect' / set socks5://127.0.0.1:PORT).");
            return false;
        }
        Log(L"[*] Ensuring Cloudflare WARP isolated proxy mode...");
        if (!EnsureWarpProxyMode(warpCli)) {
            Log(L"[-] Could not connect WARP in proxy mode on this network.");
            Log(L"    WARP control/tunnel endpoints (162.159.198.2, engage.cloudflareclient.com) look blocked.");
            Log(L"    Set a local proxy instead: e.g. socks5://127.0.0.1:1080 or http://127.0.0.1:7890.");
            return false;
        }
    }

    if (cfg.kind == UpstreamKind::Direct) {
        Log(L"[!] Direct mode selected: traffic is NOT tunneled through any upstream.");
    } else {
        std::string egress;
        if (!ProbeUpstream(cfg, egress, 8000)) {
            Log(L"[-] Upstream " + cfg.Describe() + L" cannot reach the internet.");
            Log(L"    Fix it, then press Start Protection again (or press Detect).");
            return false;
        }
        Log(L"[+] Upstream: " + cfg.Describe() + L" | Egress IP: " +
            (egress.empty() ? std::wstring(L"unknown") : ToWide(egress)));
    }

    listenSock_ = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (listenSock_ == INVALID_SOCKET) {
        Log(L"[-] Failed to create proxy socket.");
        return false;
    }

    BOOL reuse = TRUE;
    setsockopt(listenSock_, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char*>(&reuse), sizeof(reuse));

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(kLocalProxyPort);
    inet_pton(AF_INET, "127.0.0.1", &addr.sin_addr);

    if (bind(listenSock_, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0 ||
        listen(listenSock_, SOMAXCONN) != 0) {
        Log(L"[-] Failed to bind local proxy on 127.0.0.1:41987 (port in use?).");
        closesocket(listenSock_);
        listenSock_ = INVALID_SOCKET;
        return false;
    }

    stopping_.store(false);
    proxyActive_.store(true);

    acceptThread_ = CreateThread(nullptr, 0, AcceptThreadProc, this, 0, nullptr);
    monitorThread_ = CreateThread(nullptr, 0, MonitorThreadProc, this, 0, nullptr);

    if (WireOpenCodeServiceJson()) {
        Log(L"[+] OpenCode service.json wired to 127.0.0.1:41987.");
    }

    int purged = ClearLockout();
    if (purged > 0) {
        Log(L"[*] Purged " + std::to_wstring(purged) + L" existing lockout rows.");
    }

    Log(L"[+] Protection ACTIVE. Ready for unlimited usage.");
    NotifyStatus();
    return true;
}

void OpenCodeEngine::StopProtection() {
    if (!proxyActive_.load() && listenSock_ == INVALID_SOCKET) return;

    stopping_.store(true);
    proxyActive_.store(false);

    if (listenSock_ != INVALID_SOCKET) {
        closesocket(listenSock_);
        listenSock_ = INVALID_SOCKET;
    }
    if (acceptThread_) {
        WaitForSingleObject(acceptThread_, 2000);
        CloseHandle(acceptThread_);
        acceptThread_ = nullptr;
    }
    if (monitorThread_) {
        WaitForSingleObject(monitorThread_, 3000);
        CloseHandle(monitorThread_);
        monitorThread_ = nullptr;
    }

    UnwireOpenCodeServiceJson();
    Log(L"[*] Protection stopped. OpenCode restored to direct connection.");
    NotifyStatus();
}

void OpenCodeEngine::SwitchFreshAddressAsync() {
    if (rotating_.load()) {
        Log(L"[*] Rotation already in progress...");
        return;
    }
    HANDLE h = CreateThread(nullptr, 0, RotateThreadProc, this, 0, nullptr);
    if (h) CloseHandle(h);
}

bool OpenCodeEngine::RotateWarp(std::string& oldIp, std::string& newIp) {
    std::wstring warpCli = FindWarpCli();
    if (warpCli.empty()) {
        Log(L"[-] warp-cli.exe not found.");
        return false;
    }
    if (!EnsureWarpProxyMode(warpCli)) return false;

    oldIp = GetEgressIp(5000);
    Log(L"[*] Rotating WARP keys & endpoint...");

    std::string tmp;
    RunCommand(warpCli, L"tunnel rotate-keys", tmp, 6000);
    RunCommand(warpCli, L"tunnel endpoint reset", tmp, 6000);
    RunCommand(warpCli, L"disconnect", tmp, 5000);
    Sleep(900);
    RunCommand(warpCli, L"connect", tmp, 5000);

    for (int i = 0; i < 12; ++i) {
        Sleep(1000);
        if (IsWarpConnected(warpCli) && TestTcpConnect("127.0.0.1", kWarpSocksPort, 500)) {
            break;
        }
    }

    newIp = GetEgressIp(5000);
    if (newIp == "Unknown" || newIp == oldIp) {
        Log(L"[*] Same/unknown IP, registering fresh WARP device...");
        RunCommand(warpCli, L"disconnect", tmp, 5000);
        RunCommand(warpCli, L"registration new", tmp, 8000);
        Sleep(900);
        RunCommand(warpCli, L"mode proxy", tmp, 5000);
        RunCommand(warpCli, L"proxy port " + std::to_wstring(kWarpSocksPort), tmp, 5000);
        RunCommand(warpCli, L"connect", tmp, 5000);

        for (int i = 0; i < 14; ++i) {
            Sleep(1000);
            if (IsWarpConnected(warpCli) && TestTcpConnect("127.0.0.1", kWarpSocksPort, 500)) {
                break;
            }
        }
        newIp = GetEgressIp(5000);
    }

    generation_.fetch_add(1);
    return newIp != "Unknown" && newIp != "N/A" && newIp != oldIp;
}

void OpenCodeEngine::PerformAddressSwitch() {
    bool expected = false;
    if (!rotating_.compare_exchange_strong(expected, true)) return;

    std::string oldIp, newIp;
    bool fresh = RotateUpstream(oldIp, newIp);
    Log(L"[*] Address switch: " + ToWide(oldIp) + L" -> " + ToWide(newIp) +
        (fresh ? L" (FRESH)" : L" (Exit unchanged)"));

    int purged = ClearLockout();
    Log(L"[*] Purged " + std::to_wstring(purged) + L" lockout entries from drafts.sqlite.");

    if (DispatchContinue("")) {
        Log(L"[+] Dispatched 'continue' to active OpenCode session.");
    } else {
        Log(L"[*] Ready \u2014 send your next message in OpenCode.");
    }

    rotating_.store(false);
    NotifyStatus();
}

bool OpenCodeEngine::RotateUpstream(std::string& oldIp, std::string& newIp) {
    UpstreamConfig cfg = ResolveUpstream(false);

    if (cfg.kind == UpstreamKind::Warp) {
        return RotateWarp(oldIp, newIp);
    }

    // Third-party upstream: we cannot rotate its exit node, but we can drop every
    // live tunneled connection so the next request leaves through a new session.
    oldIp = GetEgressIp(6000);
    Log(L"[*] Upstream is " + cfg.Describe() + L" \u2014 dropping all tunneled sessions...");

    generation_.fetch_add(1);   // RelaySockets loops break on generation change
    Sleep(900);

    std::string probe;
    if (!ProbeUpstream(cfg, probe, 8000)) {
        Log(L"[!] Upstream stopped answering after the session drop.");
        newIp = oldIp;
        return false;
    }

    newIp = probe;
    if (newIp.empty()) newIp = oldIp;
    if (newIp == oldIp) {
        Log(L"[!] Exit IP unchanged (" + ToWide(newIp) + L").");
        Log(L"    This proxy does not expose key/endpoint rotation.");
        Log(L"    Switch the exit node in your VPN client, then press Switch Fresh Address again.");
        return false;
    }
    Log(L"[+] Exit IP changed through upstream.");
    return true;
}

DWORD WINAPI OpenCodeEngine::AcceptThreadProc(LPVOID param) {
    static_cast<OpenCodeEngine*>(param)->AcceptLoop();
    return 0;
}

DWORD WINAPI OpenCodeEngine::ClientThreadProc(LPVOID param) {
    auto* arg = static_cast<ClientThreadArg*>(param);
    if (arg) {
        arg->engine->HandleProxyClient(arg->sock);
        delete arg;
    }
    return 0;
}

DWORD WINAPI OpenCodeEngine::MonitorThreadProc(LPVOID param) {
    static_cast<OpenCodeEngine*>(param)->MonitorLoop();
    return 0;
}

DWORD WINAPI OpenCodeEngine::RotateThreadProc(LPVOID param) {
    static_cast<OpenCodeEngine*>(param)->PerformAddressSwitch();
    return 0;
}

void OpenCodeEngine::AcceptLoop() {
    while (!stopping_.load()) {
        SOCKET client = accept(listenSock_, nullptr, nullptr);
        if (client == INVALID_SOCKET) {
            if (stopping_.load()) break;
            Sleep(50);
            continue;
        }
        auto* arg = new ClientThreadArg{this, client};
        HANDLE h = CreateThread(nullptr, 0, ClientThreadProc, arg, 0, nullptr);
        if (h) {
            CloseHandle(h);
        } else {
            closesocket(client);
            delete arg;
        }
    }
}

void OpenCodeEngine::HandleProxyClient(SOCKET clientSock) {
    char buf[4096]{};
    int n = recv(clientSock, buf, sizeof(buf) - 1, 0);
    if (n <= 0) {
        closesocket(clientSock);
        return;
    }

    std::string req(buf, n);
    size_t sp1 = req.find(' ');
    if (sp1 == std::string::npos) {
        closesocket(clientSock);
        return;
    }
    size_t sp2 = req.find(' ', sp1 + 1);
    if (sp2 == std::string::npos) {
        closesocket(clientSock);
        return;
    }

    std::string method = ToLowerAscii(req.substr(0, sp1));
    std::string target = req.substr(sp1 + 1, sp2 - sp1 - 1);

    if (method != "connect") {
        const char* err405 = "HTTP/1.1 405 Method Not Allowed\r\n\r\n";
        send(clientSock, err405, static_cast<int>(std::strlen(err405)), 0);
        closesocket(clientSock);
        return;
    }

    std::string host = target;
    uint16_t port = 443;
    size_t colon = target.rfind(':');
    if (colon != std::string::npos) {
        host = target.substr(0, colon);
        try {
            port = static_cast<uint16_t>(std::stoi(target.substr(colon + 1)));
        } catch (...) {
            port = 443;
        }
    }

    int64_t gen = generation_.load();
    bool viaUpstream = false;
    SOCKET upstream = ConnectUpstream(host, port, true, &viaUpstream);
    if (upstream == INVALID_SOCKET) {
        const char* err503 = "HTTP/1.1 503 Service Unavailable\r\nContent-Type: text/plain\r\n\r\nopencode-unlimited: upstream tunnel unavailable";
        send(clientSock, err503, static_cast<int>(std::strlen(err503)), 0);
        closesocket(clientSock);
        return;
    }

    const char* ok200 = "HTTP/1.1 200 Connection Established\r\n\r\n";
    send(clientSock, ok200, static_cast<int>(std::strlen(ok200)), 0);
    RelaySockets(clientSock, upstream, gen);
    closesocket(upstream);
    closesocket(clientSock);
}

void OpenCodeEngine::RelaySockets(SOCKET a, SOCKET b, int64_t generation) {
    u_long nb = 1;
    ioctlsocket(a, FIONBIO, &nb);
    ioctlsocket(b, FIONBIO, &nb);

    std::vector<char> buf(32768);
    auto sendAll = [](SOCKET dst, const char* data, int len) -> bool {
        int sent = 0;
        while (sent < len) {
            int r = send(dst, data + sent, len - sent, 0);
            if (r == SOCKET_ERROR) {
                if (WSAGetLastError() == WSAEWOULDBLOCK) {
                    Sleep(1);
                    continue;
                }
                return false;
            }
            sent += r;
        }
        return true;
    };

    while (!stopping_.load() && generation_.load() == generation) {
        fd_set readSet;
        FD_ZERO(&readSet);
        FD_SET(a, &readSet);
        FD_SET(b, &readSet);
        timeval tv{1, 0};
        int sel = select(0, &readSet, nullptr, nullptr, &tv);
        if (sel < 0) break;
        if (sel == 0) continue;

        if (FD_ISSET(a, &readSet)) {
            int n = recv(a, buf.data(), static_cast<int>(buf.size()), 0);
            if (n <= 0 || !sendAll(b, buf.data(), n)) break;
        }
        if (FD_ISSET(b, &readSet)) {
            int n = recv(b, buf.data(), static_cast<int>(buf.size()), 0);
            if (n <= 0 || !sendAll(a, buf.data(), n)) break;
        }
    }
}

void OpenCodeEngine::MonitorLoop() {
    std::wstring logPath = FindOpenCodeLog();
    uint64_t lastOffset = 0;
    std::error_code ec;
    if (!logPath.empty() && fs::exists(logPath, ec) && fs::is_regular_file(logPath, ec)) {
        lastOffset = fs::file_size(logPath, ec);
    }

    const char* patterns[] = {
        "quotaexceeded",
        "quota exceeded",
        "quota_exceeded",
        "free usage limit",
        "free usage exceeded",
        "rate limit exceeded",
        "provider.free-limit"
    };

    DWORD cooldownUntil = 0;
    while (!stopping_.load()) {
        Sleep(2000);
        if (stopping_.load()) break;
        if (!autoSwitch_.load() || rotating_.load() || GetTickCount() < cooldownUntil) {
            continue;
        }

        std::wstring reason;
        if (!logPath.empty() && fs::exists(logPath, ec) && fs::is_regular_file(logPath, ec)) {
            uint64_t curSize = fs::file_size(logPath, ec);
            if (!ec) {
                if (curSize > lastOffset) {
                    std::ifstream ifs(fs::path(logPath), std::ios::binary);
                    if (ifs) {
                        ifs.seekg(static_cast<std::streamoff>(lastOffset));
                        uint64_t toRead = std::min<uint64_t>(curSize - lastOffset, 1048576ULL);
                        std::string chunk(static_cast<size_t>(toRead), '\0');
                        ifs.read(chunk.data(), static_cast<std::streamsize>(toRead));
                        std::string lower = ToLowerAscii(std::move(chunk));
                        for (const char* pat : patterns) {
                            if (lower.find(pat) != std::string::npos) {
                                reason = L"Log pattern '" + ToWide(pat) + L"'";
                                break;
                            }
                        }
                    }
                    lastOffset = curSize;
                } else if (curSize < lastOffset) {
                    lastOffset = curSize;
                }
            }
        }

        if (reason.empty()) {
            std::string stuck = GetStuckSessionId(120);
            if (!stuck.empty()) {
                reason = L"Stuck session " + ToWide(stuck);
            }
        }

        if (!reason.empty()) {
            Log(L"[!] LIMIT DETECTED (" + reason + L") -> Auto-switching...");
            PerformAddressSwitch();
            cooldownUntil = GetTickCount() + 45000;
        }
    }
}

EngineStatus OpenCodeEngine::GetStatus() {
    EngineStatus st;
    st.warpCliPath = FindWarpCli();
    st.warpInstalled = !st.warpCliPath.empty();
    if (st.warpInstalled) {
        st.warpServiceRunning = IsWarpServiceRunning(st.warpCliPath);
        if (st.warpServiceRunning) {
            st.warpConnected = IsWarpConnected(st.warpCliPath);
        }
    }
    st.warpSocksActive = TestTcpConnect("127.0.0.1", kWarpSocksPort, 300);
    st.proxyActive = proxyActive_.load();
    st.autoSwitch = autoSwitch_.load();
    st.opencodeCliPath = FindOpenCodeCli();
    st.opencodeDbPath = FindOpenCodeDb();

    UpstreamConfig resolved = ResolveUpstream(false);
    st.upstreamResolved = (resolved.kind != UpstreamKind::Auto);
    st.upstreamLabel = st.upstreamResolved ? resolved.Describe() : std::wstring(L"Auto-detect");
    st.upstreamSpec = ToWide(resolved.ToSpec());

    if (st.upstreamResolved) {
        st.egressIp = ToWide(GetEgressIp(3000));
    }

    std::wstring sj = FindServiceJson();
    if (!sj.empty() && FileExists(sj)) {
        std::string content = ReadWholeFile(sj);
        st.serviceJsonWired = (content.find(std::to_string(kLocalProxyPort)) != std::string::npos);
    }
    return st;
}
