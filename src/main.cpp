// PrefetchParser - Windows GUI. Everything is drawn with Direct2D in an immediate-mode style (no UI library).
#ifndef _CRT_SECURE_NO_WARNINGS
#define _CRT_SECURE_NO_WARNINGS
#endif
#ifndef UNICODE
#define UNICODE
#endif
#ifndef _UNICODE
#define _UNICODE
#endif
#include <windows.h>
#include <windowsx.h>
#include <commctrl.h>
#include <d2d1.h>
#include <dwrite.h>
#include <dwmapi.h>
#include <mscat.h>
#include <shellapi.h>
#include <softpub.h>
#include <wincodec.h>
#include <wintrust.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdarg>
#include <cwchar>
#include <map>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

#include "checks.h"
#include "prefetch.h"

static const wchar_t* kAppName = L"PrefetchParser";

// Row text colors (data side keeps COLORREF; the painter converts).
// One highlight color: red = the file is no longer on disk, or it is unsigned.
static const COLORREF kText = RGB(235, 237, 242), kRed = RGB(255, 100, 100);

// ------------------------------------------------------------------- ids ---
enum {
    ID_REFRESH = 100,
    ID_CM_COPY = 400, ID_CM_COPYPATH, ID_CM_COPYEXE, ID_CM_OPENPF, ID_CM_OPENEXE, ID_CM_PROPS, ID_CM_SELALL,
    ID_CM2_COPY = 500, ID_CM2_COPYPATH, ID_CM2_OPEN, ID_CM2_GOTO, ID_CM2_SELALL,
};
#define WM_APP_SIG (WM_APP + 1)
#define WM_APP_LIBSIG (WM_APP + 2)
enum { TIMER_TIP = 1, TIMER_ICONS };

// ----------------------------------------------------------------- state ---
struct Entry {
    std::wstring pfPath, pfName;
    uint64_t created = 0, modified = 0;
    bool ok = false;
    int fake = 0;                      // see checks::PfInfo::fake
    std::wstring content;              // size and first bytes of a fake file
    std::wstring error;
    pf::PrefetchFile p;
    std::wstring processPath;          // resolved to drive letter when possible
    std::vector<std::wstring> files;   // resolved
    std::vector<std::wstring> dirs;    // resolved, all volumes
    std::vector<std::wstring> volDrive; // drive per volume ("" if unknown)
    bool missing = false;
    bool changed = false;              // process file written after its last run
    int missingFiles = 0;              // loaded files that are no longer on disk
    uint64_t exeWrite = 0;             // last write time of the process file
    int sig = -1;                      // -1 pending, 0 unsigned, 1 signed, 2 n/a
    int nameHash = -1;                 // see pf::NameHashMatches
    std::wstring searchBlob;           // upper-case text used by the filter
};

static HWND g_wnd, g_edit1, g_edit2;
static std::vector<Entry> g_all;
static std::vector<int> g_view;            // indices into g_all, filtered + sorted
static std::vector<char> g_sel1;           // selection, by g_all index
static int g_sortCol = 1;
static bool g_sortAsc = false;
static int g_tab = 0;
// [0] hide Windows, [1] not on disk, [2] this session, [3] unsigned, [5] modified: upper list
// [4] only missing, [6] modified: lower list
// [7] on disk, [8] unsigned: lower list
static bool g_filter[9];
static int g_count[9];
static bool IsLowerFilter(int i) { return i == 4 || i >= 6; }
static std::wstring g_folder;               // this computer's Prefetch folder
static std::vector<checks::Result> g_checks; // bypass checks, run with every load
static int g_checkSel = 0, g_detected = 0;
static float g_detailScroll = 0;
static uint64_t g_bootTime = 0;
static std::wstring g_lastLoad, g_status;
static std::map<std::wstring, int> g_sigCache; // upper path -> signature result, main thread only

struct LowerRow { std::vector<std::wstring> cells; COLORREF color; std::wstring path; int entry = -1; bool gone = false, modified = false, onDisk = false, unsignedFile = false; };
static std::vector<LowerRow> g_lower;
static std::vector<char> g_sel2;
static int g_lowerEntry = -1;

static std::thread g_sigThread, g_libThread;
static std::atomic<bool> g_sigCancel{false}, g_libCancel{false}, g_libRunning{false};
static int g_libFor = -1; // entry whose loaded files the library thread is checking
static std::atomic<int> g_gen{0};

// --------------------------------------------------------------- helpers ---
static std::wstring W(const std::string& s) {
    if (s.empty()) return L"";
    int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0);
    std::wstring w(n, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), &w[0], n);
    return w;
}
static std::string U(const std::wstring& w) {
    if (w.empty()) return "";
    int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), nullptr, 0, nullptr, nullptr);
    std::string s(n, '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), &s[0], n, nullptr, nullptr);
    return s;
}
static std::wstring Upper(std::wstring s) {
    if (!s.empty()) CharUpperBuffW(&s[0], (DWORD)s.size());
    return s;
}
static uint64_t FtToU64(const FILETIME& f) { return (uint64_t(f.dwHighDateTime) << 32) | f.dwLowDateTime; }
static std::wstring Fmt(const wchar_t* fmt, ...) {
    wchar_t b[512];
    va_list a;
    va_start(a, fmt);
    _vsnwprintf(b, 511, fmt, a);
    va_end(a);
    b[511] = 0;
    return b;
}
static std::wstring FmtTime(uint64_t ft) {
    if (!ft) return L"";
    FILETIME f{DWORD(ft), DWORD(ft >> 32)};
    SYSTEMTIME st, lt;
    if (!FileTimeToSystemTime(&f, &st)) return L"";
    if (SystemTimeToTzSpecificLocalTime(nullptr, &st, &lt)) st = lt; // always the clock of this computer
    return Fmt(L"%04u-%02u-%02u %02u:%02u:%02u", st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond);
}
static uint64_t NowFt() { FILETIME f; GetSystemTimeAsFileTime(&f); return FtToU64(f); }
static std::wstring Ago(uint64_t ft) {
    if (!ft) return L"";
    uint64_t now = NowFt();
    if (ft > now) return L"in the future";
    uint64_t s = (now - ft) / 10000000ULL;
    if (s < 60) return Fmt(L"%llu s ago", s);
    if (s < 3600) return Fmt(L"%llu min ago", s / 60);
    if (s < 86400) return Fmt(L"%llu h %llu min ago", s / 3600, s / 60 % 60);
    return Fmt(L"%llu days ago", s / 86400);
}
static bool Exists(const std::wstring& p) { return !p.empty() && GetFileAttributesW(p.c_str()) != INVALID_FILE_ATTRIBUTES; }
static std::wstring WinDir() {
    wchar_t b[MAX_PATH];
    UINT n = GetWindowsDirectoryW(b, MAX_PATH);
    return n ? std::wstring(b, n) : L"C:\\Windows";
}
static std::wstring BaseNameW(const std::wstring& p) {
    size_t i = p.find_last_of(L"\\/");
    return i == std::wstring::npos ? p : p.substr(i + 1);
}

// ------------------------------------------------------------- drive map ---
static std::map<uint32_t, std::wstring> g_serialToDrive;
static std::vector<std::pair<std::wstring, std::wstring>> g_devToDrive; // "\DEVICE\HARDDISKVOLUME3" -> "C:"

static void BuildDriveMap() {
    g_serialToDrive.clear();
    g_devToDrive.clear();
    DWORD mask = GetLogicalDrives();
    for (int i = 0; i < 26; i++) {
        if (!(mask & (1u << i))) continue;
        wchar_t root[] = {wchar_t(L'A' + i), L':', L'\\', 0};
        wchar_t drv[] = {wchar_t(L'A' + i), L':', 0};
        DWORD serial = 0;
        if (GetVolumeInformationW(root, nullptr, 0, &serial, nullptr, nullptr, nullptr, 0)) g_serialToDrive.emplace(serial, drv);
        wchar_t dev[MAX_PATH];
        if (QueryDosDeviceW(drv, dev, MAX_PATH)) g_devToDrive.push_back({Upper(dev), drv});
    }
}

// ------------------------------------------------------------- signature ---
typedef BOOL(WINAPI* AcqCtx2Fn)(HCATADMIN*, const GUID*, PCWSTR, PCCERT_STRONG_SIGN_PARA, DWORD);
typedef BOOL(WINAPI* CalcHash2Fn)(HCATADMIN, HANDLE, DWORD*, BYTE*, DWORD);

static bool InCatalog(const std::wstring& path, const wchar_t* alg) {
    static HMODULE wt = LoadLibraryW(L"wintrust.dll");
    auto acq2 = (AcqCtx2Fn)(void*)GetProcAddress(wt, "CryptCATAdminAcquireContext2");
    auto calc2 = (CalcHash2Fn)(void*)GetProcAddress(wt, "CryptCATAdminCalcHashFromFileHandle2");
    HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    HCATADMIN ca = nullptr;
    bool found = false;
    BOOL got = alg && acq2 ? acq2(&ca, nullptr, alg, nullptr, 0) : CryptCATAdminAcquireContext(&ca, nullptr, 0);
    if (got) {
        DWORD sz = 0;
        if (alg && calc2) calc2(ca, h, &sz, nullptr, 0); else CryptCATAdminCalcHashFromFileHandle(h, &sz, nullptr, 0);
        std::vector<BYTE> hash(sz ? sz : 1);
        BOOL ok = alg && calc2 ? calc2(ca, h, &sz, hash.data(), 0) : CryptCATAdminCalcHashFromFileHandle(h, &sz, hash.data(), 0);
        if (ok && sz) {
            HCATINFO ci = CryptCATAdminEnumCatalogFromHash(ca, hash.data(), sz, 0, nullptr);
            if (ci) { found = true; CryptCATAdminReleaseCatalogContext(ca, ci, 0); }
        }
        CryptCATAdminReleaseContext(ca, 0);
    }
    CloseHandle(h);
    return found;
}

// 1 = signed (embedded or catalog), 0 = unsigned / invalid signature.
// shortcut: a catalog hit is trusted without re-verifying the catalog's own signature; upgrade with WTD_CHOICE_CATALOG if needed.
static int CheckSignature(const std::wstring& path) {
    WINTRUST_FILE_INFO fi{};
    fi.cbStruct = sizeof fi;
    fi.pcwszFilePath = path.c_str();
    WINTRUST_DATA wd{};
    wd.cbStruct = sizeof wd;
    wd.dwUIChoice = WTD_UI_NONE;
    wd.fdwRevocationChecks = WTD_REVOKE_NONE;
    wd.dwUnionChoice = WTD_CHOICE_FILE;
    wd.pFile = &fi;
    wd.dwStateAction = WTD_STATEACTION_VERIFY;
    wd.dwProvFlags = WTD_CACHE_ONLY_URL_RETRIEVAL;
    GUID act = WINTRUST_ACTION_GENERIC_VERIFY_V2;
    LONG r = WinVerifyTrust((HWND)INVALID_HANDLE_VALUE, &act, &wd);
    wd.dwStateAction = WTD_STATEACTION_CLOSE;
    WinVerifyTrust((HWND)INVALID_HANDLE_VALUE, &act, &wd);
    if (r == ERROR_SUCCESS) return 1;
    if (r != TRUST_E_NOSIGNATURE && r != TRUST_E_SUBJECT_FORM_UNKNOWN && r != TRUST_E_PROVIDER_UNKNOWN) return 0; // bad signature
    return (InCatalog(path, L"SHA256") || InCatalog(path, nullptr)) ? 1 : 0;
}

static void StopSigThread() {
    g_sigCancel = true;
    if (g_sigThread.joinable()) g_sigThread.join();
    g_sigCancel = false;
}

struct LibSig { std::wstring key; int result; };

static void StopLibThread() {
    g_libCancel = true;
    if (g_libThread.joinable()) g_libThread.join();
    g_libCancel = false;
}

// Checks the given paths (not cached yet) in the background; each result arrives as WM_APP_LIBSIG.
static void StartLibThread(std::vector<std::wstring> paths) {
    StopLibThread();
    if (paths.empty()) return;
    g_libRunning = true;
    g_libThread = std::thread([paths]() {
        CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        for (auto& p : paths) {
            if (g_libCancel) break;
            auto* r = new LibSig{Upper(p), CheckSignature(p)};
            if (!PostMessageW(g_wnd, WM_APP_LIBSIG, 0, (LPARAM)r)) delete r;
        }
        CoUninitialize();
        g_libRunning = false;
    });
}

static void StartSigThread() {
    StopSigThread();
    std::vector<std::pair<int, std::wstring>> work;
    for (int i = 0; i < (int)g_all.size(); i++) {
        Entry& e = g_all[i];
        if (!e.ok || e.missing) { e.sig = 2; continue; }
        auto it = g_sigCache.find(Upper(e.processPath));
        if (it != g_sigCache.end()) e.sig = it->second;
        else work.push_back({i, e.processPath});
    }
    int gen = ++g_gen;
    g_sigThread = std::thread([work, gen]() {
        CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        std::map<std::wstring, int> cache;
        for (auto& w : work) {
            if (g_sigCancel) break;
            std::wstring key = Upper(w.second);
            auto it = cache.find(key);
            int r = it != cache.end() ? it->second : (cache[key] = CheckSignature(w.second));
            PostMessageW(g_wnd, WM_APP_SIG, (WPARAM)w.first, MAKELPARAM(r, gen & 0x7FFF));
        }
        CoUninitialize();
    });
}

// ----------------------------------------------------------------- loading ---
static bool ReadAll(const std::wstring& path, std::vector<uint8_t>& out) {
    HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    LARGE_INTEGER sz{};
    bool ok = GetFileSizeEx(h, &sz) && sz.QuadPart < 64 * 1024 * 1024;
    if (ok) {
        out.resize((size_t)sz.QuadPart);
        DWORD rd = 0;
        ok = out.empty() || (ReadFile(h, out.data(), (DWORD)out.size(), &rd, nullptr) && rd == out.size());
    }
    CloseHandle(h);
    return ok;
}

// Last write time of a file (FILETIME), 0 if it does not exist.
static uint64_t LastWrite(const std::wstring& path) {
    WIN32_FILE_ATTRIBUTE_DATA fa;
    return GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &fa) ? FtToU64(fa.ftLastWriteTime) : 0;
}
// True when a file was written after the given run (10 s of slack for the time Windows records the run).
static bool WrittenAfter(uint64_t write, uint64_t run) { return write && run && write > run + 10ULL * 10000000ULL; }

