#ifndef UNICODE
#define UNICODE
#endif
#include <windows.h>
#include <aclapi.h>

#include <algorithm>
#include <cstdio>
#include <map>

#include "checks.h"

namespace checks {

static const uint64_t kMinute = 60ULL * 10000000ULL; // FILETIME units
static const wchar_t* kPrefetchKey = L"SYSTEM\\CurrentControlSet\\Control\\Session Manager\\Memory Management\\PrefetchParameters";

static std::wstring Up(std::wstring s) {
    if (!s.empty()) CharUpperBuffW(&s[0], (DWORD)s.size());
    return s;
}
static uint64_t Ft(const FILETIME& f) { return (uint64_t(f.dwHighDateTime) << 32) | f.dwLowDateTime; }
static uint64_t Now() { FILETIME f; GetSystemTimeAsFileTime(&f); return Ft(f); }
static std::wstring Num(uint64_t v) { return std::to_wstring(v); }
static std::wstring YesNo(bool b) { return b ? L"yes" : L"no"; }

// ------------------------------------------------------------- registry ---
struct Key {
    bool exists = false, hasValue = false;
    DWORD value = 0;
    uint64_t lastWrite = 0;
};
static Key ReadKey(const wchar_t* path, const wchar_t* name) {
    Key k;
    HKEY h;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, path, 0, KEY_READ, &h) != ERROR_SUCCESS) return k;
    k.exists = true;
    DWORD type = 0, sz = sizeof k.value;
    k.hasValue = RegQueryValueExW(h, name, nullptr, &type, (BYTE*)&k.value, &sz) == ERROR_SUCCESS && type == REG_DWORD;
    FILETIME lw{};
    if (RegQueryInfoKeyW(h, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, &lw) == ERROR_SUCCESS) k.lastWrite = Ft(lw);
    RegCloseKey(h);
    return k;
}

// ------------------------------------------------------------- services ---
struct Svc {
    bool found = false;
    DWORD state = 0, start = 0, pid = 0;
};
static Svc QuerySvc(const wchar_t* name) {
    Svc r;
    SC_HANDLE scm = OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT);
    if (!scm) return r;
    if (SC_HANDLE s = OpenServiceW(scm, name, SERVICE_QUERY_STATUS | SERVICE_QUERY_CONFIG)) {
        r.found = true;
        SERVICE_STATUS_PROCESS ss{};
        DWORD need = 0;
        if (QueryServiceStatusEx(s, SC_STATUS_PROCESS_INFO, (BYTE*)&ss, sizeof ss, &need)) { r.state = ss.dwCurrentState; r.pid = ss.dwProcessId; }
        QueryServiceConfigW(s, nullptr, 0, &need);
        std::vector<BYTE> buf(need ? need : 1);
        if (need && QueryServiceConfigW(s, (QUERY_SERVICE_CONFIGW*)buf.data(), need, &need)) r.start = ((QUERY_SERVICE_CONFIGW*)buf.data())->dwStartType;
        CloseServiceHandle(s);
    }
    CloseServiceHandle(scm);
    return r;
}
static std::wstring StateName(DWORD s) {
    switch (s) {
        case SERVICE_RUNNING: return L"running";
        case SERVICE_STOPPED: return L"stopped";
        case SERVICE_PAUSED: return L"paused";
        case SERVICE_START_PENDING: return L"starting";
        case SERVICE_STOP_PENDING: return L"stopping";
        default: return L"unknown";
    }
}
static std::wstring StartName(DWORD s) {
    static const wchar_t* n[] = {L"boot", L"system", L"automatic", L"manual", L"disabled"};
    return s < 5 ? n[s] : L"unknown";
}

// ------------------------------------------------- processes and threads ---
// Layout of the kernel's process list (NtQuerySystemInformation class 5), as used on 64-bit Windows.
struct UStr { USHORT len, max; PWSTR buf; };
struct SysThread {
    LARGE_INTEGER kernelTime, userTime, createTime;
    ULONG waitTime;
    PVOID startAddress;
    HANDLE pid, tid;
    LONG priority, basePriority;
    ULONG contextSwitches, threadState, waitReason;
};
struct SysProc {
    ULONG next, threads;
    LARGE_INTEGER workingSetPrivate;
    ULONG hardFaults, threadsHigh;
    ULONGLONG cycleTime;
    LARGE_INTEGER createTime, userTime, kernelTime;
    UStr image;
    LONG basePriority;
    HANDLE pid, parentPid;
    ULONG handles, sessionId;
    ULONG_PTR key;
    SIZE_T peakVirtual, virtualSize;
    ULONG pageFaults;
    SIZE_T peakWorkingSet, workingSet, quotaPeakPaged, quotaPaged, quotaPeakNonPaged, quotaNonPaged, pagefile, peakPagefile, privatePages;
    LARGE_INTEGER readOps, writeOps, otherOps, readBytes, writeBytes, otherBytes;
};
static_assert(sizeof(void*) != 8 || (sizeof(SysProc) == 0x100 && sizeof(SysThread) == 0x50), "kernel process list layout");

