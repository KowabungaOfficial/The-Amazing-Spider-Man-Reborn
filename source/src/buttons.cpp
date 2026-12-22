// Button prompts that match the pad (1.11): PlayStation and Nintendo pictures in place of the Xbox ones, and the
// pictures of the buttons the player gave the jobs to (Settings > CONTROLLER).
//
// The game draws its button prompts as glyphs of its two fonts (Main.pkz: Font_Text_01, a 1000x992 DXT5 picture,
// and Font_Title_01, 808x800): "\JUMP\" in a text becomes the glyph of the button bound to the action. The Xbox
// glyphs (coloured and grey A, B, X, Y, LB, RB, LT, RT, Back, Start) are pictures in those fonts' textures.
// The mod knows the two textures when the game fills them (their contents' hash), keeps their pictures, and makes
// copies with other pictures in the button glyphs' places: the PlayStation or Nintendo ones
// (ASMReborn\data\ButtonIcons.asmricons, drawn by tools/buttons/make_button_icons.py) while the pad the game
// reads is one of those (input.cpp, g_padStyle), and in each glyph the picture of the pad's button that does that
// button's job (input.cpp, PadMap). The copy is bound wherever the game binds the font texture, so a prompt
// changes the frame the pad is plugged in or used, or a button is given another job. Game.exe is not changed;
// the game's own glyph table and texts are as they were.
#include "common.h"
#include <vector>
#include <algorithm>
#include <math.h>