static void LoadEntry(const std::wstring& path, Entry& e) {
    e.pfPath = path;
    e.pfName = BaseNameW(path);
    WIN32_FILE_ATTRIBUTE_DATA fa;
    if (GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &fa)) {
        e.created = FtToU64(fa.ftCreationTime);
        e.modified = FtToU64(fa.ftLastWriteTime);
    }
    std::vector<uint8_t> raw;
    if (!ReadAll(path, raw)) {
        e.error = GetLastError() == ERROR_SHARING_VIOLATION ? L"In use by Windows right now (press Refresh)" : L"Cannot read file (run as administrator)";
        e.searchBlob = Upper(e.pfName);
        return;
    }
    std::string err;
    if (raw.size() < 8 || (memcmp(raw.data(), "MAM", 3) != 0 && memcmp(raw.data() + 4, "SCCA", 4) != 0)) {
        // "type nul > x.pf" makes an empty file, "echo ... > x.pf" a text file; anything else is just an unknown format
        bool text = std::all_of(raw.begin(), raw.end(), [](uint8_t c) { return c == '\r' || c == '\n' || c == '\t' || (c >= 0x20 && c < 0x7F); });
        e.fake = text ? 1 : 2;
        e.content = Fmt(L"%llu bytes", (unsigned long long)raw.size());
        if (!raw.empty()) e.content += L", starts with";
        for (size_t i = 0; i < raw.size() && i < 8; i++) e.content += Fmt(L" %02X", raw[i]);
    }
    if (!pf::Parse(raw, e.p, err)) { e.error = L"Error: " + W(err); e.searchBlob = Upper(e.pfName); return; }
    e.ok = true;
    e.nameHash = pf::NameHashMatches(U(e.pfName), e.p.hash);

    // Map each volume prefix to a drive letter by serial or by device name.
    std::vector<std::pair<std::wstring, std::wstring>> pre;
    for (auto& v : e.p.volumes) {
        std::wstring dev = Upper(W(v.devicePath)), drv;
        auto it = g_serialToDrive.find(v.serial);
        if (it != g_serialToDrive.end()) drv = it->second;
        else for (auto& d : g_devToDrive) if (d.first == dev) drv = d.second;
        e.volDrive.push_back(drv);
        if (!drv.empty() && !dev.empty()) pre.push_back({dev, drv});
    }
    auto resolve = [&](const std::string& s) {
        std::wstring w = W(s), u = Upper(w);
        for (auto& pr : pre)
            if (u.compare(0, pr.first.size(), pr.first) == 0) return pr.second + w.substr(pr.first.size());
        return w;
    };
    std::wstring blob = Upper(e.pfName) + L"\n" + Upper(W(e.p.exeName)) + L"\n";
    for (auto& f : e.p.files) { e.files.push_back(resolve(f.name)); blob += Upper(e.files.back()) + L"\n"; }
    for (auto& v : e.p.volumes) for (auto& d : v.directories) e.dirs.push_back(resolve(d));
    e.processPath = e.p.processPath.empty() ? L"" : resolve(e.p.processPath);
    e.missing = !Exists(e.processPath);
    e.exeWrite = e.missing ? 0 : LastWrite(e.processPath);
    e.changed = WrittenAfter(e.exeWrite, e.p.runTimes.empty() ? 0 : e.p.runTimes[0]);
    e.searchBlob = blob;
}

static std::wstring DefaultFolder() { return WinDir() + L"\\Prefetch"; }

// ----------------------------------------------------------------- columns ---
static const wchar_t* kCols[] = {L"Process Name", L"Last Run", L"Process Path", L"On Disk", L"Signature", L"Missing Files", L"Runs", L"Files"};
static const int kColW[] = {230, 150, 480, 75, 90, 95, 60, 60};
static const int kColCount = 8;

static std::wstring SigText(const Entry& e) {
    switch (e.sig) {
        case -1: return L"Checking...";
        case 0: return L"Unsigned";
        case 1: return L"Signed";
        default: return L"-";
    }
}

static std::wstring Cell(const Entry& e, int c) {
    if (!e.ok) return c == 0 ? e.pfName : c == 2 ? e.error : L""; // unreadable file: show its name and the error
    switch (c) {
        case 0: return W(e.p.exeName);
        case 1: return FmtTime(e.p.runTimes.empty() ? 0 : e.p.runTimes[0]);
        case 2: return e.processPath.empty() ? L"(path not found)" : e.processPath;
        case 3: return e.missing ? L"No" : L"Yes";
        case 4: return SigText(e);
        case 5: return std::to_wstring(e.missingFiles);
        case 6: return std::to_wstring(e.p.runCount);
        case 7: return std::to_wstring(e.p.files.size());
    }
    return L"";
}

static bool NumericKey(const Entry& e, int c, uint64_t& k) {
    switch (c) {
        case 1: k = e.p.runTimes.empty() ? 0 : e.p.runTimes[0]; return true;
        case 5: k = e.missingFiles; return true;
        case 6: k = e.p.runCount; return true;
        case 7: k = e.p.files.size(); return true;
    }
    return false;
}

// ----------------------------------------------------------------- tables ---
struct Grid {
    std::vector<std::wstring> name;
    std::vector<float> w;          // column widths (DIP)
    float sx = 0, sy = 0;          // scroll
    D2D1_RECT_F head{}, body{}, vbar{}, hbar{};
    float cw = 0, ch = 0;          // content size
    bool nv = false, nh = false;   // scrollbars needed
    int focus = -1, anchor = -1;
    int flex = -1;                 // column that takes the free width
    float extra = 0;
};
static Grid g_g[2];
static float Wd(const Grid& g, int c) { return g.w[c] + (c == g.flex ? g.extra : 0); }                // 0 = upper (prefetch files), 1 = lower (details)
static std::vector<float> g_lowerW[4];

static int Rows(int g) { return g == 0 ? (int)g_view.size() : (int)g_lower.size(); }
static bool IsSel(int g, int k) {
    if (g == 0) return k >= 0 && k < (int)g_view.size() && g_sel1[g_view[k]];
    return k >= 0 && k < (int)g_sel2.size() && g_sel2[k];
}
static void SetSel(int g, int k, bool v) {
    if (g == 0) { if (k >= 0 && k < (int)g_view.size()) g_sel1[g_view[k]] = v; }
    else if (k >= 0 && k < (int)g_sel2.size()) g_sel2[k] = v;
}
static void ClearSel(int g) {
    if (g == 0) std::fill(g_sel1.begin(), g_sel1.end(), 0);
    else std::fill(g_sel2.begin(), g_sel2.end(), 0);
}

static const wchar_t* kFilterName[9] = {L"Hide Windows", L"Not on disk", L"This session", L"Unsigned", L"Only missing", L"Modified", L"Modified", L"On disk", L"Unsigned"};
static const wchar_t* kFilterTip[9] = {
    L"Hide programs that run from the Windows folder.",
    L"Only programs that are no longer on disk (deleted, moved,\nrenamed or on a drive that is not connected).",
    L"Only programs run since the computer last started.",
    L"Only programs without a valid digital signature.",
    L"Only show what is no longer on disk (deleted, moved or renamed).",
    L"Only programs whose file was changed after they last ran\n(the file may have been swapped after use).",
    L"Only files that were changed after this program last ran.",
    L"Only what is still on disk.",
    L"Only executables (.exe, .dll, .sys ...) without a valid digital signature."};

// ----------------------------------------------------------- view / filter ---
static std::wstring GetText(HWND h) {
    int n = GetWindowTextLengthW(h);
    std::wstring s(n, L'\0');
    if (n) GetWindowTextW(h, &s[0], n + 1);
    return s;
}

static void UpdateStatus();
static void BuildLower();
static void PlaceEdits();
static void Redraw() { InvalidateRect(g_wnd, nullptr, FALSE); }

static void ApplyView() {
    std::wstring q = Upper(GetText(g_edit1));
    std::wstring win = Upper(WinDir()) + L"\\";
    int focusEntry = g_g[0].focus >= 0 && g_g[0].focus < (int)g_view.size() ? g_view[g_g[0].focus] : -1;
    g_view.clear();
    for (int i = 0; i < (int)g_all.size(); i++) {
        const Entry& e = g_all[i];
        if (!q.empty() && e.searchBlob.find(q) == std::wstring::npos) continue;
        if (g_filter[0] && e.ok && Upper(e.processPath).compare(0, win.size(), win) == 0) continue;
        if (g_filter[1] && !(e.ok && e.missing)) continue;
        if (g_filter[2] && (e.p.runTimes.empty() || e.p.runTimes[0] < g_bootTime)) continue;
        if (g_filter[3] && e.sig != 0) continue;
        if (g_filter[5] && !(e.ok && e.changed)) continue;
        g_view.push_back(i);
    }
    int col = g_sortCol;
    bool asc = g_sortAsc;
    std::stable_sort(g_view.begin(), g_view.end(), [col, asc](int a, int b) {
        const Entry &x = g_all[a], &y = g_all[b];
        uint64_t kx, ky;
        int r;
        if (NumericKey(x, col, kx) && NumericKey(y, col, ky)) r = kx < ky ? -1 : kx > ky ? 1 : 0;
        else r = _wcsicmp(Cell(x, col).c_str(), Cell(y, col).c_str());
        return asc ? r < 0 : r > 0;
    });
    auto it = std::find(g_view.begin(), g_view.end(), focusEntry);
    g_g[0].focus = g_g[0].anchor = it == g_view.end() ? -1 : int(it - g_view.begin());
    BuildLower();
    UpdateStatus();
    Redraw();
}

static void RunChecks() {
    std::vector<checks::PfInfo> files;
    for (auto& e : g_all) files.push_back({e.pfName, Upper(W(e.p.exeName)), e.ok, e.fake, e.content, e.nameHash});
    g_checks = checks::Run(g_folder, g_bootTime, files, FmtTime);
    g_detected = 0;
    for (auto& c : g_checks) g_detected += c.state == checks::DETECTED;
    g_checkSel = std::min(g_checkSel, std::max(0, (int)g_checks.size() - 1));
}

static void LoadAll() {
    // keep selection and focus by file path across reloads
    std::vector<std::wstring> keep;
    for (size_t i = 0; i < g_all.size(); i++) if (g_sel1[i]) keep.push_back(g_all[i].pfPath);
    std::wstring focusPath = g_g[0].focus >= 0 && g_g[0].focus < (int)g_view.size() ? g_all[g_view[g_g[0].focus]].pfPath : L"";
    StopSigThread();
    g_libFor = -1; // entry numbers change with a reload
    SetCursor(LoadCursor(nullptr, IDC_WAIT));
    BuildDriveMap();
    g_all.clear();
    g_view.clear();
    g_g[0].focus = -1;
    std::vector<std::wstring> paths;
    if (g_folder.empty()) g_folder = DefaultFolder();
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW((g_folder + L"\\*.pf").c_str(), &fd);
    if (h != INVALID_HANDLE_VALUE) {
        do { if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) paths.push_back(g_folder + L"\\" + fd.cFileName); } while (FindNextFileW(h, &fd));
        FindClose(h);
    }
    g_all.resize(paths.size());
    g_sel1.assign(paths.size(), 0);
    std::unordered_map<std::wstring, bool> exists; // many programs load the same files; look each one up once
    for (size_t i = 0; i < paths.size(); i++) {
        LoadEntry(paths[i], g_all[i]);
        for (auto& f : g_all[i].files) {
            if (f.size() < 2 || f[1] != L':') continue; // on a drive that is not connected: unknown, not counted
            auto it = exists.find(f);
            if (it == exists.end()) it = exists.emplace(f, Exists(f)).first;
            g_all[i].missingFiles += !it->second;
        }
        if (std::find(keep.begin(), keep.end(), paths[i]) != keep.end()) g_sel1[i] = 1;
    }
    StartSigThread();
    RunChecks();
    SYSTEMTIME now;
    GetLocalTime(&now);
    g_lastLoad = Fmt(L"%02u:%02u:%02u", now.wHour, now.wMinute, now.wSecond);
    ApplyView();
    for (int k = 0; k < (int)g_view.size(); k++)
        if (g_all[g_view[k]].pfPath == focusPath) { g_g[0].focus = g_g[0].anchor = k; BuildLower(); break; }
    SetCursor(LoadCursor(nullptr, IDC_ARROW));
}

// ------------------------------------------------------------------ status ---
static bool IsElevated() {
    HANDLE t;
    TOKEN_ELEVATION el{};
    DWORD sz;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &t)) return false;
    BOOL ok = GetTokenInformation(t, TokenElevation, &el, sizeof el, &sz);
    CloseHandle(t);
    return ok && el.TokenIsElevated;
}

static std::wstring g_adminNote; // shown when not running as administrator
static void UpdateStatus() {
    int unsignedN = 0, missingN = 0, pending = 0, winN = 0, sessN = 0, modN = 0;
    std::wstring win = Upper(WinDir()) + L"\\";
    for (auto& e : g_all) {
        unsignedN += e.sig == 0;
        missingN += e.ok && e.missing;
        pending += e.sig == -1;
        winN += e.ok && Upper(e.processPath).compare(0, win.size(), win) == 0;
        sessN += !e.p.runTimes.empty() && e.p.runTimes[0] >= g_bootTime;
        modN += e.ok && e.changed;
    }
    g_count[0] = winN; g_count[1] = missingN; g_count[2] = sessN; g_count[3] = unsignedN; g_count[5] = modN;
    PlaceEdits(); // the counts change the width of the filter labels, and with it the search box
    int selN = 0;
    for (int i : g_view) selN += g_sel1[i];
    g_status = Fmt(L"Showing %d / %d", (int)g_view.size(), (int)g_all.size()) + (selN > 1 ? Fmt(L" (%d selected)", selN) : L"") +
               Fmt(L"   |   Not on disk: %d   |   Unsigned: %d%s   |   ", missingN, unsignedN, pending ? L" (checking)" : L"") +
               Fmt(L"Bypass checks: %d detected   |   ", g_detected) + g_folder + g_adminNote + L"   |   Refreshed: " + g_lastLoad;
}

// ------------------------------------------------------------------- lower ---
static void SetupLowerColumns() {
    static const std::vector<std::pair<std::wstring, float>> cols[4] = {
        {{L"File Name", 240}, {L"Full Path", 560}, {L"Index", 55}, {L"On Disk", 75}, {L"Signature", 90}},
        {{L"#", 45}, {L"Run Time", 170}, {L"When", 160}, {L"This Session", 90}},
        {{L"Type", 70}, {L"Path", 520}, {L"Serial", 100}, {L"Created", 160}, {L"Drive", 70}, {L"Status", 90}},
        {{L"Run Time", 160}, {L"When", 150}, {L"Process Name", 200}, {L"Process Path", 460}, {L"This Session", 90}, {L"Prefetch File", 260}}};
    Grid& g = g_g[1];
    g.name.clear();
    if (g_lowerW[g_tab].empty()) for (auto& c : cols[g_tab]) g_lowerW[g_tab].push_back(c.second);
    for (auto& c : cols[g_tab]) g.name.push_back(c.first);
    g.w = g_lowerW[g_tab];
    static const int flex[4] = {1, 2, 1, 3}; // the path column takes the free width
    g.flex = flex[g_tab];
}

