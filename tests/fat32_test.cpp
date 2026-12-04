// Formats sparse image files with the us-bee FAT32 core so they can be checked with fsck.fat.
// usage: fat32_test <image> <size-GiB> <bytes-per-sector> <label|-> <full 0/1>
#include "../src/fat32.h"
#include <stdio.h>
#include <stdlib.h>
#include <fcntl.h>
#include <unistd.h>

struct FileWriter {
    int fd;
    bool put(uint64_t off, const uint8_t* d, size_t n) { return pwrite(fd, d, n, (off_t)off) == (ssize_t)n; }
    bool zero(uint64_t off, uint64_t len) {
        static std::vector<uint8_t> z(1 << 20, 0);
        while (len) {
            size_t n = len > z.size() ? z.size() : (size_t)len;
            if (pwrite(fd, &z[0], n, (off_t)off) != (ssize_t)n) return false;
            off += n; len -= n;
        }
        return true;
    }
};

int main(int argc, char** argv) {
    if (argc < 6) { fprintf(stderr, "usage: %s image GiB bps label|- full\n", argv[0]); return 2; }
    uint64_t bytes = strtoull(argv[2], 0, 10) * 1024ull * 1024ull * 1024ull;
    int fd = open(argv[1], O_CREAT | O_RDWR | O_TRUNC, 0644);
    if (fd < 0 || ftruncate(fd, (off_t)bytes) != 0) { perror("image"); return 2; }
    FileWriter w = { fd };
    Fat32Params P;
    P.totalBytes = bytes; P.hiddenSectors = 2048; P.bps = (uint32_t)atoi(argv[3]);
    P.volId = 0x1234ABCD; P.label = (argv[4][0] == '-') ? "" : argv[4]; P.full = atoi(argv[5]) != 0;
    std::string err;
    if (!Fat32Format(P, w, err)) { fprintf(stderr, "FAIL: %s\n", err.c_str()); return 1; }
    close(fd);
    return 0;
}
