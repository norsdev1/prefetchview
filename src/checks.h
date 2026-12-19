// Prefetch bypass checks: settings, services and files that stop Windows from recording program runs.
#pragma once
#include <cstdint>
#include <string>
#include <vector>

namespace checks {

// DETECTED only for a bypass for sure; things that also happen on clean computers stay OK with a note.
enum State { OK, DETECTED, UNKNOWN };

struct Result {
    std::wstring name;    // what is checked
    std::wstring result;  // short outcome for the table
    std::wstring detail;  // multi-line explanation
    State state;
};

// What the checks need to know about each .pf file in the folder.
struct PfInfo {
    std::wstring fileName;  // e.g. CMD.EXE-4A81B364.pf
    std::wstring exeName;   // from inside the file, upper case ("" if unreadable)
    bool valid;             // parsed as a prefetch file
    int fake;               // 0 prefetch file (or unreadable), 1 empty or plain text (typed or echoed), 2 unknown binary format
    std::wstring content;   // for fake files: size and first bytes
    int nameHash;           // 1 match, 0 mismatch, -1 no hash in the name
};

// fmt turns a FILETIME (UTC) into display text in local time.
std::vector<Result> Run(const std::wstring& folder, uint64_t bootTime, const std::vector<PfInfo>& files, std::wstring (*fmt)(uint64_t));

} // namespace checks