// Files that can carry an Authenticode signature; data files (.pak, .json, fonts...) never do.
static bool IsExecutable(const std::wstring& path) {
    static const wchar_t* exts[] = {L".EXE", L".DLL", L".SYS", L".OCX", L".CPL", L".SCR", L".DRV", L".EFI", L".COM"};
    std::wstring u = Upper(path);
    for (auto x : exts) if (u.size() > wcslen(x) && u.compare(u.size() - wcslen(x), wcslen(x), x) == 0) return true;
    return false;
}

static void BuildLower() {
    int focus = g_g[0].focus;
    int entry = focus >= 0 && focus < (int)g_view.size() ? g_view[focus] : -1;
    if (entry != g_lowerEntry) { g_g[1].sy = 0; g_g[1].focus = g_g[1].anchor = -1; }
    g_lowerEntry = entry;
    g_lower.clear();
    if (g_tab < 3 && entry >= 0 && g_all[entry].ok) {
        const Entry& e = g_all[entry];
        if (g_tab == 0) {
            std::vector<std::wstring> check;
            for (size_t i = 0; i < e.files.size(); i++) {
                const std::wstring& path = e.files[i];
                bool resolved = path.size() > 1 && path[1] == L':';
                uint64_t write = resolved ? LastWrite(path) : 0;
                bool ex = write != 0;
                std::wstring sig = L"-";
                if (ex && IsExecutable(path)) {
                    auto it = g_sigCache.find(Upper(path));
                    if (it != g_sigCache.end()) sig = it->second ? L"Signed" : L"Unsigned";
                    else { sig = L"Checking..."; check.push_back(path); }
                }
                g_lower.push_back({{BaseNameW(path), path, std::to_wstring(i + 1), !resolved ? L"?" : ex ? L"Yes" : L"No", sig},
                                   (resolved && !ex) || sig == L"Unsigned" ? kRed : kText, path, -1, resolved && !ex,
                                   WrittenAfter(write, e.p.runTimes.empty() ? 0 : e.p.runTimes[0]), ex, sig == L"Unsigned"});
            }
            // typing in the search box or changing a filter rebuilds the list; keep the running check for the same program
            if (entry != g_libFor || !g_libRunning) { StartLibThread(check); g_libFor = entry; }
        } else if (g_tab == 1) {
            for (size_t i = 0; i < e.p.runTimes.size(); i++) {
                uint64_t t = e.p.runTimes[i];
                bool sess = t >= g_bootTime;
                g_lower.push_back({{std::to_wstring(i + 1), FmtTime(t), Ago(t), sess ? L"Yes" : L"No"}, kText, L""});
            }
        } else {
            for (size_t i = 0; i < e.p.volumes.size(); i++) {
                auto& v = e.p.volumes[i];
                g_lower.push_back({{L"Volume", W(v.devicePath), Fmt(L"%08X", v.serial), FmtTime(v.creationTime), e.volDrive[i],
                                    e.volDrive[i].empty() ? L"Not connected" : L"Connected"},
                                   kText, e.volDrive[i], -1, false, false, !e.volDrive[i].empty()});
            }
            for (auto& d : e.dirs) {
                bool resolved = d.size() > 1 && d[1] == L':';
                bool ex = resolved && Exists(d);
                g_lower.push_back({{L"Directory", d, L"", L"", L"", !resolved ? L"?" : ex ? L"On disk" : L"Not on disk"}, resolved && !ex ? kRed : kText, d, -1, resolved && !ex, false, ex});
            }
        }
    }
    if (g_tab == 3) {
        // Every run of every listed program, newest first: what ran and when, in one view.
        std::vector<std::pair<uint64_t, int>> runs;
        for (int i : g_view) for (auto t : g_all[i].p.runTimes) runs.push_back({t, i});
        std::stable_sort(runs.begin(), runs.end(), [](auto& a, auto& b) { return a.first > b.first; });
        for (auto& r : runs) {
            const Entry& e = g_all[r.second];
            bool sess = r.first >= g_bootTime;
            COLORREF col = e.missing || e.sig == 0 ? kRed : kText;
            LowerRow row{{FmtTime(r.first), Ago(r.first), W(e.p.exeName), e.processPath, sess ? L"Yes" : L"No", e.pfName}, col, e.processPath};
            row.entry = r.second;
            row.gone = e.missing;
            row.modified = e.changed;
            row.onDisk = !e.missing;
            row.unsignedFile = e.sig == 0;
            g_lower.push_back(std::move(row));
        }
    }
    g_count[4] = (int)std::count_if(g_lower.begin(), g_lower.end(), [](const LowerRow& r) { return r.gone; });
    g_count[6] = (int)std::count_if(g_lower.begin(), g_lower.end(), [](const LowerRow& r) { return r.modified; });
    g_count[7] = (int)std::count_if(g_lower.begin(), g_lower.end(), [](const LowerRow& r) { return r.onDisk; });
    g_count[8] = (int)std::count_if(g_lower.begin(), g_lower.end(), [](const LowerRow& r) { return r.unsignedFile; });
    if (g_filter[4] && g_tab != 1) // run times have nothing that can go missing
        g_lower.erase(std::remove_if(g_lower.begin(), g_lower.end(), [](const LowerRow& r) { return !r.gone; }), g_lower.end());
    if (g_filter[6] && (g_tab == 0 || g_tab == 3)) // only files and programs have a "changed after the run" time
        g_lower.erase(std::remove_if(g_lower.begin(), g_lower.end(), [](const LowerRow& r) { return !r.modified; }), g_lower.end());
    if (g_filter[7] && g_tab != 1)
        g_lower.erase(std::remove_if(g_lower.begin(), g_lower.end(), [](const LowerRow& r) { return !r.onDisk; }), g_lower.end());
    if (g_filter[8] && (g_tab == 0 || g_tab == 3)) // only files and programs have a signature
        g_lower.erase(std::remove_if(g_lower.begin(), g_lower.end(), [](const LowerRow& r) { return !r.unsignedFile; }), g_lower.end());
    std::wstring q = Upper(GetText(g_edit2));
    if (!q.empty()) {
        g_lower.erase(std::remove_if(g_lower.begin(), g_lower.end(), [&](const LowerRow& r) {
            for (auto& c : r.cells) if (Upper(c).find(q) != std::wstring::npos) return false;
            return true;
        }), g_lower.end());
    }
    g_sel2.assign(g_lower.size(), 0);
    if (g_g[1].focus >= (int)g_lower.size()) g_g[1].focus = g_g[1].anchor = -1;
    Redraw();
}

// --------------------------------------------------------------- clipboard ---
static void CopyText(const std::wstring& s) {
    if (s.empty() || !OpenClipboard(g_wnd)) return;
    EmptyClipboard();
    HGLOBAL g = GlobalAlloc(GMEM_MOVEABLE, (s.size() + 1) * sizeof(wchar_t));
    if (g) {
        void* mem = GlobalLock(g);
        if (mem) { memcpy(mem, s.c_str(), (s.size() + 1) * sizeof(wchar_t)); GlobalUnlock(g); }
        // the clipboard owns the memory only when SetClipboardData succeeds
        // cppcheck-suppress doubleFree
        if (!mem || !SetClipboardData(CF_UNICODETEXT, g)) GlobalFree(g);
    }
    CloseClipboard();
}

// Visible selected entries in view order; the focused row counts when nothing is selected.
static std::vector<int> SelectedEntries() {
    std::vector<int> r;
    for (int i : g_view) if (g_sel1[i]) r.push_back(i);
    if (r.empty() && g_g[0].focus >= 0 && g_g[0].focus < (int)g_view.size()) r.push_back(g_view[g_g[0].focus]);
    return r;
}

static void ShowInExplorer(const std::wstring& path) {
    if (path.empty()) return;
    std::wstring args = Exists(path) ? L"/select,\"" + path + L"\"" : L"\"" + path.substr(0, path.find_last_of(L'\\') + 1) + L"\"";
    ShellExecuteW(g_wnd, L"open", L"explorer.exe", args.c_str(), nullptr, SW_SHOWNORMAL);
}

static void OpenProps(int entry); // in-app windows, drawn by the UI below
static void OpenAbout();
static void ShowProps(const Entry& e) { OpenProps(int(&e - g_all.data())); }

static void OpenUrl(const std::wstring& url) { ShellExecuteW(g_wnd, L"open", url.c_str(), nullptr, nullptr, SW_SHOWNORMAL); }

// ------------------------------------------------------------ Direct2D core ---
static ID2D1Factory* g_d2d;
static IDWriteFactory* g_dw;
static IWICImagingFactory* g_wic;
static ID2D1HwndRenderTarget* g_rt;
static ID2D1SolidColorBrush* g_br;
static IDWriteTextFormat *g_fBase, *g_fTitle, *g_fSmall;
static float g_scale = 1;          // DPI scale; drawing is in DIPs, the mouse arrives in pixels
static HFONT g_editFont;
static HBRUSH g_editBrush;

template <class T> static void Release(T*& p) { if (p) { p->Release(); p = nullptr; } }

static D2D1_COLOR_F Rgb(float r, float g, float b, float a = 1) { return {r, g, b, a}; }
static D2D1_COLOR_F FromRef(COLORREF c) { return {GetRValue(c) / 255.f, GetGValue(c) / 255.f, GetBValue(c) / 255.f, 1}; }
static D2D1_COLOR_F Alpha(D2D1_COLOR_F c, float a) { c.a = a; return c; }

// Dark immediate-mode palette, accent = Q logo blue.
static const D2D1_COLOR_F
    C_WINDOW = Rgb(0.06f, 0.06f, 0.06f), C_ACC = Rgb(0.275f, 0.49f, 1.0f),
    C_FRAME = Rgb(0.114f, 0.184f, 0.287f), C_FRAME_HV = Rgb(0.16f, 0.27f, 0.46f), C_BTN = Rgb(0.275f, 0.49f, 1.0f, 0.40f),
    C_BTN_HV = Rgb(0.275f, 0.49f, 1.0f), C_BTN_ACT = Rgb(0.10f, 0.38f, 0.98f), C_HEADER = Rgb(0.275f, 0.49f, 1.0f, 0.31f),
    C_HEADER_HV = Rgb(0.275f, 0.49f, 1.0f, 0.55f), C_TAB = Rgb(0.15f, 0.16f, 0.19f), C_TAB_HV = Rgb(0.22f, 0.24f, 0.30f),
    C_TAB_ACT = Rgb(0.275f, 0.49f, 1.0f), C_TBL_HEAD = Rgb(0.19f, 0.19f, 0.20f), C_TBL_STRONG = Rgb(0.31f, 0.31f, 0.35f),
    C_TBL_LIGHT = Rgb(0.23f, 0.23f, 0.25f), C_ROW_ALT = Rgb(1, 1, 1, 0.04f), C_SEP = Rgb(0.43f, 0.43f, 0.50f, 0.50f),
    C_SEP_HV = Rgb(0.10f, 0.40f, 0.75f, 0.78f), C_SCROLL_BG = Rgb(0.02f, 0.02f, 0.02f, 0.53f), C_GRAB = Rgb(0.31f, 0.31f, 0.31f),
    C_GRAB_HV = Rgb(0.41f, 0.41f, 0.41f), C_GRAB_ACT = Rgb(0.51f, 0.51f, 0.51f), C_POPUP = Rgb(0.08f, 0.08f, 0.08f, 0.96f),
    C_BORDER = Rgb(0.43f, 0.43f, 0.50f, 0.50f), C_TEXT = Rgb(1, 1, 1), C_DIM = Rgb(0.50f, 0.50f, 0.50f);
static const COLORREF kEditBg = RGB(29, 47, 73); // C_FRAME as a GDI color for the native edit boxes

static IDWriteTextFormat* MakeFormat(DWRITE_FONT_WEIGHT weight, float size) {
    IDWriteTextFormat* f = nullptr;
    g_dw->CreateTextFormat(L"Segoe UI", nullptr, weight, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, size, L"tr-tr", &f);
    if (!f) return nullptr;
    f->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
    f->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    IDWriteInlineObject* dots = nullptr; // text that does not fit ends with "..."
    g_dw->CreateEllipsisTrimmingSign(f, &dots);
    DWRITE_TRIMMING tr{DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0};
    f->SetTrimming(&tr, dots);
    if (dots) dots->Release();
    return f;
}
static float TextW(IDWriteTextFormat* f, const std::wstring& s) {
    IDWriteTextLayout* l = nullptr;
    float w = 0;
    if (SUCCEEDED(g_dw->CreateTextLayout(s.c_str(), (UINT32)s.size(), f, 10000, 100, &l))) {
        DWRITE_TEXT_METRICS m;
        if (SUCCEEDED(l->GetMetrics(&m))) w = m.widthIncludingTrailingWhitespace;
        l->Release();
    }
    return w;
}