namespace {
struct Icon { int style, swap, font, code, x, y, w, h; std::vector<uint8_t> rgba; };
std::vector<Icon> s_icons;
bool s_loaded = false;

// the two font textures, by the hash of their top level as the game fills it (FNV-1a of the DXT5 blocks)
struct FontKind { UINT w, h; uint32_t hash; };
const FontKind kFonts[2] = {{1000, 992, 0x92d74886u}, {808, 800, 0x931447deu}};

CRITICAL_SECTION s_cs;
bool s_csInit = false;
void Lock() { if (!s_csInit) { InitializeCriticalSection(&s_cs); s_csInit = true; } EnterCriticalSection(&s_cs); }
void Unlock() { LeaveCriticalSection(&s_cs); }

struct Known { IDirect3DTexture9* tex; int font; UINT levels; };
std::vector<Known> s_known;                  // the game's font textures now
std::vector<uint8_t> s_dxt[2];               // their top level's blocks
struct Made { int font, style; uint64_t key; IDirect3DTexture9* tex; DWORD used; };
std::vector<Made> s_made;                    // copies made, by font, style and the buttons' jobs (a few kept)
IDirect3DTexture9* volatile s_fast[8] = {};  // the font textures, read without the lock
volatile LONG s_count = 0;                   // s_known.size(), read without the lock
void Fast() {                                // s_fast from s_known (under the lock)
    for (size_t i = 0; i < 8; ++i) s_fast[i] = i < s_known.size() ? s_known[i].tex : nullptr;
}

uint32_t Fnv(const uint8_t* p, size_t n, uint32_t h = 2166136261u) { for (size_t i = 0; i < n; ++i) { h ^= p[i]; h *= 16777619u; } return h; }

// DXT5 (BC3) block to 16 BGRA pixels
void DecodeBlock(const uint8_t* b, uint8_t out[16][4]) {
    uint8_t a[8] = {b[0], b[1]};
    if (a[0] > a[1]) for (int i = 1; i < 7; ++i) a[i + 1] = (uint8_t)(((7 - i) * a[0] + i * a[1]) / 7);
    else { for (int i = 1; i < 5; ++i) a[i + 1] = (uint8_t)(((5 - i) * a[0] + i * a[1]) / 5); a[6] = 0; a[7] = 255; }
    uint64_t ab = 0; for (int i = 0; i < 6; ++i) ab |= (uint64_t)b[2 + i] << (8 * i);
    uint16_t c0 = b[8] | b[9] << 8, c1 = b[10] | b[11] << 8;
    uint8_t c[4][3];
    auto rgb = [](uint16_t v, uint8_t* o) { o[0] = (uint8_t)((v & 31) * 255 / 31); o[1] = (uint8_t)(((v >> 5) & 63) * 255 / 63); o[2] = (uint8_t)((v >> 11) * 255 / 31); };
    rgb(c0, c[0]); rgb(c1, c[1]);
    for (int k = 0; k < 3; ++k) { c[2][k] = (uint8_t)((2 * c[0][k] + c[1][k]) / 3); c[3][k] = (uint8_t)((c[0][k] + 2 * c[1][k]) / 3); }
    uint32_t ci = b[12] | b[13] << 8 | b[14] << 16 | (uint32_t)b[15] << 24;
    for (int i = 0; i < 16; ++i) {
        const uint8_t* cc = c[(ci >> (2 * i)) & 3];
        out[i][0] = cc[0]; out[i][1] = cc[1]; out[i][2] = cc[2];
        out[i][3] = a[(ab >> (3 * i)) & 7];
    }
}

// The glyphs the mod draws over, by slot: 0-8 the coloured A, B, X, Y, LB, RB, LT, RT, Back (the buttons that can
// be given other jobs, input.cpp), 9 Start, 10-13 the grey A, B, X, Y. Their places in each font's picture
// (tools/buttons/glyph_boxes.json): x of the glyph's left edge as drawn, top, x of its right edge, bottom; a glyph
// whose left edge lies right of its right edge is kept a quarter turn clockwise in the picture.
const int kSlots = 14;
const int kCode[kSlots] = {0x601, 0x602, 0x600, 0x603, 0x604, 0x605, 0x606, 0x607, 0x608, 0x609, 0x61e, 0x61f, 0x61d, 0x620};
const short kBox[2][kSlots][4] = {
    {{49, 703, 100, 756}, {0, 767, 51, 820}, {81, 641, 132, 694}, {320, 66, 267, 121}, {100, 581, 56, 638}, {250, 357, 206, 413}, {110, 510, 153, 567}, {63, 211, 107, 280}, {35, 933, 0, 984}, {89, 767, 54, 818}, {323, 65, 376, 118}, {378, 0, 431, 53}, {434, 0, 487, 53}, {379, 65, 432, 118}},
    {{313, 117, 364, 170}, {112, 550, 163, 603}, {355, 0, 406, 53}, {166, 428, 219, 481}, {307, 0, 263, 59}, {50, 754, 105, 798}, {100, 638, 143, 693}, {309, 0, 353, 57}, {241, 494, 206, 545}, {256, 428, 221, 479}, {179, 348, 232, 401}, {266, 176, 319, 229}, {166, 693, 219, 746}, {209, 283, 262, 336}},
};
struct Rect { int x, y, w, h; bool rot; };
Rect BoxOf(int font, int slot) {
    const short* b = kBox[font][slot];
    Rect r; r.rot = b[0] > b[2];
    r.x = r.rot ? b[2] : b[0]; r.w = abs(b[2] - b[0]); r.y = b[1]; r.h = b[3] - b[1];
    return r;
}

// a picture the right way up (BGRA, straight alpha)
struct Pic { int w = 0, h = 0; std::vector<uint8_t> px; };
std::vector<uint8_t> s_base[2];              // the game's picture of each font, decoded (BGRA)
Pic s_pic[3][2][kSlots];                     // the buttons' pictures by style (0 Xbox, from the font), font, slot

// a box of a picture (stride w4 bytes per row, BGRA) the right way up: a turned glyph is turned back a quarter
// turn anticlockwise
Pic Upright(const uint8_t* src, int stride, int x, int y, int w, int h, bool rot) {
    Pic p; p.w = rot ? h : w; p.h = rot ? w : h; p.px.resize((size_t)p.w * p.h * 4);
    for (int uy = 0; uy < p.h; ++uy)
        for (int ux = 0; ux < p.w; ++ux) {
            int sx = rot ? w - 1 - uy : ux, sy = rot ? ux : uy;
            memcpy(&p.px[((size_t)uy * p.w + ux) * 4], src + (size_t)(y + sy) * stride + (size_t)(x + sx) * 4, 4);
        }
    return p;
}

// bilinear sample of a picture, alpha-weighted (colour of see-through pixels does not bleed in)
void Sample(const Pic& p, float fx, float fy, float out[4]) {
    fx -= 0.5f; fy -= 0.5f;
    int x0 = (int)floorf(fx), y0 = (int)floorf(fy);
    float ax = fx - x0, ay = fy - y0;
    float acc[4] = {}, wsum = 0;
    for (int k = 0; k < 4; ++k) {
        int sx = x0 + (k & 1), sy = y0 + (k >> 1);
        float w = ((k & 1) ? ax : 1 - ax) * ((k >> 1) ? ay : 1 - ay);
        if (sx < 0 || sy < 0 || sx >= p.w || sy >= p.h) { wsum += w; continue; }   // outside: see-through
        const uint8_t* q = &p.px[((size_t)sy * p.w + sx) * 4];
        float a = q[3] / 255.f;
        for (int c = 0; c < 3; ++c) acc[c] += q[c] * a * w;
        acc[3] += a * w; wsum += w;
    }
    float a = wsum > 0 ? acc[3] / wsum : 0;
    for (int c = 0; c < 3; ++c) out[c] = acc[3] > 1e-6f ? acc[c] / acc[3] : 0;
    out[3] = a * 255.f;
}

// Puts a picture into a glyph's box of the font's picture: the box is cleared, the picture is fitted into it
// (same proportions, centred) and turned the way the glyph is kept. grey: made grey (a button without a grey
// glyph of its own in a grey glyph's place).
void Paste(std::vector<uint8_t>& img, int font, int slot, const Pic& pic, bool grey) {
    const FontKind& fk = kFonts[font];
    Rect b = BoxOf(font, slot);
    int dw = b.rot ? b.h : b.w, dh = b.rot ? b.w : b.h;          // the box the right way up
    if (pic.w <= 0 || pic.h <= 0 || dw <= 0 || dh <= 0) return;
    float s = (std::min)((float)dw / pic.w, (float)dh / pic.h);
    if (pic.w == dw && pic.h == dh) s = 1.f;
    float tw = pic.w * s, th = pic.h * s, ox = (dw - tw) * 0.5f, oy = (dh - th) * 0.5f;
    for (int uy = 0; uy < dh; ++uy)
        for (int ux = 0; ux < dw; ++ux) {
            float c[4] = {0, 0, 0, 0};
            float fx = (ux + 0.5f - ox) / s, fy = (uy + 0.5f - oy) / s;
            if (fx > -1 && fy > -1 && fx < pic.w + 1 && fy < pic.h + 1) Sample(pic, fx, fy, c);
            if (grey) { float l = 0.114f * c[0] + 0.587f * c[1] + 0.299f * c[2]; l = 70.f + l * 0.75f; c[0] = c[1] = c[2] = l; }
            // the right way up -> as kept: a turned glyph is the upright one a quarter turn clockwise
            int tx = b.rot ? b.w - 1 - uy : ux, ty = b.rot ? ux : uy;
            int px = b.x + tx, py = b.y + ty;
            if (px < 0 || py < 0 || px >= (int)fk.w || py >= (int)fk.h) continue;
            uint8_t* o = &img[((size_t)py * fk.w + px) * 4];
            for (int k = 0; k < 4; ++k) o[k] = (uint8_t)(c[k] < 0 ? 0 : c[k] > 255 ? 255 : c[k] + 0.5f);
        }
}

// the game's picture of a font, decoded once, and the pictures of its buttons
bool Prepare(int font) {
    if (!s_base[font].empty()) return true;
    const FontKind& fk = kFonts[font];
    const std::vector<uint8_t>& src = s_dxt[font];
    UINT bw = (fk.w + 3) / 4, bh = (fk.h + 3) / 4;
    if (src.size() < (size_t)bw * bh * 16) return false;
    std::vector<uint8_t> img((size_t)fk.w * fk.h * 4);
    uint8_t px[16][4];
    for (UINT by = 0; by < bh; ++by)
        for (UINT bx = 0; bx < bw; ++bx) {
            DecodeBlock(&src[((size_t)by * bw + bx) * 16], px);
            for (int i = 0; i < 16; ++i) {
                UINT x = bx * 4 + (i & 3), y = by * 4 + (i >> 2);
                if (x < fk.w && y < fk.h) memcpy(&img[((size_t)y * fk.w + x) * 4], px[i], 4);
            }
        }
    for (int k = 0; k < kSlots; ++k) {
        Rect b = BoxOf(font, k);
        s_pic[0][font][k] = Upright(img.data(), fk.w * 4, b.x, b.y, b.w, b.h, b.rot);
    }
    for (const Icon& ic : s_icons) {
        if (ic.font != font || ic.style < 1 || ic.style > 2 || !(ic.swap == 0 || ic.swap == 2)) continue;
        for (int k = 0; k < kSlots; ++k) {
            if (kCode[k] != ic.code) continue;
            std::vector<uint8_t> bgra(ic.rgba.size());
            for (size_t i = 0; i + 3 < ic.rgba.size(); i += 4) { bgra[i] = ic.rgba[i + 2]; bgra[i + 1] = ic.rgba[i + 1]; bgra[i + 2] = ic.rgba[i]; bgra[i + 3] = ic.rgba[i + 3]; }
            s_pic[ic.style][font][k] = Upright(bgra.data(), ic.w * 4, 0, 0, ic.w, ic.h, BoxOf(font, k).rot);
        }
    }
    s_base[font].swap(img);
    return true;
}

// The copy of a font for a style and the buttons' jobs: each button glyph gets the picture of the pad's button
// that does that button's job now (map, input.cpp PadMap), in the pad's style; then the smaller levels are made
// (colour weighted by alpha, as the edges of glyphs are see-through). This takes 10 to 20 ms, so it is done on a
// thread of its own (one copy at a time) and the finished levels are put in a texture on the render thread; until
// then the font shows the copy used last (or the game's own pictures), for a frame or two. Made on the render thread
// it was a hitch the first time a prompt showed after a pad was plugged in.
struct Job { int font, style; uint64_t key; int map[PAD_MAPPED]; UINT levels; std::vector<std::vector<uint8_t>> lv; int pasted = 0; volatile LONG state = 0; };
std::vector<Job*> s_jobs;                    // 0 waiting, 1 being made, 2 made, 3 failed (under the lock)
HANDLE s_wake = nullptr;
void Build(Job* jb) {
    const FontKind& fk = kFonts[jb->font];
    if (!Prepare(jb->font)) { jb->state = 3; return; }
    std::vector<uint8_t> img = s_base[jb->font];
    for (int k = 0; k < kSlots; ++k) {
        int btn = k < PAD_MAPPED ? k : k >= 10 ? k - 10 : -1;     // the game's button this glyph stands for
        int from = btn < 0 ? k : jb->map[btn];                   // the pad's button that does its job
        int src = k < 10 ? from : from < 4 ? 10 + from : from;   // grey glyph: the grey picture (face buttons only)
        bool grey = k >= 10 && from >= 4;
        if (jb->style == 0 && src == k) continue;                // the game's own picture stays
        const Pic& pic = s_pic[jb->style][jb->font][src].w ? s_pic[jb->style][jb->font][src] : s_pic[0][jb->font][src];
        Paste(img, jb->font, k, pic, grey);
        ++jb->pasted;
    }
    UINT w = fk.w, h = fk.h, n = 0, full = 1;
    for (UINT a = w, b = h; a > 1 || b > 1; a = a > 1 ? a / 2 : 1, b = b > 1 ? b / 2 : 1) ++full;
    n = jb->levels == 0 || jb->levels > full ? full : jb->levels;
    std::vector<uint8_t> cur, next;
    cur.swap(img);
    for (UINT lv = 0; lv < n; ++lv) {
        jb->lv.push_back(cur);
        if (lv + 1 == n) break;
        UINT nw = w > 1 ? w / 2 : 1, nh = h > 1 ? h / 2 : 1;
        next.assign((size_t)nw * nh * 4, 0);
        for (UINT y = 0; y < nh; ++y)
            for (UINT x = 0; x < nw; ++x) {
                unsigned sum[4] = {}, aw = 0;
                for (int k = 0; k < 4; ++k) {
                    UINT sx = (std::min)(w - 1, 2 * x + (k & 1)), sy = (std::min)(h - 1, 2 * y + (k >> 1));
                    const uint8_t* p = &cur[((size_t)sy * w + sx) * 4];
                    for (int c = 0; c < 3; ++c) sum[c] += p[c] * (p[3] + 1);
                    sum[3] += p[3]; aw += p[3] + 1;
                }
                uint8_t* o = &next[((size_t)y * nw + x) * 4];
                for (int c = 0; c < 3; ++c) o[c] = (uint8_t)(sum[c] / aw);
                o[3] = (uint8_t)(sum[3] / 4);
            }
        cur.swap(next); w = nw; h = nh;
    }
    jb->state = 2;
}
DWORD WINAPI Worker(void*) {
    for (;;) {
        WaitForSingleObject(s_wake, INFINITE);
        for (;;) {
            Job* jb = nullptr;
            Lock();
            for (Job* j : s_jobs) if (j->state == 0) { jb = j; j->state = 1; break; }
            Unlock();
            if (!jb) break;
            Build(jb);
        }
    }
}
IDirect3DTexture9* Upload(IDirect3DDevice9* d, Job* jb) {
    const FontKind& fk = kFonts[jb->font];
    IDirect3DTexture9* t = nullptr;
    if (jb->lv.empty() || FAILED(d->CreateTexture(fk.w, fk.h, (UINT)jb->lv.size(), 0, D3DFMT_A8R8G8B8, D3DPOOL_MANAGED, &t, nullptr)) || !t) return nullptr;
    UINT w = fk.w, h = fk.h;
    for (UINT lv = 0; lv < t->GetLevelCount() && lv < jb->lv.size(); ++lv) {
        D3DLOCKED_RECT r;
        if (SUCCEEDED(t->LockRect(lv, &r, nullptr, 0))) {
            for (UINT y = 0; y < h; ++y) memcpy((uint8_t*)r.pBits + (size_t)y * r.Pitch, &jb->lv[lv][(size_t)y * w * 4], (size_t)w * 4);
            t->UnlockRect(lv);
        }
        w = w > 1 ? w / 2 : 1; h = h > 1 ? h / 2 : 1;
    }
    char jobs[PAD_MAPPED * 2 + 1] = {};
    for (int i = 0; i < PAD_MAPPED; ++i) { jobs[2 * i] = (char)('0' + jb->map[i]); jobs[2 * i + 1] = i + 1 < PAD_MAPPED ? ',' : 0; }
    Log("Button prompts: %s pictures made for the %s font (%d glyphs; buttons %s)", jb->style == 1 ? "PlayStation" : jb->style == 2 ? "Nintendo" : "Xbox",
        jb->font ? "title" : "text", jb->pasted, jobs);
    return t;
}
}  // namespace

