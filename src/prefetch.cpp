#include "prefetch.h"
#include <algorithm>
#include <cstring>

namespace pf {

static uint16_t rd16(const uint8_t* p) { return uint16_t(p[0] | (p[1] << 8)); }
static uint32_t rd32(const uint8_t* p) { return uint32_t(p[0]) | (uint32_t(p[1]) << 8) | (uint32_t(p[2]) << 16) | (uint32_t(p[3]) << 24); }
static uint64_t rd64(const uint8_t* p) { return uint64_t(rd32(p)) | (uint64_t(rd32(p + 4)) << 32); }

// ---------------------------------------------------------------------------
// XPRESS Huffman: data is split into 64 KiB output chunks. Each chunk starts
// with 256 bytes holding 512 4-bit code lengths, followed by a bit stream read
// as little-endian 16-bit words (MSB first), interleaved with raw length bytes.
// ---------------------------------------------------------------------------
bool XpressHuffmanDecompress(const uint8_t* in, size_t inSize, uint8_t* out, size_t outSize) {
    const int kMaxBits = 15;
    std::vector<uint16_t> table(1u << kMaxBits); // symbol | (len << 9)
    size_t ip = 0, op = 0;

    while (op < outSize) {
        if (ip + 256 + 4 > inSize) return false;
        // Build canonical code table.
        uint8_t lens[512];
        for (int i = 0; i < 256; i++) { lens[2 * i] = in[ip + i] & 15; lens[2 * i + 1] = in[ip + i] >> 4; }
        ip += 256;
        uint32_t code = 0, filled = 0;
        for (int len = 1; len <= kMaxBits; len++) {
            for (int sym = 0; sym < 512; sym++) {
                if (lens[sym] != len) continue;
                uint32_t span = 1u << (kMaxBits - len);
                uint32_t start = code << (kMaxBits - len);
                if (start + span > table.size()) return false; // over-subscribed
                for (uint32_t k = 0; k < span; k++) table[start + k] = uint16_t(sym | (len << 9));
                filled += span;
                code++;
            }
            code <<= 1;
        }
        if (filled == 0) return false;

        uint32_t bits = (uint32_t(rd16(in + ip)) << 16) | rd16(in + ip + 2);
        ip += 4;
        int extra = 16;
        // Past the end the stream reads as zeros; ip may run over by a word or two at the tail.
        auto refill = [&]() -> bool {
            if (extra < 0) {
                if (ip > inSize + 4) return false;
                uint32_t w = ip + 2 <= inSize ? rd16(in + ip) : 0;
                bits |= w << (-extra);
                ip += 2;
                extra += 16;
            }
            return true;
        };

        size_t chunkEnd = std::min(outSize, op + 65536);
        while (op < chunkEnd) {
            uint16_t e = table[bits >> (32 - kMaxBits)];
            int len = e >> 9, sym = e & 511;
            if (len == 0) return false;
            bits <<= len; extra -= len;
            if (!refill()) return false;
            if (sym < 256) { out[op++] = uint8_t(sym); continue; }

            sym -= 256;
            uint32_t mlen = sym & 15;
            int obits = sym >> 4;
            if (mlen == 15) {
                if (ip >= inSize) return false; // ip > inSize is possible after zero-padded refills
                mlen = in[ip++];
                if (mlen == 255) {
                    if (ip + 2 > inSize) return false;
                    mlen = rd16(in + ip); ip += 2;
                    if (mlen == 0) {
                        if (ip + 4 > inSize) return false;
                        mlen = rd32(in + ip); ip += 4;
                    }
                    if (mlen < 15) return false;
                    mlen -= 15;
                }
                mlen += 15;
            }
            mlen += 3;
            uint32_t offset = obits ? (bits >> (32 - obits)) : 0;
            offset += 1u << obits;
            if (obits) { bits <<= obits; extra -= obits; if (!refill()) return false; }
            if (offset > op || mlen > outSize - op) return false;
            for (uint32_t k = 0; k < mlen; k++, op++) out[op] = out[op - offset]; // overlap is intended
        }
    }
    return true;
}

bool Unwrap(const std::vector<uint8_t>& raw, std::vector<uint8_t>& out, std::string& err) {
    if (raw.size() >= 8 && raw[0] == 'M' && raw[1] == 'A' && raw[2] == 'M') {
        uint8_t type = raw[3] & 0x0F;
        bool hasCrc = raw[3] & 0x80;
        if (type != 4) { err = "Unsupported compression type"; return false; }
        uint32_t size = rd32(&raw[4]);
        if (size < 84 || size > 256u * 1024 * 1024) { err = "Invalid uncompressed size"; return false; }
        size_t off = hasCrc ? 12 : 8;
        if (raw.size() <= off) { err = "Truncated file"; return false; }
        out.assign(size, 0);
        if (!XpressHuffmanDecompress(raw.data() + off, raw.size() - off, out.data(), size)) {
            err = "Could not decompress the file";
            return false;
        }
        return true;
    }
    out = raw;
    return true;
}

std::string Utf16ToUtf8(const uint8_t* p, size_t chars) {
    std::string s;
    for (size_t i = 0; i < chars; i++) {
        uint32_t c = rd16(p + 2 * i);
        if (c == 0) break;
        if (c >= 0xD800 && c < 0xDC00 && i + 1 < chars) {
            uint32_t lo = rd16(p + 2 * (i + 1));
            if (lo >= 0xDC00 && lo < 0xE000) { c = 0x10000 + ((c - 0xD800) << 10) + (lo - 0xDC00); i++; }
        }
        if (c < 0x80) s += char(c);
        else if (c < 0x800) { s += char(0xC0 | (c >> 6)); s += char(0x80 | (c & 63)); }
        else if (c < 0x10000) { s += char(0xE0 | (c >> 12)); s += char(0x80 | ((c >> 6) & 63)); s += char(0x80 | (c & 63)); }
        else { s += char(0xF0 | (c >> 18)); s += char(0x80 | ((c >> 12) & 63)); s += char(0x80 | ((c >> 6) & 63)); s += char(0x80 | (c & 63)); }
    }
    return s;
}

std::string BaseName(const std::string& path) {
    size_t p = path.find_last_of("\\/");
    return p == std::string::npos ? path : path.substr(p + 1);
}

std::string ToUpper(std::string s) {
    for (auto& c : s) if (c >= 'a' && c <= 'z') c = char(c - 32);
    return s;
}

int NameHashMatches(const std::string& fileName, uint32_t hash) {
    std::string u = ToUpper(BaseName(fileName));
    if (u.size() < 13 || u.compare(u.size() - 3, 3, ".PF") != 0 || u[u.size() - 12] != '-') return -1;
    uint32_t v = 0;
    for (size_t i = u.size() - 11; i < u.size() - 3; i++) {
        char c = u[i];
        int d = c >= '0' && c <= '9' ? c - '0' : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
        if (d < 0) return -1;
        v = (v << 4) | uint32_t(d);
    }
    return v == hash ? 1 : 0;
}

bool Parse(const std::vector<uint8_t>& raw, PrefetchFile& pf, std::string& err) {
    pf = PrefetchFile();
    std::vector<uint8_t> buf;
    if (!Unwrap(raw, buf, err)) return false;
    pf.compressed = buf.size() != raw.size() || (raw.size() >= 3 && raw[0] == 'M' && raw[1] == 'A' && raw[2] == 'M');
    const size_t n = buf.size();
    const uint8_t* d = buf.data();
    if (n < 84 + 68 || memcmp(d + 4, "SCCA", 4) != 0) { err = "Not a prefetch file"; return false; }

    pf.version = rd32(d);
    pf.exeName = Utf16ToUtf8(d + 16, 30);
    pf.hash = rd32(d + 76);

    const uint32_t v = pf.version;
    if (v != 17 && v != 23 && v != 26 && v != 30 && v != 31) { err = "Unsupported prefetch version " + std::to_string(v); return false; }

    uint32_t metricsOff = rd32(d + 84), metricsCnt = rd32(d + 88);
    uint32_t namesOff = rd32(d + 100), namesSize = rd32(d + 104);
    uint32_t volOff = rd32(d + 108), volCnt = rd32(d + 112), volSize = rd32(d + 116);

    // Run information
    auto need = [&](size_t end) { return end <= n; };
    if (v == 17) {
        if (!need(148)) { err = "Corrupt prefetch file"; return false; }
        pf.runTimes.push_back(rd64(d + 120));
        pf.runCount = rd32(d + 144);
    } else if (v == 23) {
        if (!need(156)) { err = "Corrupt prefetch file"; return false; }
        pf.runTimes.push_back(rd64(d + 128));
        pf.runCount = rd32(d + 152);
    } else {
        if (!need(212)) { err = "Corrupt prefetch file"; return false; }
        for (int i = 0; i < 8; i++) pf.runTimes.push_back(rd64(d + 128 + 8 * i));
        // Newer Windows 10/11 files use a shorter information block (metrics start at 0x128).
        size_t rcOff = (v >= 30 && metricsOff == 0x128) ? 200 : 208;
        pf.runCount = rd32(d + rcOff);
    }
    pf.runTimes.erase(std::remove(pf.runTimes.begin(), pf.runTimes.end(), 0ULL), pf.runTimes.end());

    // Filename strings + metrics
    if (namesOff > n || namesSize > n - namesOff) { err = "Corrupt filename section"; return false; }
    const size_t mStride = (v == 17) ? 20 : 32;
    if (metricsOff > n || uint64_t(metricsCnt) * mStride > n - metricsOff) { err = "Corrupt metrics section"; return false; }
    for (uint32_t i = 0; i < metricsCnt; i++) {
        const uint8_t* m = d + metricsOff + i * mStride;
        FileMetric fm;
        uint32_t nOff = rd32(m + (v == 17 ? 8 : 12));
        uint32_t nLen = rd32(m + (v == 17 ? 12 : 16));
        if (nOff < namesSize) {
            size_t maxChars = (namesSize - nOff) / 2;
            fm.name = Utf16ToUtf8(d + namesOff + nOff, std::min<size_t>(nLen + 1, maxChars));
        }
        pf.files.push_back(std::move(fm));
    }

    // Volumes
    const size_t vStride = (v == 17) ? 40 : (v >= 30 ? 96 : 104);
    if (volOff > n || volSize > n - volOff || uint64_t(volCnt) * vStride > volSize) volCnt = 0; // tolerate damage
    for (uint32_t i = 0; i < volCnt; i++) {
        const uint8_t* e = d + volOff + i * vStride;
        VolumeInfo vi;
        uint32_t pOff = rd32(e), pLen = rd32(e + 4);
        vi.creationTime = rd64(e + 8);
        vi.serial = rd32(e + 16);
        uint32_t dOff = rd32(e + 28), dCnt = rd32(e + 32);
        if (pOff < volSize && uint64_t(pLen) * 2 <= volSize - pOff) vi.devicePath = Utf16ToUtf8(d + volOff + pOff, pLen);
        // Directory strings: u16 char count, chars, NUL
        size_t p = dOff;
        for (uint32_t k = 0; k < dCnt && p + 2 <= volSize; k++) {
            uint16_t len = rd16(d + volOff + p);
            p += 2;
            if (p + (size_t(len) + 1) * 2 > volSize) break;
            vi.directories.push_back(Utf16ToUtf8(d + volOff + p, len));
            p += (size_t(len) + 1) * 2;
        }
        pf.volumes.push_back(std::move(vi));
    }

    // Process path: header name may be truncated to 29 chars, so match by prefix.
    std::string exeU = ToUpper(pf.exeName);
    for (auto& f : pf.files) {
        std::string b = ToUpper(BaseName(f.name));
        if (!exeU.empty() && b.compare(0, exeU.size(), exeU) == 0 && (b.size() == exeU.size() || exeU.size() >= 29)) {
            pf.processPath = f.name;
            break;
        }
    }
    return true;
}

} // namespace pf