// Icons: HICON -> WIC -> D2D bitmap, cached per path (cleared when the render target is recreated).
static std::unordered_map<std::wstring, ID2D1Bitmap*> g_icons;
static ID2D1Bitmap* g_logo;
static int g_iconBudget;           // icons loaded per frame, so scrolling stays smooth
static bool g_iconsPending;
static ID2D1Bitmap* IconBitmap(HICON h) {
    if (!h || !g_rt) return nullptr;
    IWICBitmap* wb = nullptr;
    IWICFormatConverter* cv = nullptr;
    ID2D1Bitmap* bmp = nullptr;
    if (SUCCEEDED(g_wic->CreateBitmapFromHICON(h, &wb)) && SUCCEEDED(g_wic->CreateFormatConverter(&cv)) &&
        SUCCEEDED(cv->Initialize(wb, GUID_WICPixelFormat32bppPBGRA, WICBitmapDitherTypeNone, nullptr, 0, WICBitmapPaletteTypeMedianCut)))
        g_rt->CreateBitmapFromWicBitmap(cv, nullptr, &bmp);
    Release(cv);
    Release(wb);
    return bmp;
}
static ID2D1Bitmap* FileIcon(const Entry& e) {
    std::wstring key = e.missing ? L"" : Upper(e.processPath); // missing files get the generic exe icon
    auto it = g_icons.find(key);
    if (it != g_icons.end()) return it->second;
    if (g_iconBudget <= 0) { g_iconsPending = true; return nullptr; }
    g_iconBudget--;
    SHFILEINFOW fi{};
    if (!key.empty()) SHGetFileInfoW(e.processPath.c_str(), 0, &fi, sizeof fi, SHGFI_ICON | SHGFI_LARGEICON);
    if (!fi.hIcon) SHGetFileInfoW(L".exe", FILE_ATTRIBUTE_NORMAL, &fi, sizeof fi, SHGFI_ICON | SHGFI_LARGEICON | SHGFI_USEFILEATTRIBUTES);
    ID2D1Bitmap* b = IconBitmap(fi.hIcon);
    if (fi.hIcon) DestroyIcon(fi.hIcon);
    return g_icons[key] = b;
}
static void DropDeviceResources() {
    for (auto& kv : g_icons) Release(kv.second);
    g_icons.clear();
    Release(g_logo);
    Release(g_br);
    Release(g_rt);
}
static bool EnsureTarget() {
    if (g_rt) return true;
    RECT rc;
    GetClientRect(g_wnd, &rc);
    auto props = D2D1::RenderTargetProperties(D2D1_RENDER_TARGET_TYPE_DEFAULT, D2D1::PixelFormat(), 96 * g_scale, 96 * g_scale);
    if (FAILED(g_d2d->CreateHwndRenderTarget(props, D2D1::HwndRenderTargetProperties(g_wnd, D2D1::SizeU(rc.right, rc.bottom)), &g_rt))) return false;
    g_rt->CreateSolidColorBrush(C_TEXT, &g_br);
    HICON li = (HICON)LoadImageW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(1), IMAGE_ICON, 64, 64, LR_DEFAULTCOLOR);
    g_logo = IconBitmap(li);
    if (li) DestroyIcon(li);
    return true;
}

static D2D1_RECT_F R(float x, float y, float w, float h) { return {x, y, x + w, y + h}; }
static bool In(const D2D1_RECT_F& r, float x, float y) { return x >= r.left && x < r.right && y >= r.top && y < r.bottom; }
static void Fill(const D2D1_RECT_F& r, D2D1_COLOR_F c) { g_br->SetColor(c); g_rt->FillRectangle(r, g_br); }
static void FillRound(const D2D1_RECT_F& r, float rad, D2D1_COLOR_F c) { g_br->SetColor(c); g_rt->FillRoundedRectangle({r, rad, rad}, g_br); }
static void Stroke(const D2D1_RECT_F& r, D2D1_COLOR_F c) {
    g_br->SetColor(c);
    g_rt->DrawRectangle({r.left + .5f, r.top + .5f, r.right - .5f, r.bottom - .5f}, g_br, 1);
}
static void StrokeRound(const D2D1_RECT_F& r, float rad, D2D1_COLOR_F c) {
    g_br->SetColor(c);
    g_rt->DrawRoundedRectangle({{r.left + .5f, r.top + .5f, r.right - .5f, r.bottom - .5f}, rad, rad}, g_br, 1);
}
static void Text(const std::wstring& s, IDWriteTextFormat* f, const D2D1_RECT_F& r, D2D1_COLOR_F c) {
    g_br->SetColor(c);
    g_rt->DrawText(s.c_str(), (UINT32)s.size(), f, r, g_br, D2D1_DRAW_TEXT_OPTIONS_CLIP);
}
static void TextAlign(const std::wstring& s, IDWriteTextFormat* f, const D2D1_RECT_F& r, D2D1_COLOR_F c, DWRITE_TEXT_ALIGNMENT a) {
    f->SetTextAlignment(a);
    Text(s, f, r, c);
    f->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_LEADING);
}

// ------------------------------------------------------------------- layout ---
static const float kPad = 12, kCtlH = 26, kRowH = 22, kHeadH = 26, kScrollW = 12, kFooterH = 22, kSplitH = 7;
static double g_split = 0.55;
static const wchar_t* kBtnName[2] = {L"Bypass Checks", L"Refresh"};
static std::wstring BtnText(int i) { return i == 0 && g_detected ? Fmt(L"Bypass Checks (%d)", g_detected) : kBtnName[i]; }
static const wchar_t* kTabName[4] = {L"Loaded Files", L"Run Times", L"Volumes & Directories", L"Timeline"};

struct Layout {
    float W, H;
    D2D1_RECT_F title, btn[2], search, chk[9], table1, split, tab[4], search2, table2, nors;
};

static std::wstring ChkText(int i) { return std::wstring(kFilterName[i]) + Fmt(L" (%d)", g_count[i]); }

static void LayGrid(Grid& g, D2D1_RECT_F area, int rows) {
    float sum = 0;
    for (float w : g.w) sum += w;
    float w0 = area.right - area.left, h0 = area.bottom - area.top - kHeadH;
    g.ch = rows * kRowH;
    g.nv = g.ch > h0;
    float bodyW = w0 - (g.nv ? kScrollW : 0);
    g.extra = g.flex >= 0 && sum < bodyW ? bodyW - sum : 0;
    g.cw = sum + g.extra;
    g.nh = g.cw > bodyW + 0.5f;
    float bodyH = h0 - (g.nh ? kScrollW : 0);
    if (!g.nv && g.ch > bodyH) {
        g.nv = true;
        bodyW -= kScrollW;
        if (g.extra > 0) { g.extra = std::max(0.f, bodyW - sum); g.cw = sum + g.extra; }
    }
    g.head = R(area.left, area.top, bodyW, kHeadH);
    g.body = R(area.left, area.top + kHeadH, bodyW, std::max(0.f, bodyH));
    g.vbar = R(g.body.right, g.body.top, kScrollW, g.body.bottom - g.body.top);
    g.hbar = R(g.body.left, g.body.bottom, bodyW, kScrollW);
    g.sy = std::min(std::max(g.sy, 0.f), std::max(0.f, g.ch - (g.body.bottom - g.body.top)));
    g.sx = std::min(std::max(g.sx, 0.f), std::max(0.f, g.cw - bodyW));
}

static Layout Lay() {
    Layout L{};
    RECT rc;
    GetClientRect(g_wnd, &rc);
    L.W = rc.right / g_scale;
    L.H = rc.bottom / g_scale;
    float wm = TextW(g_fSmall, L"Nors");
    L.nors = R(L.W - kPad - wm, L.H - kFooterH, wm, kFooterH);
    // toolbar: logo + name (opens About) | search | filter checkboxes | Bypass Checks | Refresh
    float y = 8;
    L.title = R(kPad, y, 28 + TextW(g_fTitle, kAppName) + 4, kCtlH);
    float rw = TextW(g_fBase, kBtnName[1]) + 28, bw = TextW(g_fBase, BtnText(0)) + 24;
    L.btn[1] = R(L.W - kPad - rw, y, rw, kCtlH);
    L.btn[0] = R(L.btn[1].left - 6 - bw, y, bw, kCtlH);
    static const int upper[5] = {2, 0, 1, 3, 5}; // left to right: This session, Hide Windows, Not on disk, Unsigned, Modified
    float chkW[7] = {}, chkTotal = 0;
    for (int i : upper) { chkW[i] = kCtlH + 6 + TextW(g_fBase, ChkText(i)); chkTotal += chkW[i] + 14; }
    float x = L.title.right + 14;
    float sw = std::max(160.f, L.btn[0].left - 4 - chkTotal - x);
    L.search = R(x, y, sw, kCtlH);
    x = L.search.right + 14;
    for (int i : upper) { L.chk[i] = R(x, y, chkW[i], kCtlH); x += chkW[i] + 14; }
    // tables with a draggable separator; the tab bar sits on top of the lower table
    float top = y + kCtlH + 8, bottom = L.H - kFooterH - 6;
    float avail = std::max(60.f, bottom - top - kSplitH - kCtlH - 4);
    float h1 = float(avail * g_split);
    L.table1 = {kPad, top, L.W - kPad, top + h1};
    L.split = R(kPad, L.table1.bottom, L.W - 2 * kPad, kSplitH);
    float ty = L.split.bottom;
    x = kPad;
    for (int i = 0; i < 4; i++) {
        float w = TextW(g_fBase, kTabName[i]) + 24;
        L.tab[i] = R(x, ty, w, kCtlH);
        x += w + 4;
    }
    static const int lower[4] = {4, 7, 8, 6}; // left to right
    float lw[9] = {}, lowerTotal = 0;
    for (int i : lower) { lw[i] = kCtlH + 6 + TextW(g_fBase, ChkText(i)); lowerTotal += lw[i] + 14; }
    float s2w = std::min(320.f, std::max(140.f, L.W - kPad - x - 10 - lowerTotal));
    L.search2 = R(L.W - kPad - s2w, ty, s2w, kCtlH - 2);
    float lx = L.search2.left;
    for (int k = 3; k >= 0; k--) { int i = lower[k]; lx -= 14 + lw[i]; L.chk[i] = R(lx, ty, lw[i], kCtlH); }
    L.table2 = {kPad, ty + kCtlH + 4, L.W - kPad, bottom};
    LayGrid(g_g[0], L.table1, Rows(0));
    LayGrid(g_g[1], L.table2, Rows(1));
    return L;
}

// --------------------------------------------------------------- hit test ---
enum Kind { K_NONE, K_TITLE, K_BTN, K_CHK, K_TAB, K_SPLIT, K_HEAD, K_HDIV, K_ROW, K_VTHUMB, K_HTHUMB, K_VTRACK, K_HTRACK, K_MENU, K_NORS, K_MBTN, K_MCLOSE, K_MBOX, K_MOUT, K_CROW };
struct HitT {
    Kind k = K_NONE;
    int i = -1, g = -1;
    bool operator==(const HitT& o) const { return k == o.k && i == o.i && g == o.g; }
};
static HitT g_hover, g_press;
static float g_mx, g_my;           // mouse (DIP)
static bool g_tip;
static float g_dragStart, g_dragOrig;
static int g_focusGrid = 0;

struct MenuItem { std::wstring label, keys; int id; bool enabled, checked, sep; };
static std::vector<MenuItem> g_menu;
static D2D1_RECT_F g_menuRect;
static const float kMenuRowH = 22, kMenuSepH = 7;

// In-app window for Properties and About: dark box over a dimmed background.
static int g_modal = 0;            // 0 none, 1 properties, 2 about, 3 bypass checks
static std::vector<std::pair<std::wstring, std::wstring>> g_modalRows;
static std::wstring g_modalPath;   // properties: process path (for "Show in Explorer")
static const float kModalRowH = 22, kModalTitleH = 36, kModalHeadH = 70;
struct ModalLay { D2D1_RECT_F box, close, btn[3]; int n; };
static const wchar_t* ModalBtn(int i) {
    static const wchar_t* props[3] = {L"Close", L"Copy", L"Show in Explorer"};
    static const wchar_t* about[3] = {L"Close", L"GitHub", L""};
    static const wchar_t* chk[3] = {L"Close", L"Run again", L"Copy report"};
    return g_modal == 1 ? props[i] : g_modal == 3 ? chk[i] : about[i];
}
static ModalLay MLay(float W, float H) {
    ModalLay m{};
    m.n = g_modal == 2 ? 2 : 3;
    float w = std::min(720.f, W - 40), h = kModalTitleH + 10 + g_modalRows.size() * kModalRowH + (g_modal == 2 ? kModalHeadH : 0) + 16 + kCtlH + 14;
    if (g_modal == 3) { w = std::min(1000.f, W - 40); h = std::min(680.f, H - 40); }
    m.box = R((W - w) / 2, std::max(10.f, (H - h) / 2), w, h);
    m.close = R(m.box.right - 32, m.box.top + (kModalTitleH - 26) / 2, 26, 26);
    float x = m.box.right - 14;
    for (int i = 0; i < m.n; i++) {
        float bw = std::max(90.f, TextW(g_fBase, ModalBtn(i)) + 28);
        m.btn[i] = R(x - bw, m.box.bottom - 14 - kCtlH, bw, kCtlH);
        x -= bw + 8;
    }
    return m;
}

static const float kChkRowH = 24;
static D2D1_RECT_F ChecksTable(const ModalLay& m) {
    float top = m.box.top + kModalTitleH + 12;
    return {m.box.left + 12, top, m.box.right - 12, top + kHeadH + g_checks.size() * kChkRowH};
}
static D2D1_RECT_F ChecksDetail(const ModalLay& m) {
    D2D1_RECT_F t = ChecksTable(m);
    return {t.left, t.bottom + 10, t.right, m.btn[0].top - 12};
}

static D2D1_RECT_F ThumbV(const Grid& g) {
    float vh = g.body.bottom - g.body.top, th = std::max(20.f, vh * vh / std::max(g.ch, 1.f));
    float y = g.body.top + (vh - th) * (g.sy / std::max(1.f, g.ch - vh));
    return R(g.vbar.left + 2, y + 1, kScrollW - 4, th - 2);
}
static D2D1_RECT_F ThumbH(const Grid& g) {
    float vw = g.hbar.right - g.hbar.left, tw = std::max(20.f, vw * vw / std::max(g.cw, 1.f));
    float x = g.hbar.left + (vw - tw) * (g.sx / std::max(1.f, g.cw - vw));
    return R(x + 1, g.hbar.top + 2, tw - 2, kScrollW - 4);
}
static float ColX(const Grid& g, int c) { float x = 0; for (int i = 0; i < c; i++) x += Wd(g, i); return x; }

static int MenuItemAt(float y) {
    float cy = g_menuRect.top + 4;
    for (int i = 0; i < (int)g_menu.size(); i++) {
        float h = g_menu[i].sep ? kMenuSepH : kMenuRowH;
        if (y >= cy && y < cy + h) return g_menu[i].sep || !g_menu[i].enabled ? -1 : i;
        cy += h;
    }
    return -1;
}

