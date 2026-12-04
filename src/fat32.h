// us-bee - FAT32 formatter core. Header-only and platform independent, so it can be
// tested against dosfstools on Linux. Used for volumes above 32 GB, which the
// built-in Windows formatter refuses to format as FAT32.
#ifndef USBEE_FAT32_H
#define USBEE_FAT32_H

#include <stdint.h>
#include <string.h>
#include <string>
#include <vector>

struct Fat32Params {
    uint64_t totalBytes;      // size of the volume in bytes
    uint64_t hiddenSectors;   // sectors before the partition
    uint32_t bps;             // bytes per sector (512 / 1024 / 2048 / 4096)
    uint32_t volId;           // volume serial number
    std::string label;        // up to 11 ASCII characters, may be empty
    bool full;                // also zero the whole data area
};

static inline void f32put16(uint8_t* p, uint32_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
static inline void f32put32(uint8_t* p, uint32_t v) {
    p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24);
}

static inline std::string Fat32Label(const std::string& in) {
    std::string out;
    for (size_t i = 0; i < in.size() && out.size() < 11; i++) {
        unsigned char c = (unsigned char)in[i];
        if (c >= 'a' && c <= 'z') c = (unsigned char)(c - 32);
        if (c < 0x20 || c > 0x7E || strchr("\"*+,./:;<=>?[\\]|", c)) c = '_';
        out += (char)c;
    }
    while (out.size() < 11) out += ' ';
    return out;
}

// W must provide:  bool put(uint64_t offset, const uint8_t* data, size_t len);
//                  bool zero(uint64_t offset, uint64_t len);
template <class W>
bool Fat32Format(const Fat32Params& P, W& w, std::string& err) {
    const uint32_t bps = P.bps;
    if (bps != 512 && bps != 1024 && bps != 2048 && bps != 4096) { err = "Unsupported sector size."; return false; }
    const uint64_t total = P.totalBytes / bps;
    if (total > 0xFFFFFFFFull) { err = "The volume is too large for FAT32 (limit about 2 TB). Use exFAT or NTFS."; return false; }
    if (total < 4096) { err = "The volume is too small for FAT32."; return false; }

    const uint64_t mb = P.totalBytes / (1024ull * 1024ull);
    uint32_t clusterBytes = mb <= 260 ? 512 : mb <= 8192 ? 4096 : mb <= 16384 ? 8192 : mb <= 32768 ? 16384 : 32768;
    if (clusterBytes < bps) clusterBytes = bps;
    const uint32_t spc = clusterBytes / bps;
    const uint32_t reserved = 32, nfats = 2;

    const uint64_t tmp1 = total - reserved;
    const uint64_t tmp2 = (uint64_t)(bps / 4) * spc + nfats / 2;
    const uint32_t fatSz = (uint32_t)((tmp1 + tmp2 - 1) / tmp2);
    const uint64_t dataSectors = total - reserved - (uint64_t)nfats * fatSz;
    const uint64_t clusters = dataSectors / spc;
    if (clusters < 65525) { err = "The volume is too small for FAT32 (needs at least about 33 MB)."; return false; }
    if (clusters > 0x0FFFFFF5ull) { err = "Too many clusters for FAT32."; return false; }

    std::vector<uint8_t> boot(bps, 0), fsi(bps, 0), sig(bps, 0), fat0(bps, 0), root(bps, 0);
    std::string lab = Fat32Label(P.label);
    bool hasLabel = !P.label.empty();

    uint8_t* b = &boot[0];
    b[0] = 0xEB; b[1] = 0x58; b[2] = 0x90;
    memcpy(b + 3, "MSWIN4.1", 8);
    f32put16(b + 11, bps);
    b[13] = (uint8_t)spc;
    f32put16(b + 14, reserved);
    b[16] = (uint8_t)nfats;
    b[21] = 0xF8;
    f32put16(b + 24, 63);
    f32put16(b + 26, 255);
    f32put32(b + 28, P.hiddenSectors > 0xFFFFFFFFull ? 0xFFFFFFFFu : (uint32_t)P.hiddenSectors);
    f32put32(b + 32, (uint32_t)total);
    f32put32(b + 36, fatSz);
    f32put32(b + 44, 2);          // root directory cluster
    f32put16(b + 48, 1);          // FSInfo sector
    f32put16(b + 50, 6);          // backup boot sector
    b[64] = 0x80;
    b[66] = 0x29;
    f32put32(b + 67, P.volId);
    memcpy(b + 71, hasLabel ? lab.c_str() : "NO NAME    ", 11);
    memcpy(b + 82, "FAT32   ", 8);
    b[510] = 0x55; b[511] = 0xAA;
    b[bps - 2] = 0x55; b[bps - 1] = 0xAA;

    uint8_t* f = &fsi[0];
    f32put32(f + 0, 0x41615252u);
    f32put32(f + 484, 0x61417272u);
    f32put32(f + 488, (uint32_t)(clusters - 1));   // root directory uses cluster 2
    f32put32(f + 492, 3);
    f32put32(f + 508, 0xAA550000u);

    sig[510] = 0x55; sig[511] = 0xAA;
    sig[bps - 2] = 0x55; sig[bps - 1] = 0xAA;

    f32put32(&fat0[0] + 0, 0x0FFFFFF8u);
    f32put32(&fat0[0] + 4, 0xFFFFFFFFu);
    f32put32(&fat0[0] + 8, 0x0FFFFFFFu);

    if (hasLabel) {
        memcpy(&root[0], lab.c_str(), 11);
        root[11] = 0x08;          // volume label attribute
    }

    const uint64_t S = bps;
    if (!w.zero(0, reserved * S)) return false;
    if (!w.put(0 * S, &boot[0], bps) || !w.put(1 * S, &fsi[0], bps) || !w.put(2 * S, &sig[0], bps)) return false;
    if (!w.put(6 * S, &boot[0], bps) || !w.put(7 * S, &fsi[0], bps) || !w.put(8 * S, &sig[0], bps)) return false;

    const uint64_t fatStart = reserved * S, fatBytes = (uint64_t)fatSz * S;
    if (!w.zero(fatStart, fatBytes * nfats)) return false;
    for (uint32_t i = 0; i < nfats; i++)
        if (!w.put(fatStart + i * fatBytes, &fat0[0], bps)) return false;

    const uint64_t dataStart = fatStart + fatBytes * nfats;
    if (!w.zero(dataStart, (uint64_t)spc * S)) return false;
    if (!w.put(dataStart, &root[0], bps)) return false;
    if (P.full) {
        uint64_t after = dataStart + (uint64_t)spc * S;
        if (total * S > after && !w.zero(after, total * S - after)) return false;
    }
    return true;
}

#endif
