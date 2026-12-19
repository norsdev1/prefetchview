// Test helper: prints parsed fields in a stable text form for comparison.
#include "../src/prefetch.h"
#include <cstdio>
#include <fstream>
#include <iterator>
#include <string>

// FILETIME -> "YYYY-MM-DD HH:MM:SS" (UTC), "" for 0
static std::string FileTimeToString(uint64_t ft) {
    if (ft == 0) return "";
    long long secs = (long long)(ft / 10000000ULL) - 11644473600LL, days = secs / 86400, rem = secs % 86400;
    if (rem < 0) { rem += 86400; days--; }
    days += 719468; // days since 1970 -> year/month/day (proleptic Gregorian calendar)
    long long era = (days >= 0 ? days : days - 146096) / 146097;
    unsigned doe = unsigned(days - era * 146097), yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    long long y = (long long)yoe + era * 400;
    unsigned doy = doe - (365 * yoe + yoe / 4 - yoe / 100), mp = (5 * doy + 2) / 153, d = doy - (153 * mp + 2) / 5 + 1, m = mp < 10 ? mp + 3 : mp - 9;
    if (m <= 2) y++;
    char buf[64];
    snprintf(buf, sizeof buf, "%04lld-%02u-%02u %02d:%02d:%02d", y, m, d, int(rem / 3600), int(rem / 60 % 60), int(rem % 60));
    return buf;
}

int main(int argc, char** argv) {
    int bad = 0;
    for (int a = 1; a < argc; a++) {
        std::ifstream f(argv[a], std::ios::binary);
        std::vector<uint8_t> raw((std::istreambuf_iterator<char>(f)), {});
        pf::PrefetchFile p;
        std::string err;
        printf("FILE %s\n", argv[a]);
        if (!pf::Parse(raw, p, err)) { printf("ERROR %s\n", err.c_str()); bad++; continue; }
        printf("version %u\nexe %s\nhash %08X\nruncount %u\n", p.version, p.exeName.c_str(), p.hash, p.runCount);
        for (auto t : p.runTimes) printf("run %s\n", FileTimeToString(t).c_str());
        for (auto& m : p.files) printf("file %s\n", m.name.c_str());
        for (auto& v : p.volumes) {
            printf("vol %s %08X %s\n", v.devicePath.c_str(), v.serial, FileTimeToString(v.creationTime).c_str());
            for (auto& d : v.directories) printf("dir %s\n", d.c_str());
        }
        printf("process %s\n", p.processPath.c_str());
        printf("namehash %d\n", pf::NameHashMatches(argv[a], p.hash));
    }
    return bad ? 1 : 0;
}