static HitT HitTest(const Layout& L, float x, float y) {
    if (!g_menu.empty()) return In(g_menuRect, x, y) ? HitT{K_MENU, MenuItemAt(y)} : HitT{};
    if (g_modal) {
        ModalLay m = MLay(L.W, L.H);
        if (In(m.close, x, y)) return {K_MCLOSE, 0};
        for (int i = 0; i < m.n; i++) if (In(m.btn[i], x, y)) return {K_MBTN, i};
        if (g_modal == 3) {
            D2D1_RECT_F t = ChecksTable(m);
            int k = int((y - t.top - kHeadH) / kChkRowH);
            if (In(t, x, y) && y >= t.top + kHeadH && k < (int)g_checks.size()) return {K_CROW, k};
        }
        return In(m.box, x, y) ? HitT{K_MBOX, 0} : HitT{K_MOUT, 0};
    }
    if (In(L.nors, x, y)) return {K_NORS, 0};
    if (In(L.title, x, y)) return {K_TITLE, 0};
    for (int i = 0; i < 2; i++) if (In(L.btn[i], x, y)) return {K_BTN, i};
    for (int i = 0; i < 9; i++) if (In(L.chk[i], x, y)) return {K_CHK, i};
    for (int i = 0; i < 4; i++) if (In(L.tab[i], x, y)) return {K_TAB, i};
    if (In(L.split, x, y)) return {K_SPLIT, 0};
    for (int gi = 0; gi < 2; gi++) {
        const Grid& g = g_g[gi];
        if (g.nv) { if (In(ThumbV(g), x, y)) return {K_VTHUMB, 0, gi}; if (In(g.vbar, x, y)) return {K_VTRACK, 0, gi}; }
        if (g.nh) { if (In(ThumbH(g), x, y)) return {K_HTHUMB, 0, gi}; if (In(g.hbar, x, y)) return {K_HTRACK, 0, gi}; }
        if (In(g.head, x, y)) {
            float cx = x - g.head.left + g.sx;
            for (int c = 0; c < (int)g.w.size(); c++) {
                float edge = ColX(g, c + 1);
                if (std::fabs(cx - edge) <= 4) return {K_HDIV, c, gi};
                if (cx < edge) return {K_HEAD, c, gi};
            }
            return {};
        }
        if (In(g.body, x, y)) {
            int k = int((y - g.body.top + g.sy) / kRowH);
            if (k >= 0 && k < Rows(gi)) return {K_ROW, k, gi};
            return {K_ROW, -1, gi}; // empty space below the rows
        }
    }
    return {};
}

static void EnsureVisible(int gi, int k) {
    Lay();
    Grid& g = g_g[gi];
    float vh = g.body.bottom - g.body.top, top = k * kRowH;
    if (top < g.sy) g.sy = top;
    else if (top + kRowH > g.sy + vh) g.sy = top + kRowH - vh;
}

// ------------------------------------------------------------------ cells ---
static std::wstring CellText(int gi, int k, int c) {
    if (gi == 0) return k < (int)g_view.size() ? Cell(g_all[g_view[k]], c) : L"";
    return k < (int)g_lower.size() && c < (int)g_lower[k].cells.size() ? g_lower[k].cells[c] : L"";
}
static COLORREF CellColor(int gi, int k, int c, COLORREF row) {
    return gi == 0 && c == 5 && g_all[g_view[k]].missingFiles > 0 ? kRed : row;
}
static COLORREF RowColor(int gi, int k) {
    if (gi == 1) return g_lower[k].color;
    const Entry& e = g_all[g_view[k]];
    return e.ok && (e.missing || e.sig == 0) ? kRed : kText;
}
static bool RightAligned(int gi, int c) { return gi == 0 && (c == 5 || c == 6 || c == 7); }

// ------------------------------------------------------------------ paint ---
static IDWriteTextFormat* MakeFormatOnce() {
    static IDWriteTextFormat* f = MakeFormat(DWRITE_FONT_WEIGHT_SEMI_BOLD, 20);
    return f;
}

static const D2D1_COLOR_F C_GREEN = Rgb(0.35f, 0.85f, 0.45f);

static IDWriteTextFormat* DetailFormat() { // monospaced, wrapping: the details line up in columns
    static IDWriteTextFormat* f = nullptr;
    if (!f && SUCCEEDED(g_dw->CreateTextFormat(L"Consolas", nullptr, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, 13, L"en-us", &f)))
        f->SetWordWrapping(DWRITE_WORD_WRAPPING_WRAP);
    return f;
}

static std::wstring CheckState(const checks::Result& c) {
    switch (c.state) {
        case checks::OK: return L"OK";
        case checks::DETECTED: return L"DETECTED";
        default: return L"N/A";
    }
}

static void PaintChecks(const ModalLay& m) {
    D2D1_RECT_F t = ChecksTable(m);
    float cw[3] = {100, 0, 280};
    cw[1] = (t.right - t.left) - cw[0] - cw[2];
    Fill(t, Rgb(0.07f, 0.07f, 0.075f));
    Fill(R(t.left, t.top, t.right - t.left, kHeadH), C_TBL_HEAD);
    const wchar_t* head[3] = {L"Status", L"Check", L"Result"};
    for (size_t i = 0; i < g_checks.size(); i++) {
        const auto& c = g_checks[i];
        float y = t.top + kHeadH + i * kChkRowH;
        D2D1_RECT_F row = R(t.left, y, t.right - t.left, kChkRowH);
        if (i & 1) Fill(row, C_ROW_ALT);
        if ((int)i == g_checkSel) Fill(row, C_HEADER);
        else if (g_hover.k == K_CROW && g_hover.i == (int)i) Fill(row, Rgb(1, 1, 1, 0.06f));
        D2D1_COLOR_F sc = c.state == checks::OK ? C_GREEN : c.state == checks::DETECTED ? FromRef(kRed) : C_DIM;
        Text(CheckState(c), g_fBase, R(t.left + 8, y, cw[0] - 16, kChkRowH), sc);
        Text(c.name, g_fBase, R(t.left + cw[0] + 8, y, cw[1] - 16, kChkRowH), C_TEXT);
        Text(c.result, g_fBase, R(t.left + cw[0] + cw[1] + 8, y, cw[2] - 16, kChkRowH), sc);
    }
    float x = t.left;
    for (int c = 0; c < 3; c++) {
        Text(head[c], g_fBase, R(x + 8, t.top, cw[c] - 16, kHeadH), C_TEXT);
        if (c) Fill(R(x - 1, t.top, 1, t.bottom - t.top), C_TBL_LIGHT);
        x += cw[c];
    }
    Stroke(t, C_TBL_STRONG);

    // detail of the selected check, scrolled with the mouse wheel
    D2D1_RECT_F d = ChecksDetail(m);
    Fill(d, Rgb(0.07f, 0.07f, 0.075f));
    Stroke(d, C_TBL_STRONG);
    if (g_checkSel < 0 || g_checkSel >= (int)g_checks.size() || !DetailFormat()) return;
    const auto& c = g_checks[g_checkSel];
    std::wstring txt = c.name + L"\n" + std::wstring(std::min<size_t>(c.name.size(), 70), L'-') + L"\n" + CheckState(c) + L"   " + c.result + L"\n\n" + c.detail;
    IDWriteTextLayout* tl = nullptr;
    float w = d.right - d.left - 24, h = d.bottom - d.top - 16;
    if (FAILED(g_dw->CreateTextLayout(txt.c_str(), (UINT32)txt.size(), DetailFormat(), w, 10000, &tl))) return;
    DWRITE_TEXT_METRICS tm;
    tl->GetMetrics(&tm);
    g_detailScroll = std::min(std::max(0.f, g_detailScroll), std::max(0.f, tm.height - h));
    g_rt->PushAxisAlignedClip({d.left + 1, d.top + 1, d.right - 1, d.bottom - 1}, D2D1_ANTIALIAS_MODE_ALIASED);
    g_br->SetColor(C_TEXT);
    g_rt->DrawTextLayout({d.left + 12, d.top + 8 - g_detailScroll}, tl, g_br);
    g_rt->PopAxisAlignedClip();
    tl->Release();
}

static void PaintButton(const D2D1_RECT_F& r, const std::wstring& s, Kind k, int i, bool alert = false) {
    bool hv = g_hover.k == k && g_hover.i == i, pr = hv && g_press.k == k && g_press.i == i;
    if (alert) FillRound(r, 3, pr ? Rgb(0.65f, 0.15f, 0.15f) : hv ? Rgb(0.9f, 0.3f, 0.3f) : Rgb(0.8f, 0.22f, 0.22f, 0.75f));
    else FillRound(r, 3, pr ? C_BTN_ACT : hv ? C_BTN_HV : C_BTN);
    TextAlign(s, g_fBase, r, C_TEXT, DWRITE_TEXT_ALIGNMENT_CENTER);
}

static void PaintCheck(const D2D1_RECT_F& r, int i) {
    bool hv = g_hover.k == K_CHK && g_hover.i == i;
    float s = kCtlH - 4;
    D2D1_RECT_F box = R(r.left, r.top + 2, s, s);
    FillRound(box, 3, hv ? C_FRAME_HV : C_FRAME);
    if (g_filter[i]) {
        // check mark, like an immediate-mode GUI draws it: two strokes
        float x = box.left, y = box.top, w = s;
        g_br->SetColor(C_ACC);
        g_rt->DrawLine({x + w * 0.22f, y + w * 0.52f}, {x + w * 0.42f, y + w * 0.72f}, g_br, 2.2f);
        g_rt->DrawLine({x + w * 0.42f, y + w * 0.72f}, {x + w * 0.80f, y + w * 0.28f}, g_br, 2.2f);
    }
    Text(ChkText(i), g_fBase, R(box.right + 6, r.top, r.right - box.right - 6, kCtlH), g_count[i] || g_filter[i] ? C_TEXT : C_DIM);
}

static void PaintGrid(int gi) {
    Grid& g = g_g[gi];
    int rows = Rows(gi);
    D2D1_RECT_F outer = {g.head.left, g.head.top, g.body.right + (g.nv ? kScrollW : 0), g.body.bottom + (g.nh ? kScrollW : 0)};
    Fill(outer, Rgb(0.07f, 0.07f, 0.075f));

    // header
    Fill(g.head, C_TBL_HEAD);
    g_rt->PushAxisAlignedClip(g.head, D2D1_ANTIALIAS_MODE_ALIASED);
    for (int c = 0; c < (int)g.w.size(); c++) {
        float cx = g.head.left + ColX(g, c) - g.sx;
        if (g_hover.k == K_HEAD && g_hover.g == gi && g_hover.i == c) Fill(R(cx, g.head.top, Wd(g, c), kHeadH), C_HEADER_HV);
        std::wstring t = g.name[c];
        if (gi == 0 && c == g_sortCol) t += g_sortAsc ? L"  \u25B2" : L"  \u25BC";
        Text(t, g_fBase, R(cx + 8, g.head.top, Wd(g, c) - 16, kHeadH), C_TEXT);
        bool div = (g_hover.k == K_HDIV || g_press.k == K_HDIV) && (g_press.k == K_HDIV ? g_press : g_hover).g == gi &&
                   (g_press.k == K_HDIV ? g_press.i : g_hover.i) == c;
        Fill(R(cx + Wd(g, c) - 1, g.head.top, div ? 2.f : 1.f, kHeadH), div ? C_ACC : C_TBL_STRONG);
    }
    g_rt->PopAxisAlignedClip();

    // rows (only the visible ones)
    g_rt->PushAxisAlignedClip(g.body, D2D1_ANTIALIAS_MODE_ALIASED);
    float bodyH = g.body.bottom - g.body.top;
    if (rows == 0) {
        std::wstring msg = gi == 0 ? (g_all.empty() ? L"No prefetch files found. The folder may be empty, or the program is not running as administrator."
                                                    : L"Nothing matches the search or filters.")
                                   : (g_tab < 3 && g_lowerEntry < 0 ? L"Select a file above to see its details." : L"Nothing to show.");
        Text(msg, g_fBase, R(g.body.left + 8, g.body.top + 2, 900, kRowH), C_DIM);
    }
    int first = std::max(0, int(g.sy / kRowH)), last = std::min(rows, int((g.sy + bodyH) / kRowH) + 1);
    float rowW = std::max(g.cw - g.sx, g.body.right - g.body.left);
    for (int k = first; k < last; k++) {
        float y = g.body.top + k * kRowH - g.sy, x0 = g.body.left - g.sx;
        bool sel = IsSel(gi, k);
        if (k & 1) Fill(R(g.body.left, y, rowW, kRowH), C_ROW_ALT);
        if (sel) Fill(R(g.body.left, y, rowW, kRowH), C_HEADER);
        if (g_hover.k == K_ROW && g_hover.g == gi && g_hover.i == k && g_menu.empty()) Fill(R(g.body.left, y, rowW, kRowH), Rgb(1, 1, 1, 0.06f));
        if (k == g.focus && g_focusGrid == gi && GetFocus() == g_wnd) Stroke(R(g.body.left, y, rowW, kRowH), Alpha(C_ACC, 0.7f));
        COLORREF rowCol = RowColor(gi, k);
        for (int c = 0; c < (int)g.w.size(); c++) {
            float cx = x0 + ColX(g, c);
            if (cx > g.body.right || cx + Wd(g, c) < g.body.left) continue;
            float tx = cx + 8;
            if (gi == 0 && c == 0) {
                if (ID2D1Bitmap* ic = FileIcon(g_all[g_view[k]])) g_rt->DrawBitmap(ic, R(tx, y + (kRowH - 16) / 2, 16, 16), g_all[g_view[k]].missing ? 0.5f : 1.f);
                tx += 22;
            }
            TextAlign(CellText(gi, k, c), g_fBase, R(tx, y, cx + Wd(g, c) - 8 - tx, kRowH), FromRef(CellColor(gi, k, c, rowCol)),
                      RightAligned(gi, c) ? DWRITE_TEXT_ALIGNMENT_TRAILING : DWRITE_TEXT_ALIGNMENT_LEADING);
        }
        // inner vertical borders
        for (int c = 1; c < (int)g.w.size(); c++) Fill(R(x0 + ColX(g, c) - 1, y, 1, kRowH), C_TBL_LIGHT);
    }
    g_rt->PopAxisAlignedClip();

    // scrollbars
    auto grab = [&](Kind k) { return g_press.k == k && g_press.g == gi ? C_GRAB_ACT : g_hover.k == k && g_hover.g == gi ? C_GRAB_HV : C_GRAB; };
    if (g.nv) { Fill(g.vbar, C_SCROLL_BG); FillRound(ThumbV(g), 4, grab(K_VTHUMB)); }
    if (g.nh) { Fill(g.hbar, C_SCROLL_BG); FillRound(ThumbH(g), 4, grab(K_HTHUMB)); }
    Stroke(outer, C_TBL_STRONG);
}