void ButtonsLoad() {
    if (s_loaded) return;
    s_loaded = true;
    std::wstring p = g_modDir + L"data\\ButtonIcons.asmricons";
    FILE* f = _wfopen(p.c_str(), L"rb");
    if (!f) { Log("Button prompts: no data\\ButtonIcons.asmricons; the game's Xbox pictures stay"); return; }
    char magic[8] = {}; uint32_t n = 0;
    if (fread(magic, 1, 8, f) == 8 && !memcmp(magic, "ASMRBTN1", 8) && fread(&n, 4, 1, f) == 1 && n < 1000) {
        for (uint32_t i = 0; i < n; ++i) {
            uint8_t h8[4]; uint16_t h16[5];
            if (fread(h8, 1, 4, f) != 4 || fread(h16, 2, 5, f) != 5) break;
            Icon ic{h8[0], h8[1], h8[2], h16[0], h16[1], h16[2], h16[3], h16[4], {}};
            if (ic.w > 256 || ic.h > 256 || ic.font > 1 || ic.style < 1 || ic.style > 2) break;
            ic.rgba.resize((size_t)ic.w * ic.h * 4);
            if (fread(ic.rgba.data(), 1, ic.rgba.size(), f) != ic.rgba.size()) break;
            s_icons.push_back(std::move(ic));
        }
    }
    fclose(f);
    Log("Button prompts: %d PlayStation and Nintendo pictures", (int)s_icons.size());
}

