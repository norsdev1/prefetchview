// Prefetch (.pf) parser - platform independent core.
// Supports format versions 17 (XP/2003), 23 (Vista/7), 26 (8.x), 30/31 (10/11, MAM compressed).
#pragma once
#include <cstdint>
#include <string>
#include <vector>

namespace pf {

struct FileMetric {
    std::string name;          // UTF-8, as stored (\VOLUME{...}\... or \DEVICE\...)
};

struct VolumeInfo {
    std::string devicePath;    // UTF-8
    uint64_t creationTime = 0; // FILETIME (UTC)
    uint32_t serial = 0;
    std::vector<std::string> directories;
};

struct PrefetchFile {
    uint32_t version = 0;
    bool compressed = false;   // was MAM compressed on disk
    std::string exeName;       // from header (max 29 chars)
    uint32_t hash = 0;
    uint32_t runCount = 0;
    std::vector<uint64_t> runTimes; // FILETIME UTC, newest first, zero entries removed
    std::vector<FileMetric> files;
    std::vector<VolumeInfo> volumes;
    std::string processPath;   // entry of files matching the exe name (may be empty)
};

// Decompress a Windows "XPRESS Huffman" stream. Returns false on corrupt input.
bool XpressHuffmanDecompress(const uint8_t* in, size_t inSize, uint8_t* out, size_t outSize);

// If the buffer starts with "MAM", decompresses it into `out` and returns true.
// Returns true with out = input for uncompressed files. Sets err on failure.
bool Unwrap(const std::vector<uint8_t>& raw, std::vector<uint8_t>& out, std::string& err);

// Parse a .pf file image (raw bytes as on disk). Sets err on failure.
bool Parse(const std::vector<uint8_t>& raw, PrefetchFile& pf, std::string& err);

// Prefetch file names end in "-XXXXXXXX.pf". Returns 1 if that hash equals the header hash,
// 0 if it differs (file was renamed or copied in), -1 if the name has no hash part.
int NameHashMatches(const std::string& fileName, uint32_t hash);

// Helpers
std::string Utf16ToUtf8(const uint8_t* p, size_t chars);   // stops at NUL
std::string BaseName(const std::string& path);
std::string ToUpper(std::string s);

} // namespace pf
