// Scan unpacked pkz data for embedded DDS textures (DXT1/3/5, up to 512x512) and print the mod's upload hash.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <ctype.h>
static uint32_t fnv(const uint8_t* p, size_t n, uint32_t h) { for (size_t i = 0; i < n; ++i) { h ^= p[i]; h *= 16777619u; } return h; }
static void name_before(const uint8_t* d, size_t i, char* out) {
    size_t lo = i > 0x120 ? i - 0x120 : 0; out[0] = '?'; out[1] = 0;
    size_t best = 0, bestlen = 0;
    for (size_t k = lo; k < i; ) {
        if (isalpha(d[k])) { size_t e = k; while (e < i && (isalnum(d[e]) || d[e] == '_' || d[e] == '[' || d[e] == ']' || d[e] == '.')) ++e;
            if (e - k >= 4) { best = k; bestlen = e - k; } k = e; } else ++k;
    }
    if (bestlen) { if (bestlen > 90) bestlen = 90; memcpy(out, d + best, bestlen); out[bestlen] = 0; }
}
int main(int argc, char** argv) {
    for (int a = 1; a < argc; ++a) {
        FILE* f = fopen(argv[a], "rb"); if (!f) continue;
        fseek(f, 0, SEEK_END); long n = ftell(f); fseek(f, 0, SEEK_SET);
        uint8_t* d = malloc(n); fread(d, 1, n, f); fclose(f);
        const char* base = strrchr(argv[a], '/'); base = base ? base + 1 : argv[a];
        for (long i = 0; i + 128 < n; ++i) {
            if (memcmp(d + i, "DDS |\0\0\0", 8)) continue;
            uint32_t h, w, mips; memcpy(&h, d + i + 12, 4); memcpy(&w, d + i + 16, 4); memcpy(&mips, d + i + 28, 4);
            if (!mips) mips = 1;
            const uint8_t* cc = d + i + 84; uint32_t fmt; memcpy(&fmt, cc, 4);
            int blk = !memcmp(cc, "DXT1", 4) ? 8 : (!memcmp(cc, "DXT3", 4) || !memcmp(cc, "DXT5", 4)) ? 16 : 0;
            if (!blk || w > 512 || h > 512 || w < 4 || h < 4) continue;
            size_t size = (size_t)(w / 4) * (h / 4) * blk;
            if (i + 128 + (long)size > n) continue;
            char nm[100]; name_before(d, i, nm);
            printf("%s\t%ux%u\t%.4s\tmips %u", nm, w, h, cc, mips);
            uint32_t lv[2] = {mips, 1};
            for (int k = 0; k < (mips == 1 ? 1 : 2); ++k) {
                uint32_t hdr[4] = {w, h, fmt, lv[k]};
                uint32_t hh = fnv((uint8_t*)hdr, 16, 2166136261u);
                hh = fnv(d + i + 128, size, hh); if (!hh) hh = 1;
                printf("\t%u:%08x", lv[k], hh);
            }
            printf("\t%s\t0x%lx\n", base, i);
        }
        free(d);
    }
    return 0;
}
