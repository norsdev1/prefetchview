// Small checks for the parser helpers.
#include "../src/prefetch.h"
#include <cassert>
#include <cstdio>

int main() {
    assert(pf::NameHashMatches("C:\\Windows\\Prefetch\\CMD.EXE-4A81B364.pf", 0x4A81B364) == 1);
    assert(pf::NameHashMatches("cmd.exe-4a81b364.PF", 0x4A81B364) == 1);
    assert(pf::NameHashMatches("CMD.EXE-4A81B364.pf", 0x12345678) == 0);
    assert(pf::NameHashMatches("CMD.EXE.pf", 1) == -1);
    assert(pf::NameHashMatches("X-4A81B36Z.pf", 1) == -1);
    assert(pf::BaseName("\\VOLUME{x}\\WINDOWS\\CMD.EXE") == "CMD.EXE");
    const uint8_t w[] = {'A', 0, 0xE7, 0, 0, 0}; // "A" + c-cedilla, then NUL
    assert(pf::Utf16ToUtf8(w, 3) == "A\xC3\xA7");
    std::vector<uint8_t> junk(10, 0);
    pf::PrefetchFile p;
    std::string err;
    assert(!pf::Parse(junk, p, err) && !err.empty());
    puts("test_core ok");
}