static void Paint() {
    if (!EnsureTarget()) return;
    Layout L = Lay();
    g_iconBudget = 12;
    g_iconsPending = false;
    g_rt->BeginDraw();
    g_rt->SetTransform(D2D1::Matrix3x2F::Identity());
    g_rt->Clear(C_WINDOW);

    // Q logo + name at the start of the toolbar row
    if (g_logo) g_rt->DrawBitmap(g_logo, R(kPad, L.title.top + (kCtlH - 20) / 2, 20, 20));
    Text(kAppName, g_fTitle, R(kPad + 28, L.title.top, 300, kCtlH), g_hover.k == K_TITLE ? C_ACC : C_TEXT);

    // toolbar
    for (int i = 0; i < 2; i++) PaintButton(L.btn[i], BtnText(i), K_BTN, i, i == 0 && g_detected);
    FillRound(L.search, 3, C_FRAME);
    if (GetFocus() == g_edit1) StrokeRound(L.search, 3, Alpha(C_ACC, 0.8f));
    for (int i = 0; i < 9; i++) PaintCheck(L.chk[i], i);

    PaintGrid(0);

    // separator (drag to resize)
    bool spl = g_hover.k == K_SPLIT || g_press.k == K_SPLIT;
    Fill(R(L.split.left, (L.split.top + L.split.bottom) / 2 - (spl ? 1 : 0.5f), L.split.right - L.split.left, spl ? 2.f : 1.f), spl ? C_SEP_HV : C_SEP);

    // tab bar
    for (int i = 0; i < 4; i++) {
        bool act = g_tab == i, hv = g_hover.k == K_TAB && g_hover.i == i;
        D2D1_RECT_F r = L.tab[i];
        FillRound(r, 4, act ? C_TAB_ACT : hv ? C_TAB_HV : C_TAB);
        Fill(R(r.left, r.bottom - 4, r.right - r.left, 4), act ? C_TAB_ACT : hv ? C_TAB_HV : C_TAB); // square bottom corners
        TextAlign(kTabName[i], act ? g_fTitle : g_fBase, r, act || hv ? C_TEXT : Rgb(1, 1, 1, 0.7f), DWRITE_TEXT_ALIGNMENT_CENTER); // selected tab: solid blue, bold
    }
    Fill(R(kPad, L.tab[0].bottom, L.W - 2 * kPad, 2), C_TAB_ACT);
    FillRound(L.search2, 3, C_FRAME);
    if (GetFocus() == g_edit2) StrokeRound(L.search2, 3, Alpha(C_ACC, 0.8f));

    PaintGrid(1);

    // status bar
    Fill(R(0, L.H - kFooterH, L.W, kFooterH), Rgb(0.09f, 0.09f, 0.10f));
    Fill(R(0, L.H - kFooterH, L.W, 1), C_SEP);
    float wb = TextW(g_fSmall, L"made by ");
    Text(g_status, g_fSmall, R(kPad, L.H - kFooterH, L.nors.left - wb - kPad - 20, kFooterH), C_DIM);
    Text(L"made by ", g_fSmall, R(L.nors.left - wb, L.nors.top, wb + 1, kFooterH), C_DIM);
    Text(L"Nors", g_fSmall, R(L.nors.left, L.nors.top, L.nors.right - L.nors.left + 2, kFooterH), C_ACC);
    if (g_hover.k == K_NORS) Fill(R(L.nors.left, L.nors.bottom - 5, L.nors.right - L.nors.left, 1), C_ACC);

    // in-app window
    if (g_modal) {
        Fill(R(0, 0, L.W, L.H), Rgb(0, 0, 0, 0.55f));
        ModalLay m = MLay(L.W, L.H);
        FillRound(m.box, 6, Rgb(0.09f, 0.09f, 0.10f));
        StrokeRound(m.box, 6, C_BORDER);
        Fill(R(m.box.left + 1, m.box.top + kModalTitleH, m.box.right - m.box.left - 2, 1), C_SEP);
        Text(g_modal == 1 ? L"Properties" : g_modal == 3 ? L"Prefetch Bypass Checks" : L"About", g_fTitle, R(m.box.left + 16, m.box.top, 400, kModalTitleH), C_TEXT);
        bool hx = g_hover.k == K_MCLOSE;
        if (hx) FillRound(m.close, 4, Rgb(0.8f, 0.25f, 0.25f));
        TextAlign(L"\u2715", g_fBase, m.close, hx ? C_TEXT : C_DIM, DWRITE_TEXT_ALIGNMENT_CENTER);
        float y = m.box.top + kModalTitleH + 10;
        if (g_modal == 3) PaintChecks(m);
        if (g_modal == 2) {
            if (g_logo) g_rt->DrawBitmap(g_logo, R(m.box.left + 18, y + 6, 52, 52));
            Text(kAppName, MakeFormatOnce(), R(m.box.left + 84, y + 4, 400, 30), C_TEXT);
            Text(L"Version 1.0   \u2022   made by Nors", g_fBase, R(m.box.left + 84, y + 34, 400, 22), C_DIM);
            y += kModalHeadH;
        }
        float keyW = 150;
        for (size_t i = 0; i < g_modalRows.size(); i++) {
            const auto& r = g_modalRows[i];
            if (i & 1) Fill(R(m.box.left + 10, y, m.box.right - m.box.left - 20, kModalRowH), C_ROW_ALT);
            Text(r.first, g_fBase, R(m.box.left + 18, y, keyW - 8, kModalRowH), C_DIM);
            bool red = g_modal == 1 && r.first == L"On disk" && r.second == L"No";
            Text(r.second, g_fBase, R(m.box.left + 18 + keyW, y, m.box.right - m.box.left - 36 - keyW, kModalRowH), red ? FromRef(kRed) : C_TEXT);
            y += kModalRowH;
        }
        for (int i = 0; i < m.n; i++) {
            bool hv = g_hover.k == K_MBTN && g_hover.i == i, pr = hv && g_press.k == K_MBTN && g_press.i == i;
            FillRound(m.btn[i], 3, pr ? C_BTN_ACT : hv ? C_BTN_HV : i == 0 ? C_BTN : Rgb(1, 1, 1, 0.08f));
            TextAlign(ModalBtn(i), g_fBase, m.btn[i], C_TEXT, DWRITE_TEXT_ALIGNMENT_CENTER);
        }
    }

    // popup menu
    if (!g_menu.empty()) {
        FillRound(g_menuRect, 3, C_POPUP);
        StrokeRound(g_menuRect, 3, C_BORDER);
        float y = g_menuRect.top + 4;
        for (int i = 0; i < (int)g_menu.size(); i++) {
            const MenuItem& m = g_menu[i];
            if (m.sep) { Fill(R(g_menuRect.left + 6, y + 3, g_menuRect.right - g_menuRect.left - 12, 1), C_SEP); y += kMenuSepH; continue; }
            D2D1_RECT_F ir = R(g_menuRect.left + 4, y, g_menuRect.right - g_menuRect.left - 8, kMenuRowH);
            if (g_hover.k == K_MENU && g_hover.i == i) FillRound(ir, 2, C_HEADER_HV);
            D2D1_COLOR_F tc = m.enabled ? C_TEXT : C_DIM;
            if (m.checked) Text(L"\u2713", g_fBase, R(ir.left + 4, y, 16, kMenuRowH), C_ACC);
            Text(m.label, g_fBase, R(ir.left + 22, y, ir.right - ir.left - 30, kMenuRowH), tc);
            if (!m.keys.empty()) TextAlign(m.keys, g_fSmall, R(ir.left, y, ir.right - ir.left - 8, kMenuRowH), C_DIM, DWRITE_TEXT_ALIGNMENT_TRAILING);
            y += kMenuRowH;
        }
    }

    // tooltip: filter help, or the full text of a cut-off cell
    std::wstring tip;
    if (g_hover.k == K_NORS) tip = L"github.com/norsdev1";
    else if (g_hover.k == K_TITLE) tip = L"About";
    else if (g_tip && g_hover.k == K_CHK) tip = kFilterTip[g_hover.i];
    else if (g_tip && g_hover.k == K_ROW && g_hover.i >= 0) {
        const Grid& g = g_g[g_hover.g];
        float cx = g_mx - g.body.left + g.sx;
        for (int c = 0; c < (int)g.w.size(); c++) {
            if (cx >= ColX(g, c) && cx < ColX(g, c + 1)) {
                std::wstring t = CellText(g_hover.g, g_hover.i, c);
                if (TextW(g_fBase, t) > Wd(g, c) - 16 - (g_hover.g == 0 && c == 0 ? 22 : 0)) tip = t;
                break;
            }
        }
    }
    if (!tip.empty()) {
        IDWriteTextLayout* tl = nullptr;
        if (SUCCEEDED(g_dw->CreateTextLayout(tip.c_str(), (UINT32)tip.size(), g_fBase, 900, 400, &tl))) {
            tl->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_NEAR);
            DWRITE_TEXT_METRICS m;
            tl->GetMetrics(&m);
            float tw = m.widthIncludingTrailingWhitespace + 16, th = m.height + 10;
            float tx = std::max(4.f, std::min(g_mx + 14, L.W - tw - 4)), ty = g_my + 20;
            if (ty + th > L.H - 4) ty = g_my - th - 6;
            D2D1_RECT_F box = R(tx, ty, tw, th);
            FillRound(box, 3, C_POPUP);
            StrokeRound(box, 3, C_BORDER);
            g_br->SetColor(C_TEXT);
            g_rt->DrawTextLayout({tx + 8, ty + 5}, tl, g_br);
            tl->Release();
        }
    }

    if (g_rt->EndDraw() == (HRESULT)D2DERR_RECREATE_TARGET) DropDeviceResources();
    if (g_iconsPending) SetTimer(g_wnd, TIMER_ICONS, 16, nullptr);
}