// The font textures: DXT5 at their size, filled by the game in one go (its lock of the whole top level)
bool ButtonsCandidate(IDirect3DTexture9* t) {
    D3DSURFACE_DESC d;
    if (!t || FAILED(t->GetLevelDesc(0, &d)) || d.Format != (D3DFORMAT)MAKEFOURCC('D', 'X', 'T', '5')) return false;
    for (const FontKind& k : kFonts) if (d.Width == k.w && d.Height == k.h) return true;
    return false;
}
void ButtonsFilled(IDirect3DTexture9* t, const void* bits, INT pitch) {
    D3DSURFACE_DESC d;
    if (!bits || !t || FAILED(t->GetLevelDesc(0, &d))) return;
    for (int i = 0; i < 2; ++i) {
        const FontKind& k = kFonts[i];
        if (d.Width != k.w || d.Height != k.h) continue;
        UINT bw = (k.w + 3) / 4, bh = (k.h + 3) / 4, row = bw * 16;
        if (pitch < (INT)row) return;
        uint32_t h = 2166136261u;
        for (UINT y = 0; y < bh; ++y) h = Fnv((const uint8_t*)bits + (size_t)y * pitch, row, h);
        if (h != k.hash) { Log("Button prompts: a %ux%u texture that is not the font (%08x)", k.w, k.h, h); return; }
        Lock();
        if (s_dxt[i].empty()) {
            s_dxt[i].resize((size_t)row * bh);
            for (UINT y = 0; y < bh; ++y) memcpy(&s_dxt[i][(size_t)y * row], (const uint8_t*)bits + (size_t)y * pitch, row);
        }
        bool seen = false;
        for (auto& kn : s_known) if (kn.tex == t) seen = true;
        if (!seen) s_known.push_back({t, i, t->GetLevelCount()});
        s_count = (LONG)s_known.size();
        Fast();
        Unlock();
        static int logs = 0;
        if (++logs <= 10) Log("Button prompts: the game's %s font (%p)", i ? "title" : "text", t);
        return;
    }
}
void ButtonsTextureCreated(void* t) {   // a new texture where an old one was
    if (!s_count) return;
    Lock();
    for (size_t i = 0; i < s_known.size(); ++i) if (s_known[i].tex == t) { s_known.erase(s_known.begin() + i); break; }
    s_count = (LONG)s_known.size();
    Fast();
    Unlock();
}
// SetTexture: the font texture becomes the copy with the pad's buttons, in the places of the buttons whose jobs
// they do. The game's own texture stays for an Xbox pad with every button doing its own job.
IDirect3DBaseTexture9* ButtonsSwap(IDirect3DDevice9* d, IDirect3DBaseTexture9* t) {
    if (!t || !s_count) return t;
    bool font = false;
    for (auto& f : s_fast) { IDirect3DBaseTexture9* k = f; if (!k) break; if (k == t) { font = true; break; } }
    if (!font) return t;
    int style = (int)g_padStyle;
    if (style < 0 || style > 2) style = 0;
    uint64_t key = PadMapKey();
    if (style == 0 && key == 0x876543210ull) return t;
    Lock();
    IDirect3DBaseTexture9* out = t;
    for (auto& kn : s_known) {
        if ((IDirect3DBaseTexture9*)kn.tex != t) continue;
        DWORD now = GetTickCount();
        Made* hit = nullptr;
        for (auto& m : s_made) if (m.font == kn.font && m.style == style && m.key == key) { hit = &m; break; }
        if (!hit) {
            Job* jb = nullptr;
            for (Job* j : s_jobs) if (j->font == kn.font && j->style == style && j->key == key) { jb = j; break; }
            if (!jb) {
                jb = new Job();
                jb->font = kn.font; jb->style = style; jb->key = key; jb->levels = kn.levels; PadMap(jb->map);
                s_jobs.push_back(jb);
                if (!s_wake) { s_wake = CreateEventW(nullptr, FALSE, FALSE, nullptr); CreateThread(nullptr, 0, Worker, nullptr, 0, nullptr); }
                SetEvent(s_wake);
            }
            IDirect3DTexture9* made = jb->state == 2 ? Upload(d, jb) : nullptr;
            if (jb->state >= 2) { s_jobs.erase(std::find(s_jobs.begin(), s_jobs.end(), jb)); delete jb; }
            if (!made) {
                // not made yet: the copy used last for this font, if it is of the same style
                Made* last = nullptr;
                for (auto& m : s_made) if (m.font == kn.font && m.style == style && (!last || (int)(m.used - last->used) > 0)) last = &m;
                if (last) out = last->tex;
                break;
            }
            // a few copies per font are kept (changing the buttons in the menu makes one each time): the one used
            // longest ago goes
            int n = 0; size_t old = SIZE_MAX;
            for (size_t i = 0; i < s_made.size(); ++i)
                if (s_made[i].font == kn.font) { ++n; if (old == SIZE_MAX || (int)(s_made[i].used - s_made[old].used) < 0) old = i; }
            if (n >= 6 && old != SIZE_MAX) { s_made[old].tex->Release(); s_made.erase(s_made.begin() + old); }
            s_made.push_back({kn.font, style, key, made, now});
            hit = &s_made.back();
        }
        hit->used = now;
        out = hit->tex;
        break;
    }
    Unlock();
    return out;
}