struct Proc {
    DWORD pid, session;
    uint64_t created;
    std::wstring image;      // upper case file name
    int threads, suspended;
};
static std::vector<Proc> Processes() {
    typedef LONG(NTAPI * QueryFn)(ULONG, PVOID, ULONG, PULONG);
    auto query = (QueryFn)(void*)GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "NtQuerySystemInformation");
    std::vector<Proc> out;
    if (!query) return out;
    std::vector<BYTE> buf;
    ULONG need = 1 << 20;
    LONG st = -1;
    for (int tries = 0; tries < 8; tries++) {
        buf.resize(need + 65536);
        st = query(5, buf.data(), (ULONG)buf.size(), &need);
        if (st != (LONG)0xC0000004) break; // STATUS_INFO_LENGTH_MISMATCH: the list grew, try again
    }
    if (st != 0) return out;
    for (size_t off = 0;;) {
        const SysProc* p = (const SysProc*)(buf.data() + off);
        Proc r{(DWORD)(ULONG_PTR)p->pid, p->sessionId, (uint64_t)p->createTime.QuadPart, L"", (int)p->threads, 0};
        if (p->image.buf) r.image = Up(std::wstring(p->image.buf, p->image.len / 2));
        const SysThread* t = (const SysThread*)(p + 1);
        for (ULONG i = 0; i < p->threads; i++) r.suspended += t[i].threadState == 5 /* waiting */ && t[i].waitReason == 5 /* suspended */;
        out.push_back(r);
        if (!p->next) break;
        off += p->next;
    }
    return out;
}

// Full path of a running program, "" if it cannot be opened (protected system processes).
static std::wstring ProcessPath(DWORD pid) {
    HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!h) return L"";
    wchar_t b[MAX_PATH * 2];
    DWORD n = MAX_PATH * 2;
    std::wstring r = QueryFullProcessImageNameW(h, 0, b, &n) ? std::wstring(b, n) : L"";
    CloseHandle(h);
    return r;
}

// Second look, a moment later: threads that are only being created are suspended for an instant.
static bool StillSuspended(DWORD pid) {
    Sleep(300);
    for (auto& p : Processes()) if (p.pid == pid) return p.suspended > 0;
    return false;
}

