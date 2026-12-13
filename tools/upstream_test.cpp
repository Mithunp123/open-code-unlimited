// Console harness: drives OpenCodeEngine's upstream API without the GUI,
// without touching the real OpenCode config, and without purging lockouts.
//
//   upstream_test detect
//   upstream_test test <spec>
//   upstream_test set  <spec>

#include "../src/engine.hpp"

#include <cstdio>
#include <cstdlib>
#include <string>

namespace {

std::string Narrow(const std::wstring& w) {
    if (w.empty()) return {};
    int len = WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()),
                                  nullptr, 0, nullptr, nullptr);
    if (len <= 0) return {};
    std::string out(static_cast<size_t>(len), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()),
                        out.data(), len, nullptr, nullptr);
    return out;
}

std::wstring Widen(const char* s) {
    if (!s || !*s) return {};
    int len = MultiByteToWideChar(CP_UTF8, 0, s, -1, nullptr, 0);
    if (len <= 0) return {};
    std::wstring out(static_cast<size_t>(len), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s, -1, out.data(), len);
    out.resize(static_cast<size_t>(len - 1));
    return out;
}

} // namespace

int main(int argc, char** argv) {
    // Keep the harness from writing into the real %APPDATA% config.
    char tmpAppData[MAX_PATH]{};
    if (GetEnvironmentVariableA("UPSTREAM_TEST_APPDATA", tmpAppData, MAX_PATH) > 0) {
        std::string assignment = std::string("APPDATA=") + tmpAppData;
        _putenv(assignment.c_str());
    }

    OpenCodeEngine engine;
    engine.SetLogCallback([](const std::wstring& line) {
        printf("  %s\n", Narrow(line).c_str());
        fflush(stdout);
    });

    std::string cmd = (argc > 1) ? argv[1] : "detect";

    if (cmd == "detect") {
        printf("-> DetectUpstream()\n");
        std::wstring spec = engine.DetectUpstream();
        printf("<- spec: %s\n", Narrow(spec).c_str());
        return 0;
    }

    if (cmd == "test" || cmd == "set") {
        if (argc < 3) {
            printf("usage: %s %s <spec>\n", argv[0], cmd.c_str());
            return 2;
        }
        std::wstring spec = Widen(argv[2]);
        if (cmd == "set") {
            printf("-> SetUpstream(%s)\n", Narrow(spec).c_str());
            engine.SetUpstream(spec);
        }
        printf("-> TestUpstream(%s)\n", Narrow(spec).c_str());
        std::wstring result = engine.TestUpstream(spec);
        printf("<- result: %s\n", Narrow(result).c_str());
        return 0;
    }

    printf("unknown command: %s\n", cmd.c_str());
    return 2;
}