// ------------------------------------------------------------- edit boxes ---
static void PlaceEdits() {
    if (!g_edit1) return;
    Layout L = Lay();
    int h = int(std::round(17 * g_scale));
    for (auto p : {std::make_pair(g_edit1, L.search), std::make_pair(g_edit2, L.search2)}) {
        D2D1_RECT_F r = p.second;
        SetWindowPos(p.first, nullptr, int((r.left + 8) * g_scale), int(((r.top + r.bottom) / 2) * g_scale) - h / 2, int((r.right - r.left - 16) * g_scale), h,
                     SWP_NOZORDER | SWP_NOACTIVATE);
    }
}
static void MakeEditFont() {
    if (g_editFont) DeleteObject(g_editFont);
    g_editFont = CreateFontW(-int(std::round(13 * g_scale)), 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI");
    SendMessageW(g_edit1, WM_SETFONT, (WPARAM)g_editFont, TRUE);
    SendMessageW(g_edit2, WM_SETFONT, (WPARAM)g_editFont, TRUE);
}
static LRESULT CALLBACK EditProc(HWND h, UINT m, WPARAM w, LPARAM l, UINT_PTR, DWORD_PTR) {
    if (m == WM_KEYDOWN) {
        if (w == VK_ESCAPE) { SetWindowTextW(h, L""); return 0; }
        if (w == VK_DOWN || w == VK_TAB || w == VK_F5) {
            g_focusGrid = h == g_edit1 ? 0 : 1;
            SetFocus(g_wnd);
            if (w != VK_TAB) PostMessageW(g_wnd, WM_KEYDOWN, w, l);
            return 0;
        }
        if (w == 'F' && GetKeyState(VK_CONTROL) < 0) { SetFocus(g_edit1); SendMessageW(g_edit1, EM_SETSEL, 0, -1); return 0; }
    }
    if (m == WM_CHAR && (w == VK_ESCAPE || w == VK_TAB || w == 6 /* Ctrl+F */)) return 0;
    if (m == WM_SETFOCUS || m == WM_KILLFOCUS) Redraw(); // focus outline
    return DefSubclassProc(h, m, w, l);
}

// ------------------------------------------------------------- selection ---
static void Select(int gi, int k, bool ctrl, bool shift) {
    Grid& g = g_g[gi];
    if (k < 0 || k >= Rows(gi)) return;
    if (shift && g.anchor >= 0) {
        if (!ctrl) ClearSel(gi);
        for (int i = std::min(g.anchor, k); i <= std::max(g.anchor, k); i++) SetSel(gi, i, true);
    } else if (ctrl) {
        SetSel(gi, k, !IsSel(gi, k));
        g.anchor = k;
    } else {
        ClearSel(gi);
        SetSel(gi, k, true);
        g.anchor = k;
    }
    g.focus = k;
    g_focusGrid = gi;
    EnsureVisible(gi, k);
    if (gi == 0) {
        if (g_tab != 3) BuildLower();
        UpdateStatus();
    }
    Redraw();
}

// Select an entry in the upper list (clearing filters if it is hidden).
static void GotoEntry(int entry) {
    auto it = std::find(g_view.begin(), g_view.end(), entry);
    if (it == g_view.end()) {
        SetWindowTextW(g_edit1, L""); // EN_CHANGE re-applies the view
        for (int i = 0; i < 9; i++) if (!IsLowerFilter(i)) g_filter[i] = false; // upper-list filters only
        ApplyView();
        it = std::find(g_view.begin(), g_view.end(), entry);
        if (it == g_view.end()) return;
    }
    Select(0, int(it - g_view.begin()), false, false);
    SetFocus(g_wnd);
}

// ------------------------------------------------------------------ menus ---
static void OpenMenu(std::vector<MenuItem> items, float x, float y) {
    g_menu = std::move(items);
    float w = 0, h = 8;
    for (auto& m : g_menu) {
        if (m.sep) { h += kMenuSepH; continue; }
        w = std::max(w, TextW(g_fBase, m.label) + (m.keys.empty() ? 0 : TextW(g_fSmall, m.keys) + 24));
        h += kMenuRowH;
    }
    w += 44;
    Layout L = Lay();
    g_menuRect = R(std::max(2.f, std::min(x, L.W - w - 4)), std::max(2.f, std::min(y, L.H - h - 4)), w, h);
    g_tip = false;
    Redraw();
}
static MenuItem Item(const wchar_t* label, int id, bool enabled = true, bool checked = false, const wchar_t* keys = L"") {
    return {label, keys, id, enabled, checked, false};
}
static MenuItem Sep() { return {L"", L"", 0, false, false, true}; }

static void RowMenu(int gi) {
    std::vector<MenuItem> m;
    if (gi == 0) {
        bool any = !SelectedEntries().empty();
        m = {Item(L"Copy selected", ID_CM_COPY, any, false, L"Ctrl+C"), Item(L"Copy process path", ID_CM_COPYPATH, any),
             Item(L"Copy process name", ID_CM_COPYEXE, any), Sep(),
             Item(L"Show prefetch file in Explorer", ID_CM_OPENPF, any), Item(L"Open process location", ID_CM_OPENEXE, any),
             Item(L"Properties", ID_CM_PROPS, any, false, L"Enter")};
    } else {
        bool any = g_g[1].focus >= 0;
        m = {Item(L"Copy selected", ID_CM2_COPY, any, false, L"Ctrl+C"), Item(L"Copy path", ID_CM2_COPYPATH, any),
             Item(L"Show in Explorer", ID_CM2_OPEN, any)};
        if (g_tab == 3) m.push_back(Item(L"Show in upper list", ID_CM2_GOTO, any));
    }
    OpenMenu(m, g_mx, g_my);
}

static void OnCommand(int id) {
    switch (id) {
        case ID_REFRESH: LoadAll(); break;
        case ID_CM_COPY: { // tab-separated, with a header line, pastes straight into a spreadsheet
            std::wstring t;
            for (int c = 0; c < kColCount; c++) t += (c ? L"\t" : L"") + std::wstring(kCols[c]);
            for (int i : SelectedEntries()) {
                t += L"\r\n";
                for (int c = 0; c < kColCount; c++) t += (c ? L"\t" : L"") + Cell(g_all[i], c);
            }
            CopyText(t + L"\r\n");
            break;
        }
        case ID_CM_COPYPATH: case ID_CM_COPYEXE: {
            std::wstring s;
            for (int i : SelectedEntries()) s += (id == ID_CM_COPYPATH ? g_all[i].processPath : W(g_all[i].p.exeName)) + L"\r\n";
            CopyText(s);
            break;
        }
        case ID_CM_OPENPF: { auto s = SelectedEntries(); if (!s.empty()) ShowInExplorer(g_all[s[0]].pfPath); break; }
        case ID_CM_OPENEXE: { auto s = SelectedEntries(); if (!s.empty()) ShowInExplorer(g_all[s[0]].processPath); break; }
        case ID_CM_PROPS: { auto s = SelectedEntries(); if (!s.empty()) ShowProps(g_all[s[0]]); break; }
        case ID_CM_SELALL: for (int i : g_view) g_sel1[i] = 1; UpdateStatus(); Redraw(); break;
        case ID_CM2_SELALL: std::fill(g_sel2.begin(), g_sel2.end(), 1); Redraw(); break;
        case ID_CM2_COPY: case ID_CM2_COPYPATH: case ID_CM2_OPEN: case ID_CM2_GOTO: {
            std::vector<int> rows;
            for (int i = 0; i < (int)g_lower.size(); i++) if (g_sel2[i]) rows.push_back(i);
            if (rows.empty() && g_g[1].focus >= 0 && g_g[1].focus < (int)g_lower.size()) rows.push_back(g_g[1].focus);
            if (rows.empty()) break;
            if (id == ID_CM2_OPEN) { ShowInExplorer(g_lower[rows[0]].path); break; }
            if (id == ID_CM2_GOTO) { if (g_lower[rows[0]].entry >= 0) GotoEntry(g_lower[rows[0]].entry); break; }
            std::wstring s;
            for (int i : rows) {
                if (id == ID_CM2_COPYPATH) s += g_lower[i].path;
                else for (size_t c = 0; c < g_lower[i].cells.size(); c++) s += (c ? L"\t" : L"") + g_lower[i].cells[c];
                s += L"\r\n";
            }
            CopyText(s);
            break;
        }
    }
}

static void CloseModal() { g_modal = 0; g_modalRows.clear(); Redraw(); }

static void OpenProps(int entry) {
    if (entry < 0 || entry >= (int)g_all.size()) return;
    const Entry& e = g_all[entry];
    auto& r = g_modalRows;
    r.clear();
    if (!e.ok) {
        r = {{L"Prefetch file", e.pfPath}, {L"Error", e.error}};
    } else {
        r.push_back({L"Process name", W(e.p.exeName)});
        r.push_back({L"Process path", e.processPath.empty() ? L"(path not found)" : e.processPath});
        r.push_back({L"On disk", e.missing ? L"No" : L"Yes"});
        if (!e.missing) r.push_back({L"File modified", FmtTime(e.exeWrite) + (e.changed ? L"   (after its last run)" : L"")});
        r.push_back({L"Signature", SigText(e)});
        r.push_back({L"Run count", std::to_wstring(e.p.runCount)});
        for (size_t i = 0; i < e.p.runTimes.size(); i++)
            r.push_back({i == 0 ? L"Run times" : L"", FmtTime(e.p.runTimes[i]) + L"   (" + Ago(e.p.runTimes[i]) + L")"});
        r.push_back({L"Loaded files", std::to_wstring(e.p.files.size()) + (e.missingFiles ? Fmt(L"   (%d no longer on disk)", e.missingFiles) : L"")});
        r.push_back({L"Volumes", std::to_wstring(e.p.volumes.size())});
        r.push_back({L"Directories", std::to_wstring(e.dirs.size())});
        r.push_back({L"Prefetch file", e.pfPath});
        r.push_back({L"Prefetch hash", Fmt(L"%08X", e.p.hash) + (e.nameHash == 0 ? L"   (does not match the file name)" : L"")});
        r.push_back({L"Format", Fmt(L"Version %u", e.p.version) + (e.p.compressed ? L", compressed" : L"")});
        r.push_back({L"Prefetch created", FmtTime(e.created)});
        r.push_back({L"Prefetch modified", FmtTime(e.modified)});
    }
    g_modalPath = e.ok ? e.processPath : e.pfPath;
    g_modal = 1;
    g_menu.clear();
    SetFocus(g_wnd);
    Redraw();
}

static void OpenAbout() {
    g_modalRows = {{L"Build", L"" __DATE__ "  " __TIME__},
                   {L"What it does", L"Reads Windows Prefetch (.pf) files, Windows XP to 11"},
                   {L"Red rows", L"The file is no longer on disk, or it is unsigned"},
                   {L"Selection", L"Ctrl or Shift + click selects more than one row"},
                   {L"Layout", L"Drag the line between the lists or the column edges to resize"},
                   {L"Shortcuts", L"F5 refresh  \u2022  Ctrl+F search  \u2022  Ctrl+C copy  \u2022  Enter properties"},
                   {L"", L"Tab switch list  \u2022  Ctrl+A select all  \u2022  Esc clear selection"},
                   {L"Bypass Checks", L"Looks for settings and tricks that stop Windows from recording runs"}};
    g_modal = 2;
    g_menu.clear();
    SetFocus(g_wnd);
    Redraw();
}

static std::wstring ChecksReport() {
    std::wstring t = L"Prefetch Bypass Checks\r\n";
    for (auto& c : g_checks) t += L"[" + CheckState(c) + L"] " + c.name + L": " + c.result + L"\r\n";
    return t;
}

static void OpenChecks() {
    g_modal = 3;
    g_detailScroll = 0;
    g_menu.clear();
    SetFocus(g_wnd);
    Redraw();
}

static void ModalButton(int i) {
    if (i == 0) { CloseModal(); return; }
    if (g_modal == 3) {
        if (i == 1) { RunChecks(); UpdateStatus(); Lay(); PlaceEdits(); }
        else CopyText(ChecksReport());
        Redraw();
        return;
    }
    if (g_modal == 2) { OpenUrl(L"https://github.com/norsdev1"); return; }
    if (i == 1) {
        std::wstring t;
        for (auto& r : g_modalRows) t += (r.first.empty() ? L"" : r.first + L": ") + r.second + L"\r\n";
        CopyText(t);
    } else ShowInExplorer(g_modalPath);
}

static void ButtonClick(int i) {
    if (i == 0) OpenChecks();
    else OnCommand(ID_REFRESH);
}

static void SetTab(int t) {
    g_lowerW[g_tab] = g_g[1].w; // keep column widths per tab
    g_tab = t;
    SetupLowerColumns();
    g_g[1].sx = g_g[1].sy = 0;
    g_g[1].focus = g_g[1].anchor = -1;
    g_lowerEntry = -2; // force rebuild
    BuildLower();
}

// --------------------------------------------------------------- settings ---
static std::wstring IniPath() {
    wchar_t b[MAX_PATH];
    DWORD n = GetEnvironmentVariableW(L"APPDATA", b, MAX_PATH);
    if (!n || n >= MAX_PATH) return L"";
    std::wstring dir = std::wstring(b) + L"\\PrefetchParser";
    CreateDirectoryW(dir.c_str(), nullptr);
    return dir + L"\\settings.ini";
}
static int IniGet(const wchar_t* key, int def) { return (int)GetPrivateProfileIntW(L"main", key, def, IniPath().c_str()); }
static void IniSet(const wchar_t* key, int v) { WritePrivateProfileStringW(L"main", key, std::to_wstring(v).c_str(), IniPath().c_str()); }

// Toggle filters, view options, sort, split, tab, window placement and column widths.
static const wchar_t* kToggleKeys[] = {L"HideWindows", L"OnlyMissing", L"ThisSession", L"OnlyUnsigned", L"LowerOnlyMissing", L"OnlyModified", L"LowerOnlyModified", L"LowerOnDisk", L"LowerUnsigned"};

static void SaveSettings() {
    for (int i = 0; i < 9; i++) IniSet(kToggleKeys[i], g_filter[i]);
    IniSet(L"SortColumn3", g_sortCol);
    IniSet(L"SortAsc", g_sortAsc);
    IniSet(L"Split", int(g_split * 1000));
    IniSet(L"Tab", g_tab);
    WINDOWPLACEMENT wp{sizeof wp};
    if (GetWindowPlacement(g_wnd, &wp)) {
        RECT r = wp.rcNormalPosition;
        IniSet(L"X", r.left); IniSet(L"Y", r.top); IniSet(L"W", r.right - r.left); IniSet(L"H", r.bottom - r.top);
        IniSet(L"Max", wp.showCmd == SW_SHOWMAXIMIZED);
    }
    for (int c = 0; c < kColCount; c++) IniSet((L"Width3_" + std::to_wstring(c)).c_str(), int(g_g[0].w[c]));
}

static void LoadSettings() {
    for (int i = 0; i < 9; i++) g_filter[i] = IniGet(kToggleKeys[i], 0) != 0;
    g_sortCol = std::min(std::max(IniGet(L"SortColumn3", 1), 0), kColCount - 1);
    g_sortAsc = IniGet(L"SortAsc", 0);
    g_split = std::min(std::max(IniGet(L"Split", 550) / 1000.0, 0.15), 0.85);
    g_tab = std::min(std::max(IniGet(L"Tab", 0), 0), 3);
    for (int c = 0; c < kColCount; c++) {
        int w = IniGet((L"Width3_" + std::to_wstring(c)).c_str(), -1);
        if (w >= 30 && w < 3000) g_g[0].w[c] = float(w);
    }
}

// ------------------------------------------------------------------ window ---
static void Mouse(LPARAM l) { g_mx = GET_X_LPARAM(l) / g_scale; g_my = GET_Y_LPARAM(l) / g_scale; }
static void SetHover(HitT h) {
    if (h == g_hover) return;
    g_hover = h;
    g_tip = false;
    KillTimer(g_wnd, TIMER_TIP);
    if (h.k == K_CHK || (h.k == K_ROW && h.i >= 0)) SetTimer(g_wnd, TIMER_TIP, 500, nullptr);
    Redraw();
}

static void OnKey(WPARAM w) {
    bool ctrl = GetKeyState(VK_CONTROL) < 0, shift = GetKeyState(VK_SHIFT) < 0;
    int gi = g_focusGrid;
    Grid& g = g_g[gi];
    Lay();
    int page = std::max(1, int((g.body.bottom - g.body.top) / kRowH) - 1), k = g.focus, n = Rows(gi);
    if (!g_menu.empty()) { if (w == VK_ESCAPE) { g_menu.clear(); Redraw(); } return; }
    if (g_modal == 3 && (w == VK_UP || w == VK_DOWN) && !g_checks.empty()) {
        g_checkSel = std::min(std::max(0, g_checkSel + (w == VK_DOWN ? 1 : -1)), (int)g_checks.size() - 1);
        g_detailScroll = 0;
        Redraw();
        return;
    }
    if (g_modal == 3 && w == 'C' && ctrl) { CopyText(ChecksReport()); return; }
    if (g_modal) {
        if (w == VK_ESCAPE || w == VK_RETURN) CloseModal();
        else if (w == 'C' && ctrl && g_modal == 1) ModalButton(1);
        return;
    }
    switch (w) {
        case VK_F5: OnCommand(ID_REFRESH); return;
        case 'F': if (ctrl) { SetFocus(g_edit1); SendMessageW(g_edit1, EM_SETSEL, 0, -1); } return;
        case 'A': if (ctrl) OnCommand(gi == 0 ? ID_CM_SELALL : ID_CM2_SELALL); return;
        case 'C': if (ctrl) OnCommand(gi == 0 ? ID_CM_COPY : ID_CM2_COPY); return;
        case VK_RETURN:
            if (gi == 0) OnCommand(ID_CM_PROPS);
            else if (k >= 0 && k < n) { if (g_lower[k].entry >= 0) GotoEntry(g_lower[k].entry); else ShowInExplorer(g_lower[k].path); }
            return;
        case VK_TAB: g_focusGrid = 1 - gi; if (g_g[g_focusGrid].focus < 0 && Rows(g_focusGrid)) Select(g_focusGrid, 0, false, false); Redraw(); return;
        case VK_ESCAPE: ClearSel(gi); if (gi == 0) UpdateStatus(); Redraw(); return;
        case VK_UP: Select(gi, k < 0 ? 0 : std::max(0, k - 1), false, shift); return;
        case VK_DOWN: Select(gi, k < 0 ? 0 : std::min(n - 1, k + 1), false, shift); return;
        case VK_PRIOR: Select(gi, std::max(0, k - page), false, shift); return;
        case VK_NEXT: Select(gi, std::min(n - 1, std::max(0, k + page)), false, shift); return;
        case VK_HOME: Select(gi, 0, false, shift); return;
        case VK_END: Select(gi, n - 1, false, shift); return;
    }
}

static LRESULT CALLBACK WndProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    switch (m) {
        case WM_PAINT: { PAINTSTRUCT ps; BeginPaint(h, &ps); Paint(); EndPaint(h, &ps); return 0; }
        case WM_ERASEBKGND: return 1;
        case WM_SIZE:
            if (g_rt) g_rt->Resize(D2D1::SizeU(LOWORD(l), HIWORD(l)));
            if (g_edit1) PlaceEdits();
            Redraw();
            return 0;
        case WM_DPICHANGED: {
            g_scale = HIWORD(w) / 96.f;
            DropDeviceResources();
            MakeEditFont();
            auto* r = (RECT*)l;
            SetWindowPos(h, nullptr, r->left, r->top, r->right - r->left, r->bottom - r->top, SWP_NOZORDER | SWP_NOACTIVATE);
            PlaceEdits();
            return 0;
        }
        case WM_GETMINMAXINFO: ((MINMAXINFO*)l)->ptMinTrackSize = {LONG(1420 * g_scale), LONG(520 * g_scale)}; return 0;
        case WM_CTLCOLOREDIT:
            SetTextColor((HDC)w, RGB(255, 255, 255));
            SetBkColor((HDC)w, kEditBg);
            return (LRESULT)g_editBrush;
        case WM_COMMAND:
            if (HIWORD(w) == EN_CHANGE) {
                if ((HWND)l == g_edit1) { g_g[0].sy = 0; ApplyView(); }
                else if ((HWND)l == g_edit2) { g_g[1].sy = 0; BuildLower(); }
            }
            return 0;
        case WM_TIMER:
            if (w == TIMER_TIP) { KillTimer(h, TIMER_TIP); g_tip = true; Redraw(); }
            else if (w == TIMER_ICONS) { KillTimer(h, TIMER_ICONS); Redraw(); }
            return 0;
        case WM_MOUSEMOVE: {
            Mouse(l);
            TRACKMOUSEEVENT t{sizeof t, TME_LEAVE, h, 0};
            TrackMouseEvent(&t);
            Layout L = Lay();
            if (g_press.k == K_HDIV) {
                Grid& g = g_g[g_press.g];
                g.w[g_press.i] = std::max(30.f, g_dragOrig + (g_mx - g_dragStart));
                Redraw();
                return 0;
            }
            if (g_press.k == K_VTHUMB || g_press.k == K_HTHUMB) {
                Grid& g = g_g[g_press.g];
                if (g_press.k == K_VTHUMB) {
                    float vh = g.body.bottom - g.body.top, th = std::max(20.f, vh * vh / std::max(g.ch, 1.f));
                    g.sy = g_dragOrig + (g_my - g_dragStart) * (g.ch - vh) / std::max(1.f, vh - th);
                } else {
                    float vw = g.hbar.right - g.hbar.left, tw = std::max(20.f, vw * vw / std::max(g.cw, 1.f));
                    g.sx = g_dragOrig + (g_mx - g_dragStart) * (g.cw - vw) / std::max(1.f, vw - tw);
                }
                Redraw();
                return 0;
            }
            if (g_press.k == K_SPLIT) {
                float top = L.table1.top, avail = (L.table2.bottom - top) - kSplitH - kCtlH - 4;
                if (avail > 0) g_split = std::min(std::max(double(g_my - top) / avail, 0.15), 0.85);
                PlaceEdits();
                Redraw();
                return 0;
            }
            HitT ht = HitTest(L, g_mx, g_my);
            if (ht == g_hover && ht.k == K_ROW && g_tip) Redraw(); // tooltip follows the mouse
            SetHover(ht);
            return 0;
        }
        case WM_MOUSELEAVE: if (!g_press.k) SetHover({}); return 0;
        case WM_SETCURSOR:
            if (LOWORD(l) == HTCLIENT) {
                Kind k = g_press.k ? g_press.k : g_hover.k;
                SetCursor(LoadCursorW(nullptr, k == K_HDIV ? IDC_SIZEWE : k == K_SPLIT ? IDC_SIZENS : (k == K_NORS || k == K_TITLE || k == K_BTN || k == K_CHK || k == K_TAB || k == K_MBTN || k == K_MCLOSE) ? IDC_HAND : IDC_ARROW));
                return TRUE;
            }
            break;
        case WM_LBUTTONDOWN: case WM_LBUTTONDBLCLK: {
            Mouse(l);
            Layout L = Lay();
            HitT ht = HitTest(L, g_mx, g_my);
            if (g_modal && ht.k == K_MOUT) { CloseModal(); return 0; }
            if (!g_menu.empty()) {
                int id = ht.k == K_MENU && ht.i >= 0 ? g_menu[ht.i].id : 0;
                g_menu.clear();
                SetHover(HitTest(Lay(), g_mx, g_my));
                Redraw();
                if (id) OnCommand(id);
                return 0;
            }
            SetFocus(h);
            g_press = ht;
            SetCapture(h);
            bool ctrl = (w & MK_CONTROL) != 0, shift = (w & MK_SHIFT) != 0;
            if (ht.k == K_HDIV) { g_dragStart = g_mx; g_dragOrig = g_g[ht.g].w[ht.i]; }
            else if (ht.k == K_VTHUMB) { g_dragStart = g_my; g_dragOrig = g_g[ht.g].sy; }
            else if (ht.k == K_HTHUMB) { g_dragStart = g_mx; g_dragOrig = g_g[ht.g].sx; }
            else if (ht.k == K_VTRACK) { Grid& g = g_g[ht.g]; g.sy += (g_my < ThumbV(g).top ? -1 : 1) * (g.body.bottom - g.body.top); }
            else if (ht.k == K_HTRACK) { Grid& g = g_g[ht.g]; g.sx += (g_mx < ThumbH(g).left ? -1 : 1) * (g.body.right - g.body.left); }
            else if (ht.k == K_CROW) { g_checkSel = ht.i; g_detailScroll = 0; }
            else if (ht.k == K_ROW) {
                g_focusGrid = ht.g;
                if (ht.i >= 0) Select(ht.g, ht.i, ctrl, shift);
                else if (!ctrl && !shift) { ClearSel(ht.g); if (ht.g == 0) UpdateStatus(); }
                if (m == WM_LBUTTONDBLCLK && ht.i >= 0) {
                    g_press = {};
                    ReleaseCapture();
                    if (ht.g == 0) ShowProps(g_all[g_view[ht.i]]);
                    else if (g_lower[ht.i].entry >= 0) GotoEntry(g_lower[ht.i].entry);
                    else ShowInExplorer(g_lower[ht.i].path);
                }
            }
            Redraw();
            return 0;
        }
        case WM_LBUTTONUP: {
            Mouse(l);
            HitT pressed = g_press;
            g_press = {};
            ReleaseCapture();
            Layout L = Lay();
            HitT ht = HitTest(L, g_mx, g_my);
            if (ht == pressed) {
                if (ht.k == K_BTN) ButtonClick(ht.i);
                else if (ht.k == K_CHK && IsLowerFilter(ht.i)) { g_filter[ht.i] = !g_filter[ht.i]; g_g[1].sy = 0; BuildLower(); }
                else if (ht.k == K_CHK) { g_filter[ht.i] = !g_filter[ht.i]; g_g[0].sy = 0; ApplyView(); }
                else if (ht.k == K_TAB && ht.i != g_tab) SetTab(ht.i);
                else if (ht.k == K_HEAD && ht.g == 0) {
                    if (g_sortCol == ht.i) g_sortAsc = !g_sortAsc;
                    else { g_sortCol = ht.i; g_sortAsc = !(ht.i == 1 || ht.i == 5 || ht.i == 6 || ht.i == 7); }
                    ApplyView();
                } else if (ht.k == K_NORS) OpenUrl(L"https://github.com/norsdev1");
                else if (ht.k == K_TITLE) OpenAbout();
                else if (ht.k == K_MCLOSE) CloseModal();
                else if (ht.k == K_MBTN) ModalButton(ht.i);
            }
            if (pressed.k == K_SPLIT) PlaceEdits();
            SetHover(ht);
            Redraw();
            return 0;
        }
        case WM_CAPTURECHANGED: if ((HWND)l != h && g_press.k) { g_press = {}; Redraw(); } return 0;
        case WM_RBUTTONDOWN: {
            Mouse(l);
            g_menu.clear();
            Layout L = Lay();
            HitT ht = HitTest(L, g_mx, g_my);
            if (ht.k == K_ROW && ht.i >= 0 && !g_modal) {
                SetFocus(h);
                if (!IsSel(ht.g, ht.i)) Select(ht.g, ht.i, false, false);
                g_focusGrid = ht.g;
                RowMenu(ht.g);
            }
            SetHover(HitTest(Lay(), g_mx, g_my));
            Redraw();
            return 0;
        }
        case WM_MOUSEWHEEL: case WM_MOUSEHWHEEL: {
            POINT p{GET_X_LPARAM(l), GET_Y_LPARAM(l)}; // wheel coordinates are screen-based
            ScreenToClient(h, &p);
            float x = p.x / g_scale, y = p.y / g_scale;
            Lay();
            int gi = y >= g_g[1].head.top ? 1 : 0;
            (void)x;
            float d = GET_WHEEL_DELTA_WPARAM(w) / 120.f;
            if (g_modal) { if (g_modal == 3) { g_detailScroll -= d * 3 * 17; Redraw(); } return 0; }
            bool horiz = m == WM_MOUSEHWHEEL || (GET_KEYSTATE_WPARAM(w) & MK_SHIFT);
            if (horiz) g_g[gi].sx += (m == WM_MOUSEHWHEEL ? d : -d) * 60;
            else g_g[gi].sy -= d * 3 * kRowH;
            g_menu.clear();
            g_tip = false;
            Lay();
            Redraw();
            return 0;
        }
        case WM_KEYDOWN: OnKey(w); return 0;
        case WM_SETFOCUS: case WM_KILLFOCUS: Redraw(); return 0;
        case WM_APP_SIG: {
            int idx = (int)w;
            if (HIWORD(l) == (g_gen & 0x7FFF) && idx < (int)g_all.size()) {
                g_all[idx].sig = LOWORD(l);
                g_sigCache[Upper(g_all[idx].processPath)] = LOWORD(l);
                static DWORD last = 0;
                bool done = true;
                for (auto& e : g_all) if (e.sig == -1) { done = false; break; }
                // repaint in batches; re-filter only when the unsigned filter is on
                if (done || GetTickCount() - last > 250) {
                    last = GetTickCount();
                    if (g_filter[3]) ApplyView();
                    else { UpdateStatus(); if (g_tab == 3) BuildLower(); Redraw(); }
                }
            }
            return 0;
        }
        case WM_APP_LIBSIG: {
            auto* r = (LibSig*)l;
            g_sigCache[r->key] = r->result;
            if (g_tab == 0)
                for (auto& row : g_lower)
                    if (row.cells.size() > 4 && Upper(row.path) == r->key) { // cells[4] = Signature
                        row.cells[4] = r->result ? L"Signed" : L"Unsigned";
                        row.unsignedFile = !r->result;
                        if (!r->result) row.color = kRed;
                    }
            if (g_tab == 0 && !r->result) {
                if (g_filter[8]) BuildLower();
                else g_count[8] = (int)std::count_if(g_lower.begin(), g_lower.end(), [](const LowerRow& x) { return x.unsignedFile; });
            }
            delete r;
            Redraw();
            return 0;
        }
        case WM_CLOSE: SaveSettings(); DestroyWindow(h); return 0;
        case WM_DESTROY: StopSigThread(); StopLibThread(); PostQuitMessage(0); return 0;
    }
    return DefWindowProcW(h, m, w, l);
}