// Windows install time (FILETIME), 0 if unknown.
static uint64_t InstallTime() {
    DWORD v = 0, sz = sizeof v;
    if (RegGetValueW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion", L"InstallDate", RRF_RT_REG_DWORD, nullptr, &v, &sz) != ERROR_SUCCESS) return 0;
    return (uint64_t(v) + 11644473600ULL) * 10000000ULL; // Unix seconds -> FILETIME
}

// ------------------------------------------------------------------ checks ---
std::vector<Result> Run(const std::wstring& folder, uint64_t boot, const std::vector<PfInfo>& files, std::wstring (*fmt)(uint64_t)) {
    std::vector<Result> out;
    auto add = [&](const wchar_t* name, State s, std::wstring result, std::wstring detail) { out.push_back({name, result, detail, s}); };
    // Windows writes some of these keys itself during startup, so only later changes count.
    // A later change on its own is only worth a look: Windows Update and resume from sleep or Fast Startup write these keys too.
    auto changedAfterBoot = [&](uint64_t t) { return t > boot + 5 * kMinute; };
    std::vector<Proc> procs = Processes();

    // 1. EnablePrefetcher
    {
        Key k = ReadKey(kPrefetchKey, L"EnablePrefetcher");
        static const wchar_t* names[] = {L"0 (Disabled)", L"1 (Apps)", L"2 (Boot only)", L"3 (Apps + Boot)"};
        std::wstring val = !k.hasValue ? L"missing" : k.value < 4 ? names[k.value] : Num(k.value);
        bool changed = k.exists && changedAfterBoot(k.lastWrite);
        std::wstring d = L"Prefetch setting:   " + val + L"\nLast changed:       " + fmt(k.lastWrite) + L"\nBoot time:          " + fmt(boot) +
                         L"\nChanged since boot: " + YesNo(changed) + L"\n\nWindows records program runs only when this is 1 or 3 (3 is the default).";
        if (!k.exists || !k.hasValue) add(L"Prefetch is on (EnablePrefetcher)", OK, L"OK (not set, Windows default)", d);
        else if (k.value != 1 && k.value != 3) add(L"Prefetch is on (EnablePrefetcher)", DETECTED, L"Turned off: " + val, d);
        else if (changed) add(L"Prefetch is on (EnablePrefetcher)", OK, L"OK (key written after boot)", d);
        else add(L"Prefetch is on (EnablePrefetcher)", OK, L"OK", d);
    }
    // 2. FileInfo driver (gives the prefetcher the file names it records)
    {
        Key k = ReadKey(L"SYSTEM\\CurrentControlSet\\Services\\FileInfo", L"Start");
        Svc s = QuerySvc(L"FileInfo");
        bool changed = k.exists && changedAfterBoot(k.lastWrite);
        std::wstring d = L"Start type:         " + (k.hasValue ? StartName(k.value) + L" (" + Num(k.value) + L")" : std::wstring(L"missing")) +
                         L"\nState:              " + (s.found ? StateName(s.state) : L"not found") + L"\nLast changed:       " + fmt(k.lastWrite) +
                         L"\nChanged since boot: " + YesNo(changed) + L"\n\nThe FileInfo driver must start at boot (0) and run, or no prefetch data is collected.";
        if (!k.hasValue || k.value != 0) add(L"FileInfo driver is on and not modified", DETECTED, L"Start type changed", d);
        else if (!s.found || s.state != SERVICE_RUNNING) add(L"FileInfo driver is on and not modified", DETECTED, L"Not running", d);
        else if (changed) add(L"FileInfo driver is on and not modified", OK, L"OK (key written after boot)", d);
        else add(L"FileInfo driver is on and not modified", OK, L"OK", d);
    }
    // 3-5. SysMain (the service that writes the .pf files)
    Svc sm = QuerySvc(L"SysMain");
    const Proc* host = nullptr;
    for (auto& p : procs) if (sm.pid && p.pid == sm.pid) host = &p;
    {
        Key k = ReadKey(L"SYSTEM\\CurrentControlSet\\Services\\SysMain", L"Start");
        bool changed = k.exists && changedAfterBoot(k.lastWrite);
        std::wstring d = L"State:              " + (sm.found ? StateName(sm.state) : L"not found") + L"\nStart type:         " + StartName(sm.start) +
                         L"\nProcess ID:         " + (sm.pid ? Num(sm.pid) : L"-") + L"\nSettings changed:   " + fmt(k.lastWrite) +
                         L"\nChanged since boot: " + YesNo(changed) + L"\n\nSysMain must be running and start automatically, or no .pf files are written.";
        if (!sm.found) add(L"SysMain service state", DETECTED, L"Service not found", d);
        else if (sm.state != SERVICE_RUNNING) add(L"SysMain service state", DETECTED, L"Not running (" + StateName(sm.state) + L")", d);
        else if (sm.start != SERVICE_AUTO_START) add(L"SysMain service state", DETECTED, L"Start type: " + StartName(sm.start), d);
        else if (changed) add(L"SysMain service state", OK, L"OK (settings written after boot)", d);
        else add(L"SysMain service state", OK, L"OK", d);
    }
    {
        std::wstring d = L"Process started:    " + (host ? fmt(host->created) : L"-") + L"\nBoot time:          " + fmt(boot);
        if (!host) add(L"SysMain start time (has not been restarted)", UNKNOWN, sm.state == SERVICE_RUNNING ? L"Could not read" : L"SysMain is not running", d);
        else {
            uint64_t after = host->created > boot ? (host->created - boot) / kMinute : 0;
            d += L"\nMinutes after boot: " + Num(after) + L"\n\nA restart of SysMain after boot can mean it was stopped for a while (runs in that time are not recorded).";
            d += L"\nWindows also restarts it after some updates or a crash, so check when it happened.";
            if (host->created > boot + 10 * kMinute) add(L"SysMain start time (has not been restarted)", OK, L"OK (restarted " + Num(after) + L" min after boot)", d);
            else add(L"SysMain start time (has not been restarted)", OK, L"OK", d);
        }
    }
    {
        std::wstring d = host ? L"Process ID:         " + Num(host->pid) + L"\nThreads:            " + Num(host->threads) + L"\nSuspended threads:  " + Num(host->suspended) +
                                    L"\n\nSuspending the SysMain threads freezes it without stopping the service, so nothing is recorded."
                              : std::wstring(L"SysMain is not running.");
        if (!host) add(L"SysMain suspended threads", UNKNOWN, sm.state == SERVICE_RUNNING ? L"Could not read" : L"SysMain is not running", d);
        else if (host->suspended && StillSuspended(host->pid)) add(L"SysMain suspended threads", DETECTED, Num(host->suspended) + L" of " + Num(host->threads) + L" threads suspended", d);
        else add(L"SysMain suspended threads", OK, L"OK", d);
    }
    // 6. SysMain service DLL
    {
        wchar_t raw[MAX_PATH] = L"", dll[MAX_PATH] = L"", sys[MAX_PATH] = L"";
        DWORD sz = sizeof raw;
        bool got = RegGetValueW(HKEY_LOCAL_MACHINE, L"SYSTEM\\CurrentControlSet\\Services\\SysMain\\Parameters", L"ServiceDll", RRF_RT_REG_SZ | RRF_RT_REG_EXPAND_SZ | RRF_NOEXPAND,
                                nullptr, raw, &sz) == ERROR_SUCCESS;
        ExpandEnvironmentStringsW(raw, dll, MAX_PATH);
        GetSystemDirectoryW(sys, MAX_PATH);
        std::wstring expected = std::wstring(sys) + L"\\sysmain.dll";
        std::wstring d = L"Service DLL:        " + std::wstring(got ? dll : L"missing") + L"\nExpected:           " + expected +
                         L"\n\nIf the service points to another DLL, SysMain is replaced by something else.";
        if (got && Up(dll) == Up(expected)) add(L"SysMain service DLL is the original", OK, L"OK", d);
        else add(L"SysMain service DLL is the original", DETECTED, got ? L"Points to another DLL" : L"Setting is missing", d);
    }
    // 7-8. the files themselves
    std::vector<std::wstring> readOnly;
    uint64_t oldest = 0;
    std::wstring oldestName;
    int fileCount = 0;
    {
        WIN32_FIND_DATAW fd;
        HANDLE h = FindFirstFileW((folder + L"\\*.pf").c_str(), &fd);
        if (h != INVALID_HANDLE_VALUE) {
            do {
                if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
                fileCount++;
                if (fd.dwFileAttributes & (FILE_ATTRIBUTE_READONLY | FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_SYSTEM)) {
                    std::wstring a = fd.dwFileAttributes & FILE_ATTRIBUTE_READONLY ? L"read-only" : L"";
                    if (fd.dwFileAttributes & FILE_ATTRIBUTE_HIDDEN) a += a.empty() ? L"hidden" : L", hidden";
                    if (fd.dwFileAttributes & FILE_ATTRIBUTE_SYSTEM) a += a.empty() ? L"system" : L", system";
                    readOnly.push_back(std::wstring(fd.cFileName) + L"   (" + a + L")");
                }
                uint64_t c = Ft(fd.ftCreationTime);
                if (!oldest || c < oldest) { oldest = c; oldestName = fd.cFileName; }
            } while (FindNextFileW(h, &fd));
            FindClose(h);
        }
        std::wstring d = L"A read-only, hidden or system prefetch file can no longer be updated by Windows, so later runs are not recorded.\n";
        for (size_t i = 0; i < readOnly.size() && i < 40; i++) d += L"\n" + readOnly[i];
        if (readOnly.size() > 40) d += L"\n... and " + Num(readOnly.size() - 40) + L" more";
        if (readOnly.empty()) add(L"Read-only prefetch files", OK, L"OK", d + L"\nNone found.");
        else add(L"Read-only prefetch files", DETECTED, Num(readOnly.size()) + L" file(s)", d);
    }
    {
        // Files Windows is writing right now can be locked; those are not counted (neither valid nor fake).
        std::vector<std::wstring> bad, unknown;
        for (auto& f : files) {
            if (f.fake == 2) unknown.push_back(f.fileName + L"   (" + f.content + L")");
            if (f.fake == 1) bad.push_back(f.fileName + L"   (not a real prefetch file: typed or echoed; " + f.content + L")");
            else if (f.valid && f.nameHash == 0) bad.push_back(f.fileName + L"   (hash in the name does not match the file: renamed or copied)");
            else if (f.valid && f.nameHash < 0) bad.push_back(f.fileName + L"   (name is not NAME-HASH.pf: renamed or copied)");
        }
        std::wstring d = L"Windows names every prefetch file PROGRAM-HASH.pf, with the same hash inside the file.\n";
        for (size_t i = 0; i < bad.size() && i < 40; i++) d += L"\n" + bad[i];
        if (bad.size() > 40) d += L"\n... and " + Num(bad.size() - 40) + L" more";
        if (!unknown.empty()) {
            d += L"\n\nNot counted - binary files in a format this program does not know:";
            for (size_t i = 0; i < unknown.size() && i < 20; i++) d += L"\n" + unknown[i];
        }
        if (bad.empty()) add(L"Duplicate prefetch entries (typed or echoed prefetch files)", OK, L"OK", d + (unknown.empty() ? L"\nNone found." : L""));
        else add(L"Duplicate prefetch entries (typed or echoed prefetch files)", DETECTED, Num(bad.size()) + L" problem(s)", d);
    }
    // 9. folder redirected
    {
        DWORD a = GetFileAttributesW(folder.c_str());
        std::wstring d = L"Folder:             " + folder + L"\n\nIf the Prefetch folder is a link to another place, Windows writes the files somewhere else.";
        if (a == INVALID_FILE_ATTRIBUTES) add(L"Prefetch folder is not redirected", DETECTED, L"Folder is missing", d);
        else if (a & FILE_ATTRIBUTE_REPARSE_POINT) add(L"Prefetch folder is not redirected", DETECTED, L"Folder is a link", d);
        else add(L"Prefetch folder is not redirected", OK, L"OK", d);
    }
    // 10. folder permissions
    {
        PACL dacl = nullptr;
        PSECURITY_DESCRIPTOR sd = nullptr;
        std::vector<std::wstring> denies;
        bool read = GetNamedSecurityInfoW(folder.c_str(), SE_FILE_OBJECT, DACL_SECURITY_INFORMATION, nullptr, nullptr, &dacl, nullptr, &sd) == ERROR_SUCCESS;
        if (read && dacl) {
            for (DWORD i = 0; i < dacl->AceCount; i++) {
                ACE_HEADER* ace = nullptr;
                if (!GetAce(dacl, i, (void**)&ace) || ace->AceType != ACCESS_DENIED_ACE_TYPE) continue;
                // only rules that stop creating or writing files matter (a rule that only blocks deleting does not)
                const ACCESS_MASK blocks = FILE_ADD_FILE | FILE_WRITE_DATA | FILE_APPEND_DATA | GENERIC_WRITE | GENERIC_ALL | MAXIMUM_ALLOWED;
                if (!(((ACCESS_DENIED_ACE*)ace)->Mask & blocks)) continue;
                PSID sid = &((ACCESS_DENIED_ACE*)ace)->SidStart;
                wchar_t name[256] = L"?", dom[256] = L"";
                DWORD n1 = 256, n2 = 256;
                SID_NAME_USE use;
                LookupAccountSidW(nullptr, sid, name, &n1, dom, &n2, &use);
                denies.push_back(std::wstring(dom[0] ? std::wstring(dom) + L"\\" : L"") + name);
            }
        }
        if (sd) LocalFree(sd);
        std::wstring d = L"A \"deny\" rule that blocks writing on the Prefetch folder stops Windows from creating or updating files in it.\n";
        for (auto& n : denies) d += L"\nDeny rule for: " + n;
        if (!read) add(L"Prefetch folder permissions", UNKNOWN, L"Could not read", d + L"\nRun as administrator to check.");
        else if (denies.empty()) add(L"Prefetch folder permissions", OK, L"OK", d + L"\nNo deny rules that block writing.");
        else add(L"Prefetch folder permissions", DETECTED, Num(denies.size()) + L" deny rule(s)", d);
    }
    // 11. folder emptied
    {
        uint64_t installed = InstallTime();
        bool fresh = installed && installed + 2 * 24 * 60 * kMinute > Now(); // installed in the last two days
        std::wstring d = L"Prefetch files:     " + Num(fileCount) + L"\nOldest file:        " + (oldest ? oldestName + L"  (" + fmt(oldest) + L")" : L"-") +
                         L"\nBoot time:          " + fmt(boot) + L"\nWindows installed:  " + (installed ? fmt(installed) : L"unknown") +
                         L"\n\nA normal Windows 10/11 computer keeps hundreds of prefetch files. Very few files, or only files newer than this boot, means the folder was probably emptied.";
        State st = fresh ? OK : DETECTED;
        if (fresh) d += L"\nWindows was installed in the last two days, so few files can be normal.";
        if (fileCount < 20) add(L"Prefetch folder was not emptied", st, L"Only " + Num(fileCount) + L" file(s)", d);
        else if (oldest > boot) add(L"Prefetch folder was not emptied", st, L"All files are newer than this boot", d);
        else add(L"Prefetch folder was not emptied", OK, L"OK", d);
    }
    // 12. running programs without a prefetch file
    {
        // Some Windows parts and installed programs never get their own file, so only programs that run from somewhere
        // else (Downloads, Desktop, AppData, Temp, other drives...) are checked; that is where cheats run from.
        std::vector<std::wstring> trusted;
        wchar_t b[MAX_PATH];
        if (GetWindowsDirectoryW(b, MAX_PATH)) trusted.push_back(Up(b) + L"\\");
        for (const wchar_t* v : {L"ProgramFiles", L"ProgramFiles(x86)", L"ProgramW6432"})
            if (GetEnvironmentVariableW(v, b, MAX_PATH)) trusted.push_back(Up(b) + L"\\");
        if (GetEnvironmentVariableW(L"ProgramData", b, MAX_PATH)) trusted.push_back(Up(b) + L"\\MICROSOFT\\");
        uint64_t now = Now();
        std::vector<std::wstring> names;
        for (auto& f : files) {
            if (f.valid) names.push_back(f.exeName);
            else if (!f.fake && f.fileName.size() > 12) names.push_back(Up(f.fileName.substr(0, f.fileName.size() - 12))); // NAME-XXXXXXXX.pf
        }
        // With Fast Startup, "shut down" does not restart Windows, so the sign-in can be days after boot.
        // A session starts when its first process starts.
        std::map<DWORD, uint64_t> sessionStart;
        for (auto& p : procs)
            if (p.session && p.created && (!sessionStart.count(p.session) || p.created < sessionStart[p.session])) sessionStart[p.session] = p.created;
        std::vector<std::wstring> missing;
        for (auto& p : procs) {
            // Windows writes a program's .pf file about 10 seconds after it starts, so give it two minutes. Programs started
            // in the first minutes after boot or sign-in go into the boot trace instead of their own file, so they are skipped.
            if (p.session == 0 || p.created + 2 * kMinute > now || p.created < boot + 10 * kMinute || p.created < sessionStart[p.session] + 10 * kMinute)
                continue;
            std::wstring path = ProcessPath(p.pid), up = Up(path);
            if (path.empty() || std::any_of(trusted.begin(), trusted.end(), [&](const std::wstring& t) { return up.compare(0, t.size(), t) == 0; })) continue;
            std::wstring key = p.image.substr(0, 29); // the name inside a .pf file is cut to 29 characters
            bool found = false;
            for (auto& n : names) if (n.compare(0, 29, key) == 0) { found = true; break; }
            if (!found) missing.push_back(path + L"   (PID " + Num(p.pid) + L", started " + fmt(p.created) + L")");
        }
        std::sort(missing.begin(), missing.end());
        missing.erase(std::unique(missing.begin(), missing.end()), missing.end());
        std::wstring d = L"Every program that runs gets a prefetch file. A running program without one may have had its file deleted.\n"
                         L"Checked: programs running from outside Windows, Program Files and ProgramData\\Microsoft, started more than\n"
                         L"10 minutes after boot or sign-in (earlier ones go into the boot trace).\n";
        for (auto& kv : sessionStart) d += L"Session " + Num(kv.first) + L" started:  " + fmt(kv.second) + L"\n";
        for (size_t i = 0; i < missing.size() && i < 40; i++) d += L"\n" + missing[i];
        if (missing.size() > 40) d += L"\n... and " + Num(missing.size() - 40) + L" more";
        if (procs.empty()) add(L"Running programs have a prefetch file", UNKNOWN, L"Could not read", d);
        else if (missing.empty()) add(L"Running programs have a prefetch file", OK, L"OK", d + L"\nAll checked programs have one.");
        else add(L"Running programs have a prefetch file", DETECTED, Num(missing.size()) + L" without a file", d);
    }
    return out;
}

} // namespace checks
