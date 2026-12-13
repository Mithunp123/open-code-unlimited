#pragma once
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <cstdint>

struct sqlite3;
struct sqlite3_stmt;

constexpr int SQLITE_OK = 0;
constexpr int SQLITE_ROW = 100;
constexpr int SQLITE_DONE = 101;
constexpr int SQLITE_OPEN_READONLY = 0x00000001;
constexpr int SQLITE_OPEN_READWRITE = 0x00000002;

class WinSqlite3 {
public:
    using FnOpenV2 = int(__cdecl*)(const char*, sqlite3**, int, const char*);
    using FnClose = int(__cdecl*)(sqlite3*);
    using FnBusyTimeout = int(__cdecl*)(sqlite3*, int);
    using FnExec = int(__cdecl*)(sqlite3*, const char*, int (*)(void*, int, char**, char**), void*, char**);
    using FnChanges = int(__cdecl*)(sqlite3*);
    using FnPrepareV2 = int(__cdecl*)(sqlite3*, const char*, int, sqlite3_stmt**, const char**);
    using FnBindDouble = int(__cdecl*)(sqlite3_stmt*, int, double);
    using FnStep = int(__cdecl*)(sqlite3_stmt*);
    using FnColumnText = const unsigned char*(__cdecl*)(sqlite3_stmt*, int);
    using FnFinalize = int(__cdecl*)(sqlite3_stmt*);

    FnOpenV2 open_v2 = nullptr;
    FnClose close = nullptr;
    FnBusyTimeout busy_timeout = nullptr;
    FnExec exec = nullptr;
    FnChanges changes = nullptr;
    FnPrepareV2 prepare_v2 = nullptr;
    FnBindDouble bind_double = nullptr;
    FnStep step = nullptr;
    FnColumnText column_text = nullptr;
    FnFinalize finalize = nullptr;

    static const WinSqlite3& Get() {
        static WinSqlite3 instance;
        return instance;
    }

    bool IsLoaded() const { return loaded_; }

private:
    HMODULE mod_ = nullptr;
    bool loaded_ = false;

    WinSqlite3() {
        mod_ = LoadLibraryW(L"winsqlite3.dll");
        if (!mod_) return;
        open_v2 = reinterpret_cast<FnOpenV2>(GetProcAddress(mod_, "sqlite3_open_v2"));
        close = reinterpret_cast<FnClose>(GetProcAddress(mod_, "sqlite3_close"));
        busy_timeout = reinterpret_cast<FnBusyTimeout>(GetProcAddress(mod_, "sqlite3_busy_timeout"));
        exec = reinterpret_cast<FnExec>(GetProcAddress(mod_, "sqlite3_exec"));
        changes = reinterpret_cast<FnChanges>(GetProcAddress(mod_, "sqlite3_changes"));
        prepare_v2 = reinterpret_cast<FnPrepareV2>(GetProcAddress(mod_, "sqlite3_prepare_v2"));
        bind_double = reinterpret_cast<FnBindDouble>(GetProcAddress(mod_, "sqlite3_bind_double"));
        step = reinterpret_cast<FnStep>(GetProcAddress(mod_, "sqlite3_step"));
        column_text = reinterpret_cast<FnColumnText>(GetProcAddress(mod_, "sqlite3_column_text"));
        finalize = reinterpret_cast<FnFinalize>(GetProcAddress(mod_, "sqlite3_finalize"));
        loaded_ = open_v2 && close && busy_timeout && exec && changes &&
                  prepare_v2 && bind_double && step && column_text && finalize;
    }

    ~WinSqlite3() {
        if (mod_) FreeLibrary(mod_);
    }
};