// ------------------------------------------------------------------- main ---
int WINAPI wWinMain(HINSTANCE inst, HINSTANCE, PWSTR, int show) {
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOOPENFILEERRORBOX);
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    g_bootTime = NowFt() - GetTickCount64() * 10000ULL;


    INITCOMMONCONTROLSEX icc{sizeof icc, ICC_STANDARD_CLASSES};
    InitCommonControlsEx(&icc);
    D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, &g_d2d);
    DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory), (IUnknown**)&g_dw);
    CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&g_wic));
    if (!g_d2d || !g_dw || !g_wic) { MessageBoxW(nullptr, L"Could not start Direct2D.", kAppName, MB_ICONERROR); return 1; }
    g_fBase = MakeFormat(DWRITE_FONT_WEIGHT_NORMAL, 13);
    g_fTitle = MakeFormat(DWRITE_FONT_WEIGHT_SEMI_BOLD, 14);
    g_fSmall = MakeFormat(DWRITE_FONT_WEIGHT_NORMAL, 12);

    // tables
    for (int c = 0; c < kColCount; c++) { g_g[0].name.push_back(kCols[c]); g_g[0].w.push_back(float(kColW[c])); }
    g_g[0].flex = 2; // Process Path takes the free width
    LoadSettings();
    SetupLowerColumns();

    WNDCLASSEXW wc{sizeof wc};
    wc.style = CS_DBLCLKS;
    wc.lpfnWndProc = WndProc;
    wc.hInstance = inst;
    wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
    wc.lpszClassName = L"PrefetchParserWnd";
    wc.hIcon = LoadIconW(inst, MAKEINTRESOURCEW(1));
    wc.hIconSm = (HICON)LoadImageW(inst, MAKEINTRESOURCEW(1), IMAGE_ICON, GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON), 0);
    RegisterClassExW(&wc);

    HDC sdc = GetDC(nullptr);
    g_scale = GetDeviceCaps(sdc, LOGPIXELSX) / 96.f;
    ReleaseDC(nullptr, sdc);
    g_wnd = CreateWindowExW(0, wc.lpszClassName, kAppName, WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN, CW_USEDEFAULT, CW_USEDEFAULT,
                            int(1440 * g_scale), int(840 * g_scale), nullptr, nullptr, inst, nullptr);
    if (!g_wnd) return 1;
    if (UINT dpi = GetDpiForWindow(g_wnd)) g_scale = dpi / 96.f;
    BOOL dark = TRUE; // dark title bar (Windows 10 20H1+ / 11)
    DwmSetWindowAttribute(g_wnd, 20 /* DWMWA_USE_IMMERSIVE_DARK_MODE */, &dark, sizeof dark);
    {
        // restore the saved position only if it is still on a monitor
        RECT r{IniGet(L"X", 0), IniGet(L"Y", 0), IniGet(L"X", 0) + IniGet(L"W", 0), IniGet(L"Y", 0) + IniGet(L"H", 0)};
        if (r.right - r.left >= 600 && MonitorFromRect(&r, MONITOR_DEFAULTTONULL)) {
            WINDOWPLACEMENT wpl{sizeof wpl};
            GetWindowPlacement(g_wnd, &wpl);
            wpl.rcNormalPosition = r;
            wpl.showCmd = SW_HIDE;
            SetWindowPlacement(g_wnd, &wpl);
        }
        if (IniGet(L"Max", 0)) show = SW_SHOWMAXIMIZED;
    }

    g_editBrush = CreateSolidBrush(kEditBg);
    g_edit1 = CreateWindowExW(0, L"EDIT", L"", WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL, 0, 0, 10, 10, g_wnd, nullptr, inst, nullptr);
    g_edit2 = CreateWindowExW(0, L"EDIT", L"", WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL, 0, 0, 10, 10, g_wnd, nullptr, inst, nullptr);
    SendMessageW(g_edit1, EM_SETCUEBANNER, TRUE, (LPARAM)L"Search process, path or loaded file  (Ctrl+F)");
    SendMessageW(g_edit2, EM_SETCUEBANNER, TRUE, (LPARAM)L"Search this list...");
    SetWindowSubclass(g_edit1, EditProc, 1, 0);
    SetWindowSubclass(g_edit2, EditProc, 1, 0);
    MakeEditFont();
    PlaceEdits();

    g_adminNote = IsElevated() ? L"" : L"   |   NOT ADMINISTRATOR";
    ShowWindow(g_wnd, show);
    UpdateWindow(g_wnd);
    LoadAll();
    SetFocus(g_wnd);

    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    CoUninitialize();
    return (int)msg.wParam;
}
