#include <3ds.h>
#include <citro3d.h>
#include <libgte.h>
#include <libgpu.h>
#include <libgs.h>
#include <libpress.h>
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "pal_gte_fast.h"

extern const u8 vshader_shbin[];
extern const u32 vshader_shbin_size;

/* -------------------------------------------------------------------------
 * PS1 Virtual VRAM (1024 x 512 x 16-bit)
 * ------------------------------------------------------------------------- */
static u16 sVram[1024 * 512] __attribute__((aligned(4)));
static u16 sVramBlockNz[64];
static u32 sVramGen = 1;

static inline u16 vram_get(int x, int y)
{
    return sVram[((y & 511) << 10) | (x & 1023)];
}

static inline void vram_set(int x, int y, u16 val)
{
    sVram[((y & 511) << 10) | (x & 1023)] = val;
}

static inline void mark_vram_blocks_nz(int x, int y, int w, int h)
{
    if (w <= 0 || h <= 0) return;
    if (x >= 0 && y >= 0 && x + w <= 1024 && y + h <= 512) {
        int c0 = x >> 6;
        int c1 = (x + w - 1) >> 6;
        int r0 = y >> 3;
        int r1 = (y + h - 1) >> 3;
        u16 mask = (u16)(((2U << c1) - 1U) & ~((1U << c0) - 1U));
        for (int r = r0; r <= r1; r++) {
            sVramBlockNz[r] |= mask;
        }
    } else if (y >= 0 && y + h <= 512) {
        int r0 = y >> 3;
        int r1 = (y + h - 1) >> 3;
        for (int r = r0; r <= r1; r++) {
            sVramBlockNz[r] = 0xFFFFU;
        }
    } else {
        memset(sVramBlockNz, 0xFF, sizeof(sVramBlockNz));
    }
}

/* -------------------------------------------------------------------------
 * Pica200 / citro3d State & Texture Cache
 * ------------------------------------------------------------------------- */
typedef struct {
    float x, y;
    u8    r, g, b, a;
    float u, v;
} GfxVtx;

#define VBO_MAX_VERTS 16384

static bool sC3dReady = false;
static C3D_RenderTarget *sTopTarget = NULL;
static DVLB_s *sVshaderDvlb = NULL;
static shaderProgram_s sShaderProg;
static int sProjLoc = -1;
static C3D_Mtx sOrthoProj;
static C3D_TexEnv sTevColorOnly;
static C3D_TexEnv sTevTextured;
static GfxVtx *sVboBufs[2] = { NULL, NULL };
static C3D_BufInfo sVboBufInfo[2];
static int sVboIdx = 0;

static u16 sPsxTo5551[65536];
static bool sPsxLutReady = false;

static void init_psx5551_lut(void)
{
    if (sPsxLutReady) return;
    sPsxLutReady = true;
    sPsxTo5551[0] = 0;
    for (u32 c = 1; c < 65536U; c++) {
        sPsxTo5551[c] = (u16)(((c & 0x001FU) << 11) | ((c & 0x03E0U) << 1) | ((c & 0x7C00U) >> 9) | 1U);
    }
}

static inline u16 psx16_to_5551(u16 c)
{
    return sPsxTo5551[c];
}

static inline u32 psx32_to_5551(u32 p)
{
    return (u32)sPsxTo5551[p & 0xFFFFU] | ((u32)sPsxTo5551[p >> 16] << 16);
}

static const u8 kMorton8x8[8][8] = {
    {  0,  1,  4,  5, 16, 17, 20, 21 },
    {  2,  3,  6,  7, 18, 19, 22, 23 },
    {  8,  9, 12, 13, 24, 25, 28, 29 },
    { 10, 11, 14, 15, 26, 27, 30, 31 },
    { 32, 33, 36, 37, 48, 49, 52, 53 },
    { 34, 35, 38, 39, 50, 51, 54, 55 },
    { 40, 41, 44, 45, 56, 57, 60, 61 },
    { 42, 43, 46, 47, 58, 59, 62, 63 }
};

static const u8 kRowBase32[8] = { 0, 1, 4, 5, 16, 17, 20, 21 };

#define TEX_CACHE_SIZE 96
#define TEX_HASH_SIZE  256

typedef struct {
    bool    used;
    bool    dirty;
    bool    has_clut;
    bool    all_zero;
    bool    zero_tiles_valid;
    u16     tpage;
    u16     clut;
    u8      u0, v0;
    u16     w, h;
    u16     tex_w, tex_h;
    u16     px0, py0, px1, py1;
    u16     cx0, cy0, cx1, cy1;
    s16     hash_next;
    u32     vram_gen;
    u32     last_used;
    float   inv_tw, inv_th;
    u32     zero_tiles[32];
    C3D_Tex tex;
} TexCacheEntry;

static TexCacheEntry sTexCache[TEX_CACHE_SIZE];
static u8 sActiveSlots[TEX_CACHE_SIZE];
static bool sInActiveList[TEX_CACHE_SIZE];
static int sActiveSlotCount = 0;
static s16 sTexHash[TEX_HASH_SIZE];
static bool sTexHashInit = false;
static u32 sFrameCounter = 1;

static void ensure_tex_hash(void)
{
    if (sTexHashInit) return;
    sTexHashInit = true;
    for (int i = 0; i < TEX_HASH_SIZE; i++) {
        sTexHash[i] = -1;
    }
    for (int i = 0; i < TEX_CACHE_SIZE; i++) {
        sTexCache[i].hash_next = -1;
    }
}

static inline u32 tex_hash_key(u16 tpage, u16 clut, u8 u0, u8 v0, u16 w, u16 h)
{
    u32 k = ((u32)tpage << 16) | (u32)clut;
    k ^= ((u32)u0 << 24) | ((u32)v0 << 16) | ((u32)w << 8) | (u32)h;
    k *= 0x9E3779B1U;
    return (k >> 24) & (TEX_HASH_SIZE - 1);
}

static void tex_hash_remove(int slot)
{
    TexCacheEntry *e = &sTexCache[slot];
    u32 hkey = tex_hash_key(e->tpage, e->clut, e->u0, e->v0, e->w, e->h);
    s16 *pp = &sTexHash[hkey];
    while (*pp >= 0) {
        if (*pp == slot) {
            *pp = e->hash_next;
            e->hash_next = -1;
            return;
        }
        pp = &sTexCache[*pp].hash_next;
    }
}

static void invalidate_vram_rect_ex(int x, int y, int w, int h, bool is_zero_clear)
{
    if (w <= 0 || h <= 0) return;
    int rx0 = x;
    int ry0 = y;
    int rx1 = x + w - 1;
    int ry1 = y + h - 1;
    bool wraps = (rx0 < 0 || ry0 < 0 || rx1 >= 1024 || ry1 >= 512);

    for (int idx = 0; idx < sActiveSlotCount; idx++) {
        TexCacheEntry *e = &sTexCache[sActiveSlots[idx]];
        if (!e->used || e->dirty) continue;
        if (is_zero_clear && e->all_zero && !e->has_clut) continue;
        if (wraps || e->px1 >= 1024 || e->py1 >= 512 || (e->has_clut && e->cx1 >= 1024)) {
            e->dirty = true;
            continue;
        }
        if (rx0 <= e->px1 && rx1 >= e->px0 && ry0 <= e->py1 && ry1 >= e->py0) {
            e->dirty = true;
            continue;
        }
        if (e->has_clut && rx0 <= e->cx1 && rx1 >= e->cx0 && ry0 <= e->cy1 && ry1 >= e->cy0) {
            e->dirty = true;
        }
    }
}

static inline void invalidate_vram_rect(int x, int y, int w, int h)
{
    invalidate_vram_rect_ex(x, y, w, h, false);
}

static void ensure_c3d_init(void)
{
    if (sC3dReady) return;
    sC3dReady = true;

    ensure_tex_hash();
    gte_ensure_sin_lut();
    init_psx5551_lut();

    sTopTarget = C3D_RenderTargetCreate(240, 400, GPU_RB_RGBA8, -1);
    C3D_RenderTargetSetOutput(sTopTarget, GFX_TOP, GFX_LEFT,
        GX_TRANSFER_FLIP_VERT(0) | GX_TRANSFER_OUT_TILED(0) | GX_TRANSFER_RAW_COPY(0) |
        GX_TRANSFER_IN_FORMAT(GX_TRANSFER_FMT_RGBA8) | GX_TRANSFER_OUT_FORMAT(GX_TRANSFER_FMT_RGB8) |
        GX_TRANSFER_SCALING(GX_TRANSFER_SCALE_NO));

    sVshaderDvlb = DVLB_ParseFile((u32 *)vshader_shbin, vshader_shbin_size);
    shaderProgramInit(&sShaderProg);
    shaderProgramSetVsh(&sShaderProg, &sVshaderDvlb->DVLE[0]);
    sProjLoc = shaderInstanceGetUniformLocation(sShaderProg.vertexShader, "projection");

    Mtx_OrthoTilt(&sOrthoProj, -40.0f, 360.0f, 240.0f, 0.0f, -1.0f, 1.0f, true);

    C3D_TexEnvInit(&sTevColorOnly);
    C3D_TexEnvSrc(&sTevColorOnly, C3D_Both, GPU_PRIMARY_COLOR, 0, 0);
    C3D_TexEnvFunc(&sTevColorOnly, C3D_Both, GPU_REPLACE);

    C3D_TexEnvInit(&sTevTextured);
    C3D_TexEnvSrc(&sTevTextured, C3D_Both, GPU_TEXTURE0, GPU_PRIMARY_COLOR, 0);
    C3D_TexEnvFunc(&sTevTextured, C3D_Both, GPU_MODULATE);

    for (int i = 0; i < 2; i++) {
        sVboBufs[i] = (GfxVtx *)linearAlloc(VBO_MAX_VERTS * sizeof(GfxVtx));
        BufInfo_Init(&sVboBufInfo[i]);
        BufInfo_Add(&sVboBufInfo[i], sVboBufs[i], sizeof(GfxVtx), 3, 0x210);
    }
}

static u16 next_pow2(u16 v)
{
    u16 p = 8;
    while (p < v && p < 512) p <<= 1;
    return p;
}

#ifdef TEST_AUTO_FMV
static u32 sProfTexHits = 0;
static u32 sProfTexMisses = 0;
static u32 sProfTexAllocs = 0;
static u64 sProfTexMissTicks = 0;
static u64 sProfTexInitTicks = 0;
static u64 sProfObj4Ticks = 0;
static u32 sProfObj4Calls = 0;
static u32 sProfObj4Prims = 0;
static u32 sProfObj4LitCalls = 0;
static u64 sProfLoadImgTicks = 0;
static u32 sProfLoadImgCalls = 0;
static u64 sProfMoveImgTicks = 0;
static u32 sProfMoveImgCalls = 0;
static u64 sProfClearImgTicks = 0;
static u32 sProfClearImgCalls = 0;
static u64 sProfStoreImgTicks = 0;
static u32 sProfStoreImgCalls = 0;
static u64 sProfSortSprTicks = 0;
static u32 sProfSortSprCalls = 0;
static u64 sProfSwapTicks = 0;
static u32 sProfSwapCalls = 0;
static u32 sProfDispBufDraws = 0;

typedef struct {
    char op;
    short x, y, w, h;
    u32 count;
} ProfImgRegion;

#define PROF_IMG_REGIONS_MAX 12
static ProfImgRegion sProfImgRegions[PROF_IMG_REGIONS_MAX];
static int sProfImgRegionCount = 0;
static u32 sProfImgRegionOverflow = 0;

static void record_prof_img_region(char op, short x, short y, short w, short h)
{
    for (int i = 0; i < sProfImgRegionCount; i++) {
        if (sProfImgRegions[i].op == op &&
            sProfImgRegions[i].x == x && sProfImgRegions[i].y == y &&
            sProfImgRegions[i].w == w && sProfImgRegions[i].h == h) {
            sProfImgRegions[i].count++;
            return;
        }
    }
    if (sProfImgRegionCount < PROF_IMG_REGIONS_MAX) {
        ProfImgRegion *r = &sProfImgRegions[sProfImgRegionCount++];
        r->op = op; r->x = x; r->y = y; r->w = w; r->h = h; r->count = 1;
    } else {
        sProfImgRegionOverflow++;
    }
}

extern u64 gProfVsyncTicks;
extern u64 gProfVsyncPumpTicks;
extern u64 gProfVsyncVblTicks;
extern u64 gProfVsyncCbTicks;
extern u32 gProfVsyncCalls;
extern u64 gProfCdPumpAllTicks;
extern u64 gProfCdPumpXaTicks;
extern u64 gProfCdPumpAudioTicks;
extern u64 gProfCdPollTicks;
extern u32 gProfCdPumpCalls;
extern u32 gProfCdPollCalls;
extern unsigned long gProfGteRtpCalls;
extern unsigned long gProfGteNclip3Calls;
extern unsigned long gProfGteRotMtxCalls;
extern unsigned long gProfGteCompMtxCalls;
extern unsigned long gProfGteMulMtxCalls;
extern unsigned long gProfGteApplyMtxCalls;
extern unsigned long gProfGteApplyRotLVCalls;
extern unsigned long gProfGteTrigCalls;
extern unsigned long gProfGteSqrtCalls;
extern u64 gProfGteRotMtxTicks;
extern u64 gProfGteCompMtxTicks;
extern u64 gProfNitrbsTicks;
extern u64 gProfMdecTicks;
extern u64 gProfMdecWaitTicks;
extern u64 gProfMdecWorkerTicks;
extern u32 gProfMdecMbs;
extern u32 gProfMdecBlocks;
extern u32 gProfMdecDcBlocks;
extern u64 gProfPadTicks;

static void reset_prof_stats(void)
{
    sProfTexHits = 0;
    sProfTexMisses = 0;
    sProfTexAllocs = 0;
    sProfTexMissTicks = 0;
    sProfTexInitTicks = 0;
    sProfObj4Ticks = 0;
    sProfObj4Calls = 0;
    sProfObj4Prims = 0;
    sProfObj4LitCalls = 0;
    sProfLoadImgTicks = 0;
    sProfLoadImgCalls = 0;
    sProfMoveImgTicks = 0;
    sProfMoveImgCalls = 0;
    sProfClearImgTicks = 0;
    sProfClearImgCalls = 0;
    sProfStoreImgTicks = 0;
    sProfStoreImgCalls = 0;
    sProfSortSprTicks = 0;
    sProfSortSprCalls = 0;
    sProfSwapTicks = 0;
    sProfSwapCalls = 0;
    sProfDispBufDraws = 0;
    sProfImgRegionCount = 0;
    sProfImgRegionOverflow = 0;
    gProfVsyncTicks = 0;
    gProfVsyncPumpTicks = 0;
    gProfVsyncVblTicks = 0;
    gProfVsyncCbTicks = 0;
    gProfVsyncCalls = 0;
    gProfCdPumpAllTicks = 0;
    gProfCdPumpXaTicks = 0;
    gProfCdPumpAudioTicks = 0;
    gProfCdPollTicks = 0;
    gProfCdPumpCalls = 0;
    gProfCdPollCalls = 0;
    gProfGteRtpCalls = 0;
    gProfGteNclip3Calls = 0;
    gProfGteRotMtxCalls = 0;
    gProfGteCompMtxCalls = 0;
    gProfGteMulMtxCalls = 0;
    gProfGteApplyMtxCalls = 0;
    gProfGteApplyRotLVCalls = 0;
    gProfGteTrigCalls = 0;
    gProfGteSqrtCalls = 0;
    gProfGteRotMtxTicks = 0;
    gProfGteCompMtxTicks = 0;
    gProfNitrbsTicks = 0;
    gProfMdecTicks = 0;
    gProfMdecWaitTicks = 0;
    gProfMdecWorkerTicks = 0;
    gProfMdecMbs = 0;
    gProfMdecBlocks = 0;
    gProfMdecDcBlocks = 0;
    gProfPadTicks = 0;
}
#endif

static inline bool get_zero_tile_bit(const TexCacheEntry *e, u32 tile_idx)
{
    return ((e->zero_tiles[tile_idx >> 5] >> (tile_idx & 31)) & 1U) != 0;
}

static inline void set_zero_tile_bit(u32 *zero_tiles, u32 tile_idx, bool is_zero)
{
    if (is_zero) {
        zero_tiles[tile_idx >> 5] |= (1U << (tile_idx & 31));
    } else {
        zero_tiles[tile_idx >> 5] &= ~(1U << (tile_idx & 31));
    }
}

static C3D_Tex *get_psx_texture(u16 tpage, u16 clut, u8 u0, u8 v0, u16 w, u16 h,
                                float *out_inv_tw, float *out_inv_th)
{
    if (!sTexHashInit) ensure_tex_hash();

    if (w == 0) w = 1;
    if (h == 0) h = 1;
    if (w > 256) w = 256;
    if (h > 256) h = 256;

    int tp = (tpage >> 7) & 3;
    u16 effective_clut = (tp >= 2) ? 0 : clut;
    u32 hkey = tex_hash_key(tpage, effective_clut, u0, v0, w, h);

    int match_slot = -1;
    for (s16 idx = sTexHash[hkey]; idx >= 0; idx = sTexCache[idx].hash_next) {
        TexCacheEntry *e = &sTexCache[idx];
        if (e->used &&
            e->tpage == tpage && e->clut == effective_clut &&
            e->u0 == u0 && e->v0 == v0 && e->w == w && e->h == h) {
            if (!e->dirty) {
                e->last_used = sFrameCounter;
                *out_inv_tw = e->inv_tw;
                *out_inv_th = e->inv_th;
#ifdef TEST_AUTO_FMV
                sProfTexHits++;
#endif
                return &e->tex;
            }
            match_slot = idx;
            break;
        }
    }
#ifdef TEST_AUTO_FMV
    sProfTexMisses++;
    u64 miss_t0 = svcGetSystemTick();
#endif

    int slot = match_slot;
    if (slot < 0) {
        slot = 0;
        u32 oldest = 0xFFFFFFFFU;
        for (int i = 0; i < TEX_CACHE_SIZE; i++) {
            if (!sTexCache[i].used) {
                slot = i;
                break;
            }
            if (sTexCache[i].last_used < oldest) {
                oldest = sTexCache[i].last_used;
                slot = i;
            }
        }
        if (sTexCache[slot].used) {
            tex_hash_remove(slot);
        }
    }

    TexCacheEntry *e = &sTexCache[slot];
    u16 tw = next_pow2(w);
    u16 th = next_pow2(h);
    bool same_entry = (match_slot >= 0) && e->used && (e->tex_w == tw) && (e->tex_h == th);
    if (!same_entry) {
        e->zero_tiles_valid = false;
    }
    if (!e->used || e->tex_w != tw || e->tex_h != th) {
#ifdef TEST_AUTO_FMV
        u64 init_t0 = svcGetSystemTick();
#endif
        if (e->used) {
            C3D_TexDelete(&e->tex);
            e->used = false;
        }
        if (!C3D_TexInit(&e->tex, tw, th, GPU_RGBA5551)) {
            if (match_slot >= 0) {
                tex_hash_remove(slot);
            }
#ifdef TEST_AUTO_FMV
            sProfTexInitTicks += (svcGetSystemTick() - init_t0);
            sProfTexMissTicks += (svcGetSystemTick() - miss_t0);
#endif
            return NULL;
        }
#ifdef TEST_AUTO_FMV
        sProfTexInitTicks += (svcGetSystemTick() - init_t0);
        sProfTexAllocs++;
#endif
        C3D_TexSetFilter(&e->tex, GPU_NEAREST, GPU_NEAREST);
        C3D_TexSetWrap(&e->tex, GPU_CLAMP_TO_EDGE, GPU_CLAMP_TO_EDGE);
        e->inv_tw = 1.0f / (float)tw;
        e->inv_th = 1.0f / (float)th;
    }

    int tpage_x = (tpage & 0x0F) << 6;
    int tpage_y = ((tpage >> 4) & 1) << 8;
    int clut_x = (effective_clut & 0x3F) << 4;
    int clut_y = (effective_clut >> 6) & 0x1FF;

    u16 pal[256];
    if (tp == 0) {
        const u16 *cptr = &sVram[((size_t)clut_y << 10) + clut_x];
        for (int i = 0; i < 16; i++) {
            pal[i] = psx16_to_5551(cptr[i]);
        }
    } else if (tp == 1) {
        if (clut_x + 256 <= 1024) {
            const u16 *cptr = &sVram[((size_t)clut_y << 10) + clut_x];
            for (int i = 0; i < 256; i++) {
                pal[i] = psx16_to_5551(cptr[i]);
            }
        } else {
            for (int i = 0; i < 256; i++) {
                pal[i] = psx16_to_5551(vram_get(clut_x + i, clut_y));
            }
        }
    }

    u16 *dst = (u16 *)e->tex.data;
    u32 tiles_x = tw >> 3;
    u32 tiles_y = th >> 3;
    u32 nz32 = 0;
    u16 nz16 = 0;

    for (u32 ty = 0; ty < tiles_y; ty++) {
        u16 base_py = (u16)(ty << 3);
        if (base_py >= h) {
            if (!e->zero_tiles_valid) {
                memset(dst + (ty * tiles_x << 6), 0, (size_t)tiles_x * 128U);
                for (u32 tx = 0; tx < tiles_x; tx++) {
                    set_zero_tile_bit(e->zero_tiles, ty * tiles_x + tx, true);
                }
            }
            continue;
        }
        bool full_y = ((u32)base_py + 8U <= h);
        for (u32 tx = 0; tx < tiles_x; tx++) {
            u32 tile_idx = ty * tiles_x + tx;
            u16 *tile = dst + (tile_idx << 6);
            u16 base_px = (u16)(tx << 3);
            if (base_px >= w) {
                if (!e->zero_tiles_valid) {
                    memset(tile, 0, 128);
                    set_zero_tile_bit(e->zero_tiles, tile_idx, true);
                }
                continue;
            }
            bool full_tile = full_y && ((u32)base_px + 8U <= w);
            if (full_tile) {
                u32 *tile32 = (u32 *)tile;
                if (tp == 0 && (tpage_x + ((u0 + base_px + 7) >> 2) < 1024)) {
                    int vx_base = tpage_x + ((u0 + base_px) >> 2);
                    int shift = (u0 & 3) * 4;
                    u32 tile_nz = 0;
                    if (shift == 0) {
                        for (int ly = 0; ly < 8; ly++) {
                            const u16 *wp = &sVram[((size_t)((tpage_y + v0 + base_py + ly) & 511) << 10) + vx_base];
                            u16 w0 = wp[0];
                            u16 w1 = wp[1];
                            u32 p01 = (u32)pal[w0 & 0xFU] | ((u32)pal[(w0 >> 4) & 0xFU] << 16);
                            u32 p23 = (u32)pal[(w0 >> 8) & 0xFU] | ((u32)pal[w0 >> 12] << 16);
                            u32 p45 = (u32)pal[w1 & 0xFU] | ((u32)pal[(w1 >> 4) & 0xFU] << 16);
                            u32 p67 = (u32)pal[(w1 >> 8) & 0xFU] | ((u32)pal[w1 >> 12] << 16);
                            int rb = kRowBase32[ly];
                            tile32[rb + 0] = p01;
                            tile32[rb + 2] = p23;
                            tile32[rb + 8] = p45;
                            tile32[rb + 10] = p67;
                            tile_nz |= p01 | p23 | p45 | p67;
                        }
                    } else {
                        for (int ly = 0; ly < 8; ly++) {
                            const u16 *wp = &sVram[((size_t)((tpage_y + v0 + base_py + ly) & 511) << 10) + vx_base];
                            u32 b0 = ((u32)wp[0] | ((u32)wp[1] << 16)) >> shift;
                            u32 b1 = ((u32)wp[1] | ((u32)wp[2] << 16)) >> shift;
                            u32 p01 = (u32)pal[b0 & 0xFU] | ((u32)pal[(b0 >> 4) & 0xFU] << 16);
                            u32 p23 = (u32)pal[(b0 >> 8) & 0xFU] | ((u32)pal[(b0 >> 12) & 0xFU] << 16);
                            u32 p45 = (u32)pal[b1 & 0xFU] | ((u32)pal[(b1 >> 4) & 0xFU] << 16);
                            u32 p67 = (u32)pal[(b1 >> 8) & 0xFU] | ((u32)pal[(b1 >> 12) & 0xFU] << 16);
                            int rb = kRowBase32[ly];
                            tile32[rb + 0] = p01;
                            tile32[rb + 2] = p23;
                            tile32[rb + 8] = p45;
                            tile32[rb + 10] = p67;
                            tile_nz |= p01 | p23 | p45 | p67;
                        }
                    }
                    nz32 |= tile_nz;
                    set_zero_tile_bit(e->zero_tiles, tile_idx, tile_nz == 0);
                    continue;
                } else if (tp == 1 && (tpage_x + ((u0 + base_px + 7) >> 1) < 1024)) {
                    int vx_base = tpage_x + ((u0 + base_px) >> 1);
                    u32 tile_nz = 0;
                    if ((u0 & 1) == 0) {
                        for (int ly = 0; ly < 8; ly++) {
                            const u16 *wp = &sVram[((size_t)((tpage_y + v0 + base_py + ly) & 511) << 10) + vx_base];
                            u16 w0 = wp[0], w1 = wp[1], w2 = wp[2], w3 = wp[3];
                            u32 p01 = (u32)pal[w0 & 0xFFU] | ((u32)pal[w0 >> 8] << 16);
                            u32 p23 = (u32)pal[w1 & 0xFFU] | ((u32)pal[w1 >> 8] << 16);
                            u32 p45 = (u32)pal[w2 & 0xFFU] | ((u32)pal[w2 >> 8] << 16);
                            u32 p67 = (u32)pal[w3 & 0xFFU] | ((u32)pal[w3 >> 8] << 16);
                            int rb = kRowBase32[ly];
                            tile32[rb + 0] = p01;
                            tile32[rb + 2] = p23;
                            tile32[rb + 8] = p45;
                            tile32[rb + 10] = p67;
                            tile_nz |= p01 | p23 | p45 | p67;
                        }
                    } else {
                        for (int ly = 0; ly < 8; ly++) {
                            const u16 *wp = &sVram[((size_t)((tpage_y + v0 + base_py + ly) & 511) << 10) + vx_base];
                            u32 p01 = (u32)pal[wp[0] >> 8] | ((u32)pal[wp[1] & 0xFFU] << 16);
                            u32 p23 = (u32)pal[wp[1] >> 8] | ((u32)pal[wp[2] & 0xFFU] << 16);
                            u32 p45 = (u32)pal[wp[2] >> 8] | ((u32)pal[wp[3] & 0xFFU] << 16);
                            u32 p67 = (u32)pal[wp[3] >> 8] | ((u32)pal[wp[4] & 0xFFU] << 16);
                            int rb = kRowBase32[ly];
                            tile32[rb + 0] = p01;
                            tile32[rb + 2] = p23;
                            tile32[rb + 8] = p45;
                            tile32[rb + 10] = p67;
                            tile_nz |= p01 | p23 | p45 | p67;
                        }
                    }
                    nz32 |= tile_nz;
                    set_zero_tile_bit(e->zero_tiles, tile_idx, tile_nz == 0);
                    continue;
                } else if (tp >= 2 && (tpage_x + u0 + base_px + 7 < 1024)) {
                    int vx_base = tpage_x + u0 + base_px;
                    bool was_zero = e->zero_tiles_valid && get_zero_tile_bit(e, tile_idx);
                    u32 tile_nz = 0;
                    if ((vx_base & 1) == 0) {
                        if (was_zero) {
                            int vy0 = (tpage_y + v0 + base_py) & 511;
                            u16 col_mask = (u16)(((vx_base & 63) <= 56)
                                                 ? (1U << (vx_base >> 6))
                                                 : (3U << (vx_base >> 6)));
                            u16 blk_nz = sVramBlockNz[vy0 >> 3] & col_mask;
                            if (vy0 & 7) {
                                blk_nz |= sVramBlockNz[((vy0 + 7) & 511) >> 3] & col_mask;
                            }
                            if (blk_nz == 0) {
                                continue;
                            }
                            u32 any_nz = 0;
                            for (int ly = 0; ly < 8; ly++) {
                                const u32 *row32 = (const u32 *)&sVram[((size_t)((tpage_y + v0 + base_py + ly) & 511) << 10) + vx_base];
                                any_nz |= row32[0] | row32[1] | row32[2] | row32[3];
                            }
                            if (any_nz == 0) {
                                continue;
                            }
                        }
                        for (int ly = 0; ly < 8; ly++) {
                            const u32 *row32 = (const u32 *)&sVram[((size_t)((tpage_y + v0 + base_py + ly) & 511) << 10) + vx_base];
                            u32 r0 = row32[0], r1 = row32[1], r2 = row32[2], r3 = row32[3];
                            u32 rnz = r0 | r1 | r2 | r3;
                            int rb = kRowBase32[ly];
                            if (rnz == 0) {
                                tile32[rb + 0] = 0;
                                tile32[rb + 2] = 0;
                                tile32[rb + 8] = 0;
                                tile32[rb + 10] = 0;
                            } else {
                                tile_nz |= rnz;
                                tile32[rb + 0] = psx32_to_5551(r0);
                                tile32[rb + 2] = psx32_to_5551(r1);
                                tile32[rb + 8] = psx32_to_5551(r2);
                                tile32[rb + 10] = psx32_to_5551(r3);
                            }
                        }
                    } else {
                        for (int ly = 0; ly < 8; ly++) {
                            const u16 *wp = &sVram[((size_t)((tpage_y + v0 + base_py + ly) & 511) << 10) + vx_base];
                            u32 p01 = psx32_to_5551((u32)wp[0] | ((u32)wp[1] << 16));
                            u32 p23 = psx32_to_5551((u32)wp[2] | ((u32)wp[3] << 16));
                            u32 p45 = psx32_to_5551((u32)wp[4] | ((u32)wp[5] << 16));
                            u32 p67 = psx32_to_5551((u32)wp[6] | ((u32)wp[7] << 16));
                            int rb = kRowBase32[ly];
                            tile32[rb + 0] = p01;
                            tile32[rb + 2] = p23;
                            tile32[rb + 8] = p45;
                            tile32[rb + 10] = p67;
                            tile_nz |= p01 | p23 | p45 | p67;
                        }
                    }
                    nz32 |= tile_nz;
                    set_zero_tile_bit(e->zero_tiles, tile_idx, tile_nz == 0);
                    continue;
                }
            } else {
                memset(tile, 0, 128);
            }

            /* Partial or wrapping 8x8 tile fallback */
            u16 tile_w = (u16)(w - base_px); if (tile_w > 8) tile_w = 8;
            u16 tile_h = (u16)(h - base_py); if (tile_h > 8) tile_h = 8;
            u16 tile_nz16 = 0;
            for (u16 ly = 0; ly < tile_h; ly++) {
                int vy = (tpage_y + v0 + base_py + ly) & 511;
                for (u16 lx = 0; lx < tile_w; lx++) {
                    u32 px_u = (u32)u0 + base_px + lx;
                    u16 out_val;
                    if (tp == 0) {
                        u16 word = vram_get(tpage_x + (int)(px_u >> 2), vy);
                        int idx = (word >> ((px_u & 3U) * 4U)) & 0xF;
                        out_val = pal[idx];
                    } else if (tp == 1) {
                        u16 word = vram_get(tpage_x + (int)(px_u >> 1), vy);
                        int idx = (word >> ((px_u & 1U) * 8U)) & 0xFF;
                        out_val = pal[idx];
                    } else {
                        out_val = psx16_to_5551(vram_get(tpage_x + (int)px_u, vy));
                    }
                    tile[kMorton8x8[ly][lx]] = out_val;
                    tile_nz16 |= out_val;
                }
            }
            nz16 |= tile_nz16;
            set_zero_tile_bit(e->zero_tiles, tile_idx, tile_nz16 == 0);
        }
    }
    GSPGPU_FlushDataCache(dst, (u32)tw * th * 2U);
#ifdef TEST_AUTO_FMV
    sProfTexMissTicks += (svcGetSystemTick() - miss_t0);
#endif

    if (!e->used) {
        e->used = true;
        if (!sInActiveList[slot]) {
            sInActiveList[slot] = true;
            sActiveSlots[sActiveSlotCount++] = (u8)slot;
        }
    }
    e->dirty = false;
    e->all_zero = ((nz32 | nz16) == 0);
    e->zero_tiles_valid = true;
    e->tpage = tpage;
    e->clut = effective_clut;
    e->u0 = u0;
    e->v0 = v0;
    e->w = w;
    e->h = h;
    e->tex_w = tw;
    e->tex_h = th;
    if (tp == 0) {
        e->px0 = (u16)(tpage_x + (u0 >> 2));
        e->px1 = (u16)(tpage_x + ((u0 + w - 1) >> 2));
        e->has_clut = true;
        e->cx0 = (u16)clut_x;
        e->cx1 = (u16)(clut_x + 15);
        e->cy0 = e->cy1 = (u16)clut_y;
    } else if (tp == 1) {
        e->px0 = (u16)(tpage_x + (u0 >> 1));
        e->px1 = (u16)(tpage_x + ((u0 + w - 1) >> 1));
        e->has_clut = true;
        e->cx0 = (u16)clut_x;
        e->cx1 = (u16)(clut_x + 255);
        e->cy0 = e->cy1 = (u16)clut_y;
    } else {
        e->px0 = (u16)(tpage_x + u0);
        e->px1 = (u16)(tpage_x + u0 + w - 1);
        e->has_clut = false;
    }
    e->py0 = (u16)(tpage_y + v0);
    e->py1 = (u16)(tpage_y + v0 + h - 1);
    e->vram_gen = sVramGen;
    e->last_used = sFrameCounter;
    if (match_slot < 0) {
        e->hash_next = sTexHash[hkey];
        sTexHash[hkey] = (s16)slot;
    }
    *out_inv_tw = e->inv_tw;
    *out_inv_th = e->inv_th;
    return &e->tex;
}

/* -------------------------------------------------------------------------
 * Ordering Table Command Queue
 * ------------------------------------------------------------------------- */
typedef enum {
    CMD_BOX,
    CMD_LINE,
    CMD_SPRITE,
    CMD_POLY
} DrawCmdType;

typedef struct {
    DrawCmdType type;
    u16 pri;
    u32 seq;
    u16 tpage;
    u16 clut;
    float x[4], y[4];
    u32 rgba[4];
    u8 u[4], v[4];
    short w, h;
    u8 tex_u0, tex_v0;
    u8 num_verts;
    u8 is_tex;
    u8 is_gouraud;
    u8 blend_mode;
} DrawCmd;

static inline u32 pack_rgba(u8 r, u8 g, u8 b, u8 a)
{
    return (u32)r | ((u32)g << 8) | ((u32)b << 16) | ((u32)a << 24);
}

#define MAX_DRAW_CMDS 8192

typedef struct {
    const void *ot_key;
    DrawCmd cmds[MAX_DRAW_CMDS];
    int     count;
} OtQueue;

static OtQueue sOtQueues[4]; /* 0,1 = gOt; 2,3 = gSubOt */

static OtQueue *find_or_alloc_queue(GsOT *ot)
{
    const void *key = (ot && ot->org) ? (const void *)ot->org : (const void *)ot;
    for (int i = 0; i < 4; i++) {
        if (sOtQueues[i].ot_key == key) return &sOtQueues[i];
    }
    for (int i = 0; i < 4; i++) {
        if (sOtQueues[i].ot_key == NULL) {
            sOtQueues[i].ot_key = key;
            sOtQueues[i].count = 0;
            return &sOtQueues[i];
        }
    }
    return &sOtQueues[0];
}

static inline DrawCmd *alloc_cmd_q(OtQueue *q)
{
    if (q->count >= MAX_DRAW_CMDS) return NULL;
    DrawCmd *c = &q->cmds[q->count];
    c->seq = (u32)q->count;
    q->count++;
    return c;
}

static inline DrawCmd *alloc_cmd(GsOT *ot)
{
    return alloc_cmd_q(find_or_alloc_queue(ot));
}

static void push_cmd(GsOT *ot, const DrawCmd *cmd)
{
    OtQueue *q = find_or_alloc_queue(ot);
    if (q->count < MAX_DRAW_CMDS) {
        q->cmds[q->count] = *cmd;
        q->cmds[q->count].seq = (u32)q->count;
        q->count++;
    }
}

typedef struct {
    u64 key;
    u16 idx;
} SortItem;

typedef struct {
    int      start;
    int      count;
    u8       blend;
    u8       tev;
    C3D_Tex *tex;
} DrawBatch;

static SortItem sSortItems[MAX_DRAW_CMDS];
static DrawBatch sDrawBatches[MAX_DRAW_CMDS + 2];

static void sort_items(SortItem *arr, int n)
{
    struct { int l, r; } stack[64];
    int sp = 0;
    stack[0].l = 0;
    stack[0].r = n - 1;
    sp = 1;

    while (sp > 0) {
        sp--;
        int l = stack[sp].l;
        int r = stack[sp].r;
        while (r - l > 16) {
            int mid = l + ((r - l) >> 1);
            if (arr[mid].key < arr[l].key) { SortItem t = arr[l]; arr[l] = arr[mid]; arr[mid] = t; }
            if (arr[r].key < arr[l].key)   { SortItem t = arr[l]; arr[l] = arr[r];   arr[r] = t; }
            if (arr[r].key < arr[mid].key) { SortItem t = arr[mid]; arr[mid] = arr[r]; arr[r] = t; }
            u64 pivot = arr[mid].key;
            int i = l, j = r;
            while (i <= j) {
                while (arr[i].key < pivot) i++;
                while (arr[j].key > pivot) j--;
                if (i <= j) {
                    SortItem t = arr[i]; arr[i] = arr[j]; arr[j] = t;
                    i++;
                    j--;
                }
            }
            if (j - l < r - i) {
                if (i < r) { stack[sp].l = i; stack[sp].r = r; sp++; }
                r = j;
            } else {
                if (l < j) { stack[sp].l = l; stack[sp].r = j; sp++; }
                l = i;
            }
        }
        for (int i = l + 1; i <= r; i++) {
            SortItem tmp = arr[i];
            int j = i - 1;
            while (j >= l && arr[j].key > tmp.key) {
                arr[j + 1] = arr[j];
                j--;
            }
            arr[j + 1] = tmp;
        }
    }
}

static inline void emit_vbo_vtx_rgba(GfxVtx *dst, float x, float y, u32 rgba, float u, float v)
{
    dst->x = x;
    dst->y = y;
    memcpy(&dst->r, &rgba, 4);
    dst->u = u;
    dst->v = v;
}

static inline void emit_vbo_vtx(GfxVtx *dst, float x, float y, u8 r, u8 g, u8 b, u8 a, float u, float v)
{
    emit_vbo_vtx_rgba(dst, x, y, pack_rgba(r, g, b, a), u, v);
}

/* -------------------------------------------------------------------------
 * LIBGPU / LIBGS Public API
 * ------------------------------------------------------------------------- */
PACKET *GsOUT_PACKET_P = NULL;
MATRIX GsIDMATRIX = {
    { { ONE, 0, 0 }, { 0, ONE, 0 }, { 0, 0, ONE } },
    { 0, 0, 0 }
};

static PACKET *sWorkBase = NULL;
static int sActiveBuff = 0;
static bool sDispBufDirty[2] = { false, false };

static bool sOtDrawnSinceSwap = false;
static u_long sScratch[256];
static short sOrgX = 0, sOrgY = 0;

static u_long *sCurTimAddr = NULL;
static RECT sCurTimPrect;
static RECT sCurTimCrect;

u_long *getScratchAddr(u_long offset) { return &sScratch[offset & 0xFF]; }

void setRECT(RECT *r, short x, short y, short w, short h)
{
    if (r) { r->x = x; r->y = y; r->w = w; r->h = h; }
}

void setcode(void *p, u_char code)
{
    if (p) ((P_TAG *)p)->code[0] = (((P_TAG *)p)->code[0] & 0x00FFFFFFU) | ((u_long)code << 24);
}

void SetSemiTrans(void *p, int abe) { setSemiTrans(p, abe); }
u_short GetClut(int x, int y) { return (u_short)getClut(x, y); }
u_short GetTPage(int tp, int abr, int x, int y) { return (u_short)getTPage(tp, abr, x, y); }

int ResetGraph(int mode) { (void)mode; return 0; }
void SetDispMask(int mask) { (void)mask; }
int DrawSync(int mode) { (void)mode; return 0; }

int LoadImage(RECT *rect, u_long *p)
{
    if (!rect || !p) return 0;
#ifdef TEST_AUTO_FMV
    u64 t0 = svcGetSystemTick();
#endif
    const u16 *src = (const u16 *)p;
    int w = rect->w, h = rect->h;
    if (w > 0 && h > 0) {
        if (rect->x >= 0 && rect->y >= 0 && rect->x + w <= 1024 && rect->y + h <= 512) {
            size_t row_bytes = (size_t)w * sizeof(u16);
            u16 *dst = &sVram[((size_t)rect->y << 10) + rect->x];
            if ((w * h) <= 64) {
                bool same = true;
                const u16 *cd = dst;
                const u16 *cs = src;
                for (int j = 0; j < h; j++) {
                    if (memcmp(cd, cs, row_bytes) != 0) {
                        same = false;
                        break;
                    }
                    cd += 1024;
                    cs += w;
                }
                if (same) {
#ifdef TEST_AUTO_FMV
                    sProfLoadImgTicks += (svcGetSystemTick() - t0);
                    sProfLoadImgCalls++;
                    record_prof_img_region('L', rect->x, rect->y, rect->w, rect->h);
#endif
                    return 1;
                }
            }
            if (w == 16 && ((((uintptr_t)src | (uintptr_t)dst) & 3U) == 0)) {
                const u32 *s32 = (const u32 *)src;
                u32 *d32 = (u32 *)dst;
                for (int j = 0; j < h; j++) {
                    d32[0] = s32[0];
                    d32[1] = s32[1];
                    d32[2] = s32[2];
                    d32[3] = s32[3];
                    d32[4] = s32[4];
                    d32[5] = s32[5];
                    d32[6] = s32[6];
                    d32[7] = s32[7];
                    d32 += 512;
                    s32 += 8;
                }
            } else {
                for (int j = 0; j < h; j++) {
                    memcpy(dst, src, row_bytes);
                    dst += 1024;
                    src += w;
                }
            }
        } else {
            for (int j = 0; j < h; j++) {
                for (int i = 0; i < w; i++) {
                    vram_set(rect->x + i, rect->y + j, src[j * w + i]);
                }
            }
        }
        mark_vram_blocks_nz(rect->x, rect->y, w, h);
    }
    invalidate_vram_rect(rect->x, rect->y, rect->w, rect->h);
    if (rect->x < 320 && rect->x + rect->w > 0) {
        if (rect->y < 240 && rect->y + rect->h > 0) sDispBufDirty[0] = true;
        if (rect->y < 480 && rect->y + rect->h > 240) sDispBufDirty[1] = true;
    }
    sVramGen++;
#ifdef TEST_AUTO_FMV
    sProfLoadImgTicks += (svcGetSystemTick() - t0);
    sProfLoadImgCalls++;
    record_prof_img_region('L', rect->x, rect->y, rect->w, rect->h);
#endif
    return 1;
}

int LoadImage2(RECT *rect, u_long *p) { return LoadImage(rect, p); }

u_short LoadClut(u_long *clut, int x, int y)
{
    RECT r = { (short)x, (short)y, 256, 1 };
    LoadImage(&r, clut);
    return (u_short)getClut(x, y);
}

int StoreImage(RECT *rect, u_long *p)
{
    if (!rect || !p) return 0;
#ifdef TEST_AUTO_FMV
    u64 t0 = svcGetSystemTick();
#endif
    u16 *dst = (u16 *)p;
    int w = rect->w, h = rect->h;
    if (w > 0 && h > 0) {
        if (rect->x >= 0 && rect->y >= 0 && rect->x + w <= 1024 && rect->y + h <= 512) {
            size_t row_bytes = (size_t)w * sizeof(u16);
            const u16 *src = &sVram[((size_t)rect->y << 10) + rect->x];
            for (int j = 0; j < h; j++) {
                memcpy(dst, src, row_bytes);
                src += 1024;
                dst += w;
            }
        } else {
            for (int j = 0; j < h; j++) {
                for (int i = 0; i < w; i++) {
                    dst[j * w + i] = vram_get(rect->x + i, rect->y + j);
                }
            }
        }
    }
#ifdef TEST_AUTO_FMV
    sProfStoreImgTicks += (svcGetSystemTick() - t0);
    sProfStoreImgCalls++;
#endif
    return 1;
}

int StoreImage2(RECT *rect, u_long *p) { return StoreImage(rect, p); }

int MoveImage(RECT *rect, int x, int y)
{
    if (!rect) return 0;
#ifdef TEST_AUTO_FMV
    u64 t0 = svcGetSystemTick();
#endif
    int w = rect->w, h = rect->h;
    if (w > 0 && h > 0) {
        if (rect->x >= 0 && rect->y >= 0 && rect->x + w <= 1024 && rect->y + h <= 512 &&
            x >= 0 && y >= 0 && x + w <= 1024 && y + h <= 512) {
            size_t row_bytes = (size_t)w * sizeof(u16);
            if ((w * h) <= 1024) {
                bool same = true;
                if (rect->x != x || rect->y != y) {
                    const u16 *cs = &sVram[((size_t)rect->y << 10) + rect->x];
                    const u16 *cd = &sVram[((size_t)y << 10) + x];
                    for (int j = 0; j < h; j++) {
                        if (memcmp(cd, cs, row_bytes) != 0) {
                            same = false;
                            break;
                        }
                        cs += 1024;
                        cd += 1024;
                    }
                }
                if (same) {
#ifdef TEST_AUTO_FMV
                    sProfMoveImgTicks += (svcGetSystemTick() - t0);
                    sProfMoveImgCalls++;
                    record_prof_img_region('M', (short)x, (short)y, rect->w, rect->h);
#endif
                    return 1;
                }
            }
            if (y > rect->y && y < rect->y + h) {
                for (int j = h - 1; j >= 0; j--) {
                    memmove(&sVram[((size_t)(y + j) << 10) + x],
                            &sVram[((size_t)(rect->y + j) << 10) + rect->x],
                            row_bytes);
                }
            } else {
                for (int j = 0; j < h; j++) {
                    memmove(&sVram[((size_t)(y + j) << 10) + x],
                            &sVram[((size_t)(rect->y + j) << 10) + rect->x],
                            row_bytes);
                }
            }
        } else {
            for (int j = 0; j < h; j++) {
                for (int i = 0; i < w; i++) {
                    vram_set(x + i, y + j, vram_get(rect->x + i, rect->y + j));
                }
            }
        }
        mark_vram_blocks_nz(x, y, w, h);
    }
    invalidate_vram_rect(x, y, rect->w, rect->h);
    if (x < 320 && x + rect->w > 0) {
        if (y < 240 && y + rect->h > 0) sDispBufDirty[0] = true;
        if (y < 480 && y + rect->h > 240) sDispBufDirty[1] = true;
    }
    sVramGen++;
#ifdef TEST_AUTO_FMV
    sProfMoveImgTicks += (svcGetSystemTick() - t0);
    sProfMoveImgCalls++;
    record_prof_img_region('M', (short)x, (short)y, rect->w, rect->h);
#endif
    return 1;
}

int ClearImage(RECT *rect, u_char r, u_char g, u_char b)
{
    if (!rect) return 0;
#ifdef TEST_AUTO_FMV
    u64 t0 = svcGetSystemTick();
#endif
    u16 c = (u16)(((r >> 3) & 0x1F) | (((g >> 3) & 0x1F) << 5) | (((b >> 3) & 0x1F) << 10));
    bool clear_zero = (r == 0 && g == 0 && b == 0);
    int w = rect->w, h = rect->h;
    if (w > 0 && h > 0) {
        if (rect->x >= 0 && rect->y >= 0 && rect->x + w <= 1024 && rect->y + h <= 512) {
            if (c == 0) {
                size_t row_bytes = (size_t)w * sizeof(u16);
                u16 *dst = &sVram[((size_t)rect->y << 10) + rect->x];
                for (int j = 0; j < h; j++) {
                    memset(dst, 0, row_bytes);
                    dst += 1024;
                }
            } else {
                u32 c32 = ((u32)c << 16) | (u32)c;
                for (int j = 0; j < h; j++) {
                    u16 *row = &sVram[((size_t)(rect->y + j) << 10) + rect->x];
                    int i = 0;
                    if (((uintptr_t)row & 2U) && i < w) {
                        row[i++] = c;
                    }
                    u32 *row32 = (u32 *)(row + i);
                    int pairs = (w - i) >> 1;
                    for (int p = 0; p < pairs; p++) {
                        row32[p] = c32;
                    }
                    i += pairs << 1;
                    if (i < w) {
                        row[i] = c;
                    }
                }
            }
            if (clear_zero) {
                int c0 = (rect->x + 63) >> 6;
                int c1 = (rect->x + w) >> 6;
                int r0 = (rect->y + 7) >> 3;
                int r1 = (rect->y + h) >> 3;
                if (c0 < c1 && r0 < r1) {
                    u16 clr_mask = (u16)(((1U << c1) - 1U) & ~((1U << c0) - 1U));
                    for (int row_blk = r0; row_blk < r1; row_blk++) {
                        sVramBlockNz[row_blk] &= (u16)~clr_mask;
                    }
                }
            } else {
                mark_vram_blocks_nz(rect->x, rect->y, w, h);
            }
        } else {
            for (int j = 0; j < h; j++) {
                for (int i = 0; i < w; i++) {
                    vram_set(rect->x + i, rect->y + j, c);
                }
            }
            if (!clear_zero) {
                mark_vram_blocks_nz(rect->x, rect->y, w, h);
            }
        }
    }
    invalidate_vram_rect_ex(rect->x, rect->y, rect->w, rect->h, clear_zero);
    if (rect->x <= 0 && rect->x + rect->w >= 320 && clear_zero) {
        if (rect->y <= 0 && rect->y + rect->h >= 240) sDispBufDirty[0] = false;
        if (rect->y <= 240 && rect->y + rect->h >= 480) sDispBufDirty[1] = false;
    }
    sVramGen++;
#ifdef TEST_AUTO_FMV
    sProfClearImgTicks += (svcGetSystemTick() - t0);
    sProfClearImgCalls++;
    record_prof_img_region('C', rect->x, rect->y, rect->w, rect->h);
#endif
    return 1;
}

int ClearImage2(RECT *rect, u_char r, u_char g, u_char b) { return ClearImage(rect, r, g, b); }

int OpenTIM(u_long *addr)
{
    sCurTimAddr = addr;
    return 0;
}

TIM_IMAGE *ReadTIM(TIM_IMAGE *timimg)
{
    if (!timimg) return timimg;
    memset(timimg, 0, sizeof(*timimg));
    timimg->crect = &sCurTimCrect;
    timimg->prect = &sCurTimPrect;
    if (!sCurTimAddr) return timimg;

    u_long flags = sCurTimAddr[1];
    timimg->mode = flags;
    const u_long *p = &sCurTimAddr[2];

    if (flags & 0x08) {
        u_long csize = *p++;
        const u_short *h = (const u_short *)p;
        sCurTimCrect.x = (short)h[0];
        sCurTimCrect.y = (short)h[1];
        sCurTimCrect.w = (short)h[2];
        sCurTimCrect.h = (short)h[3];
        timimg->caddr = (u_long *)(p + 2);
        p = (const u_long *)((const u_char *)(p - 1) + csize);
    }

    p++; /* psize */
    const u_short *ph = (const u_short *)p;
    sCurTimPrect.x = (short)ph[0];
    sCurTimPrect.y = (short)ph[1];
    sCurTimPrect.w = (short)ph[2];
    sCurTimPrect.h = (short)ph[3];
    timimg->paddr = (u_long *)(p + 2);
    return timimg;
}

void FntLoad(int tx, int ty) { (void)tx; (void)ty; }
int FntOpen(int x, int y, int w, int h, int isbg, int n) { (void)x; (void)y; (void)w; (void)h; (void)isbg; (void)n; return 0; }
int FntPrint(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    int r = vprintf(fmt, ap);
    va_end(ap);
    return r;
}
u_long *FntFlush(int id) { (void)id; return NULL; }
void SetDumpFnt(int id) { (void)id; }

DRAWENV *SetDefDrawEnv(DRAWENV *env, int x, int y, int w, int h) { (void)x; (void)y; (void)w; (void)h; return env; }
DISPENV *SetDefDispEnv(DISPENV *env, int x, int y, int w, int h) { (void)x; (void)y; (void)w; (void)h; return env; }
DRAWENV *PutDrawEnv(DRAWENV *env) { return env; }
DISPENV *PutDispEnv(DISPENV *env) { return env; }
void DrawOTag(u_long *p) { (void)p; }

void GsInitGraph(u_short x, u_short y, u_short intmode, u_short dither, u_short vrammode)
{
    (void)x; (void)y; (void)intmode; (void)dither; (void)vrammode;
    ensure_c3d_init();
}
void GsInitGraph2(u_short x, u_short y, u_short intmode, u_short dither, u_short vrammode)
{
    GsInitGraph(x, y, intmode, dither, vrammode);
}
void GsDefDispBuff(u_short x0, u_short y0, u_short x1, u_short y1) { (void)x0; (void)y0; (void)x1; (void)y1; }
void GsDefDispBuff2(u_short x0, u_short y0, u_short x1, u_short y1) { (void)x0; (void)y0; (void)x1; (void)y1; }
#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

static MATRIX sViewMatrix = {
    { { ONE, 0, 0 }, { 0, ONE, 0 }, { 0, 0, ONE } },
    { 0, 0, 0 }
};
static MATRIX sLightWorldMtx = {
    { { ONE, 0, 0 }, { 0, ONE, 0 }, { 0, 0, ONE } },
    { 0, 0, 0 }
};

typedef struct {
    float nx, ny, nz;
    float r, g, b;
    bool  active;
} FlatLightState;

static FlatLightState sLights[3];
static float sAmbientR = 0.0f, sAmbientG = 0.0f, sAmbientB = 0.0f;
static int sLightMode = 0;
static GsFOGPARAM sFogParam;

static inline long fround_to_long(float v)
{
    return (v >= 0.0f) ? (long)(v + 0.5f) : (long)(v - 0.5f);
}

static void transform_point_mat(const MATRIX *m, float x, float y, float z,
                                float *ox, float *oy, float *oz)
{
    const float inv4096 = 1.0f / 4096.0f;
    *ox = ((float)m->m[0][0] * x + (float)m->m[0][1] * y + (float)m->m[0][2] * z) * inv4096 + (float)m->t[0];
    *oy = ((float)m->m[1][0] * x + (float)m->m[1][1] * y + (float)m->m[1][2] * z) * inv4096 + (float)m->t[1];
    *oz = ((float)m->m[2][0] * x + (float)m->m[2][1] * y + (float)m->m[2][2] * z) * inv4096 + (float)m->t[2];
}

void GsInit3D(void) { ensure_c3d_init(); }
void GsSetProjection(long h) { SetGeomScreen(h); }

void GsSetRefView2(GsRVIEW2 *pv)
{
    if (!pv) return;
    float vpx = (float)pv->vpx, vpy = (float)pv->vpy, vpz = (float)pv->vpz;
    float vrx = (float)pv->vrx, vry = (float)pv->vry, vrz = (float)pv->vrz;

    if (pv->super) {
        MATRIX sup;
        GsGetLw(pv->super, &sup);
        transform_point_mat(&sup, vpx, vpy, vpz, &vpx, &vpy, &vpz);
        transform_point_mat(&sup, vrx, vry, vrz, &vrx, &vry, &vrz);
    }

    float dx = vrx - vpx;
    float dy = vry - vpy;
    float dz = vrz - vpz;
    float len_sq = dx * dx + dy * dy + dz * dz;

    float zx = 0.0f, zy = 0.0f, zz = 1.0f;
    if (len_sq > 1e-12f) {
        float inv_len = 1.0f / sqrtf(len_sq);
        zx = dx * inv_len;
        zy = dy * inv_len;
        zz = dz * inv_len;
    }

    /* PS1 screen axes: +X right, +Y down, +Z forward */
    float horiz_sq = dx * dx + dz * dz;
    float xx = 1.0f, xy = 0.0f, xz = 0.0f;
    if (horiz_sq > 1e-12f) {
        float inv_horiz = 1.0f / sqrtf(horiz_sq);
        xx = dz * inv_horiz;
        xy = 0.0f;
        xz = -dx * inv_horiz;
    }

    /* Y_cam = Z_cam x X_cam */
    float yx = zy * xz - zz * xy;
    float yy = zz * xx - zx * xz;
    float yz = zx * xy - zy * xx;

    if (pv->rz != 0) {
        int ang = (int)(pv->rz & 4095);
        float c = (float)gte_rcos_fast(ang) * (1.0f / 4096.0f);
        float s = (float)gte_rsin_fast(ang) * (1.0f / 4096.0f);
        float rxx = xx * c + yx * s, rxy = xy * c + yy * s, rxz = xz * c + yz * s;
        float ryx = yx * c - xx * s, ryy = yy * c - xy * s, ryz = yz * c - xz * s;
        xx = rxx; xy = rxy; xz = rxz;
        yx = ryx; yy = ryy; yz = ryz;
    }

    sViewMatrix.m[0][0] = (short)fround_to_long(xx * 4096.0f);
    sViewMatrix.m[0][1] = (short)fround_to_long(xy * 4096.0f);
    sViewMatrix.m[0][2] = (short)fround_to_long(xz * 4096.0f);
    sViewMatrix.m[1][0] = (short)fround_to_long(yx * 4096.0f);
    sViewMatrix.m[1][1] = (short)fround_to_long(yy * 4096.0f);
    sViewMatrix.m[1][2] = (short)fround_to_long(yz * 4096.0f);
    sViewMatrix.m[2][0] = (short)fround_to_long(zx * 4096.0f);
    sViewMatrix.m[2][1] = (short)fround_to_long(zy * 4096.0f);
    sViewMatrix.m[2][2] = (short)fround_to_long(zz * 4096.0f);

    sViewMatrix.t[0] = fround_to_long(-(xx * vpx + xy * vpy + xz * vpz));
    sViewMatrix.t[1] = fround_to_long(-(yx * vpx + yy * vpy + yz * vpz));
    sViewMatrix.t[2] = fround_to_long(-(zx * vpx + zy * vpy + zz * vpz));
}

static u32 sActiveLightMask = 0;
static float sLocalLightX[3], sLocalLightY[3], sLocalLightZ[3];
static bool sUseLocalLights = false;

static void update_local_lights(void)
{
    u32 mask = sActiveLightMask;
    if (mask == 0) {
        sUseLocalLights = false;
        return;
    }

    const long m00 = sLightWorldMtx.m[0][0], m01 = sLightWorldMtx.m[0][1], m02 = sLightWorldMtx.m[0][2];
    const long m10 = sLightWorldMtx.m[1][0], m11 = sLightWorldMtx.m[1][1], m12 = sLightWorldMtx.m[1][2];
    const long m20 = sLightWorldMtx.m[2][0], m21 = sLightWorldMtx.m[2][1], m22 = sLightWorldMtx.m[2][2];

    long long r0 = (long long)m00 * m00 + (long long)m01 * m01 + (long long)m02 * m02;
    long long r1 = (long long)m10 * m10 + (long long)m11 * m11 + (long long)m12 * m12;
    long long r2 = (long long)m20 * m20 + (long long)m21 * m21 + (long long)m22 * m22;
    long long d01 = (long long)m00 * m10 + (long long)m01 * m11 + (long long)m02 * m12;
    long long d02 = (long long)m00 * m20 + (long long)m01 * m21 + (long long)m02 * m22;
    long long d12 = (long long)m10 * m20 + (long long)m11 * m21 + (long long)m12 * m22;

    long long e0 = r0 - 16777216LL; if (e0 < 0) e0 = -e0;
    long long e1 = r1 - 16777216LL; if (e1 < 0) e1 = -e1;
    long long e2 = r2 - 16777216LL; if (e2 < 0) e2 = -e2;
    if (d01 < 0) d01 = -d01;
    if (d02 < 0) d02 = -d02;
    if (d12 < 0) d12 = -d12;

    if (e0 < 1200000LL && e1 < 1200000LL && e2 < 1200000LL &&
        d01 < 400000LL && d02 < 400000LL && d12 < 400000LL) {
        while (mask) {
            int i = __builtin_ctz(mask);
            mask &= mask - 1U;
            float lwx = sLights[i].nx;
            float lwy = sLights[i].ny;
            float lwz = sLights[i].nz;
            float lx = (float)m00 * lwx + (float)m10 * lwy + (float)m20 * lwz;
            float ly = (float)m01 * lwx + (float)m11 * lwy + (float)m21 * lwz;
            float lz = (float)m02 * lwx + (float)m12 * lwy + (float)m22 * lwz;
            float len_sq = lx * lx + ly * ly + lz * lz;
            if (len_sq > 1e-6f) {
                float inv_len = 1.0f / sqrtf(len_sq);
                sLocalLightX[i] = lx * inv_len;
                sLocalLightY[i] = ly * inv_len;
                sLocalLightZ[i] = lz * inv_len;
            } else {
                sLocalLightX[i] = 0.0f;
                sLocalLightY[i] = 0.0f;
                sLocalLightZ[i] = 0.0f;
            }
        }
        sUseLocalLights = true;
    } else {
        sUseLocalLights = false;
    }
}

void GsSetFlatLight(int id, GsF_LIGHT *lt)
{
    if (id < 0 || id >= 3 || !lt) return;
    float vx = (float)lt->vx, vy = (float)lt->vy, vz = (float)lt->vz;
    float len_sq = vx * vx + vy * vy + vz * vz;
    if (len_sq > 1e-12f && (lt->r != 0 || lt->g != 0 || lt->b != 0)) {
        float inv_len = 1.0f / sqrtf(len_sq);
        /* PS1 GsF_LIGHT stores ray direction (light -> origin); negate for surface-to-light dot */
        sLights[id].nx = -vx * inv_len;
        sLights[id].ny = -vy * inv_len;
        sLights[id].nz = -vz * inv_len;
        sLights[id].r = (float)lt->r * (1.0f / 255.0f);
        sLights[id].g = (float)lt->g * (1.0f / 255.0f);
        sLights[id].b = (float)lt->b * (1.0f / 255.0f);
        sLights[id].active = true;
        sActiveLightMask |= (1U << id);
    } else {
        sLights[id].active = false;
        sActiveLightMask &= ~(1U << id);
    }
    update_local_lights();
}

void GsSetAmbient(long r, long g, long b)
{
    sAmbientR = (float)r * (1.0f / 4096.0f);
    sAmbientG = (float)g * (1.0f / 4096.0f);
    sAmbientB = (float)b * (1.0f / 4096.0f);
}

void GsSetLightMode(int mode) { sLightMode = mode; }
void GsSetFogParam(void *fogparm) { if (fogparm) sFogParam = *(const GsFOGPARAM *)fogparm; }
void GsSetFarClip(long farClip) { (void)farClip; }
void GsSetNearClip(long nearClip) { (void)nearClip; }
void GsSetOrign(short x, short y) { sOrgX = x; sOrgY = y; }

void GsInitCoordinate2(GsCOORDINATE2 *super, GsCOORDINATE2 *coord)
{
    if (!coord) return;
    coord->flg = 0;
    coord->coord = GsIDMATRIX;
    coord->workm = GsIDMATRIX;
    coord->super = super;
    coord->sub = NULL;
}

void GsGetLw(GsCOORDINATE2 *m, MATRIX *out)
{
    if (!out) return;
    if (!m) { *out = GsIDMATRIX; return; }
    if (m->super) {
        MATRIX parent;
        GsGetLw(m->super, &parent);
        CompMatrix(&parent, &m->coord, out);
    } else {
        *out = m->coord;
    }
}

void GsGetLs(GsCOORDINATE2 *m, MATRIX *out)
{
    if (!out) return;
    MATRIX lw;
    GsGetLw(m, &lw);
    CompMatrix(&sViewMatrix, &lw, out);
}

void GsGetLws(GsCOORDINATE2 *m, MATRIX *outw, MATRIX *outs)
{
    MATRIX lw;
    GsGetLw(m, &lw);
    if (outw) *outw = lw;
    if (outs) CompMatrix(&sViewMatrix, &lw, outs);
}

void GsSetLwMatrix(MATRIX *mp) { SetRotMatrix(mp); SetTransMatrix(mp); }
void GsSetLsMatrix(MATRIX *mp) { SetRotMatrix(mp); SetTransMatrix(mp); }
void GsSetLightMatrix(MATRIX *mp)
{
    if (mp) {
        sLightWorldMtx = *mp;
        SetLightMatrix(mp);
        update_local_lights();
    }
}

void GsClearOt(u_short offset, u_short point, GsOT *otp)
{
    (void)offset; (void)point;
    if (!otp) return;
    OtQueue *q = find_or_alloc_queue(otp);
    q->count = 0;
}

GsOT *GsSortOt(GsOT *ot_src, GsOT *ot_dest)
{
    if (!ot_src || !ot_dest) return ot_dest;
    OtQueue *src = find_or_alloc_queue(ot_src);
    for (int i = 0; i < src->count; i++) {
        push_cmd(ot_dest, &src->cmds[i]);
    }
    return ot_dest;
}

void GsSortClear(u_char r, u_char g, u_char b, GsOT *otp)
{
    (void)r; (void)g; (void)b; (void)otp;
}

void GsSortBoxFill(GsBOXF *bp, GsOT *ot, u_short pri)
{
    if (!bp || !ot) return;
    DrawCmd *c = alloc_cmd(ot);
    if (!c) return;
    c->type = CMD_BOX;
    c->pri = pri;
    c->x[0] = (short)(bp->x + sOrgX);
    c->y[0] = (short)(bp->y + sOrgY);
    c->w = (short)bp->w;
    c->h = (short)bp->h;
    c->rgba[0] = pack_rgba(bp->r, bp->g, bp->b, (bp->attribute & GsALON) ? 128 : 255);
}

void GsSortLine(GsLINE *lp, GsOT *ot, u_short pri)
{
    if (!lp || !ot) return;
    DrawCmd *c = alloc_cmd(ot);
    if (!c) return;
    c->type = CMD_LINE;
    c->pri = pri;
    c->x[0] = (short)(lp->x0 + sOrgX);
    c->y[0] = (short)(lp->y0 + sOrgY);
    c->x[1] = (short)(lp->x1 + sOrgX);
    c->y[1] = (short)(lp->y1 + sOrgY);
    u32 col = pack_rgba(lp->r, lp->g, lp->b, (lp->attribute & GsALON) ? 128 : 255);
    c->rgba[0] = col;
    c->rgba[1] = col;
}

void GsSortGLine(GsGLINE *lp, GsOT *ot, u_short pri)
{
    if (!lp || !ot) return;
    DrawCmd *c = alloc_cmd(ot);
    if (!c) return;
    c->type = CMD_LINE;
    c->pri = pri;
    c->x[0] = (short)(lp->x0 + sOrgX);
    c->y[0] = (short)(lp->y0 + sOrgY);
    c->x[1] = (short)(lp->x1 + sOrgX);
    c->y[1] = (short)(lp->y1 + sOrgY);
    u8 a = (lp->attribute & GsALON) ? 128 : 255;
    c->rgba[0] = pack_rgba(lp->r0, lp->g0, lp->b0, a);
    c->rgba[1] = pack_rgba(lp->r1, lp->g1, lp->b1, a);
}

void GsSortFastSprite(GsSPRITE *sp, GsOT *ot, u_short pri)
{
    if (!sp || !ot) return;
    if (sp->attribute & GsDOFF) return;
#ifdef TEST_AUTO_FMV
    u64 t0 = svcGetSystemTick();
#endif
    DrawCmd *c = alloc_cmd(ot);
    if (c) {
        c->type = CMD_SPRITE;
        c->pri = pri;
        c->tpage = sp->tpage;
        c->clut = getClut(sp->cx, sp->cy);
        c->x[0] = (short)(sp->x + sOrgX);
        c->y[0] = (short)(sp->y + sOrgY);
        c->x[1] = 0.0f;
        c->y[1] = 0.0f;
        c->w = (short)sp->w;
        c->h = (short)sp->h;
        c->u[0] = sp->u;
        c->v[0] = sp->v;
        /* PS1 128 = 1.0x brightness */
        u32 r = ((u32)sp->r * 255) / 128; if (r > 255) r = 255;
        u32 g = ((u32)sp->g * 255) / 128; if (g > 255) g = 255;
        u32 b = ((u32)sp->b * 255) / 128; if (b > 255) b = 255;
        c->rgba[0] = pack_rgba((u8)r, (u8)g, (u8)b, (sp->attribute & GsALON) ? 160 : 255);
    }
#ifdef TEST_AUTO_FMV
    sProfSortSprTicks += (svcGetSystemTick() - t0);
    sProfSortSprCalls++;
#endif
}

void GsSortSprite(GsSPRITE *sp, GsOT *ot, u_short pri)
{
    if (!sp || !ot) return;
    if ((sp->attribute & GsDOFF) || !sp->w || !sp->h) return;
#ifdef TEST_AUTO_FMV
    u64 t0 = svcGetSystemTick();
#endif

    int sx = (sp->scalex == 0) ? ONE : sp->scalex;
    int sy = (sp->scaley == 0) ? ONE : sp->scaley;
    u32 attr = (u32)sp->attribute;
    bool rot_off = ((attr >> 27) & 1U) != 0;
    bool untransformed = (sx == ONE && sy == ONE && sp->rotate == 0 && (attr & 0xC00000U) == 0);

    u32 rr = ((u32)sp->r * 255U) / 128U; if (rr > 255U) rr = 255U;
    u32 gg = ((u32)sp->g * 255U) / 128U; if (gg > 255U) gg = 255U;
    u32 bb = ((u32)sp->b * 255U) / 128U; if (bb > 255U) bb = 255U;

    if (rot_off || untransformed) {
        DrawCmd *c = alloc_cmd(ot);
        if (c) {
            c->type = CMD_SPRITE;
            c->pri = pri;
            c->tpage = sp->tpage;
            c->clut = getClut(sp->cx, sp->cy);
            int sw = (sp->w * sx) >> 12;
            int sh = (sp->h * sy) >> 12;
            c->x[0] = (short)(sp->x + sOrgX - ((sp->mx * sx) >> 12));
            c->y[0] = (short)(sp->y + sOrgY - ((sp->my * sy) >> 12));
            c->w = (short)sw;
            c->h = (short)sh;
            c->u[0] = sp->u;
            c->v[0] = sp->v;
            c->x[1] = (short)sp->w;
            c->y[1] = (short)sp->h;
            c->rgba[0] = pack_rgba((u8)rr, (u8)gg, (u8)bb, (attr & GsALON) ? 160 : 255);
        }
#ifdef TEST_AUTO_FMV
        sProfSortSprTicks += (svcGetSystemTick() - t0);
        sProfSortSprCalls++;
#endif
        return;
    }

    /* Matches PS1 src/lib/libgs/2d_sp0.c: GTE RotTransPers4 uses screen center (160, 120) */
    DrawCmd *c = alloc_cmd(ot);
    if (c) {
        c->type = CMD_POLY;
        c->pri = pri;
        c->num_verts = 4;
        c->is_tex = 1;
        c->is_gouraud = 0;
        c->tpage = sp->tpage;
        c->clut = getClut(sp->cx, sp->cy);

        float cs = 1.0f, sn = 0.0f;
        if (sp->rotate != 0) {
            int ang = (int)(sp->rotate / 360) & 4095;
            cs = (float)gte_rcos_fast(ang) * (1.0f / 4096.0f);
            sn = (float)gte_rsin_fast(ang) * (1.0f / 4096.0f);
        }
        float fx = (float)sx / 4096.0f;
        float fy = (float)sy / 4096.0f;
        float left = (float)(-sp->mx);
        float top = (float)(-sp->my);
        float right = (float)(sp->w - sp->mx);
        float bot = (float)(sp->h - sp->my);
        float cx_arr[4] = { left, right, left, right };
        float cy_arr[4] = { top,  top,   bot,  bot   };
        float ox = 160.0f + (float)sp->x;
        float oy = 120.0f + (float)sp->y;
        for (int k = 0; k < 4; k++) {
            float rx = (cx_arr[k] * cs - cy_arr[k] * sn) * fx;
            float ry = (cx_arr[k] * sn + cy_arr[k] * cs) * fy;
            c->x[k] = ox + rx;
            c->y[k] = oy + ry;
        }

        u8 u0 = sp->u;
        u8 u1 = (u8)(sp->u + sp->w - 1);
        u8 v0 = sp->v;
        u8 v1 = (u8)(sp->v + sp->h - 1);
        if (attr & 0x800000U) { u8 t = u0; u0 = u1; u1 = t; }
        if (attr & 0x400000U) { u8 t = v0; v0 = v1; v1 = t; }
        c->u[0] = u0; c->v[0] = v0;
        c->u[1] = u1; c->v[1] = v0;
        c->u[2] = u0; c->v[2] = v1;
        c->u[3] = u1; c->v[3] = v1;
        c->tex_u0 = sp->u;
        c->tex_v0 = sp->v;
        c->w = (short)sp->w;
        c->h = (short)sp->h;

        u8 abr = (u8)((attr >> 28) & 3U);
        u8 alpha;
        if ((attr & GsALON) && abr == 1) {
            c->blend_mode = 1;
            alpha = 255;
        } else {
            c->blend_mode = 0;
            alpha = (attr & GsALON) ? 160 : 255;
        }
        c->rgba[0] = pack_rgba((u8)rr, (u8)gg, (u8)bb, alpha);
    }
#ifdef TEST_AUTO_FMV
    sProfSortSprTicks += (svcGetSystemTick() - t0);
    sProfSortSprCalls++;
#endif
}

static u8 scale_psx_tex_rgb(u8 v)
{
    u32 s = ((u32)v * 255U) / 128U;
    return (u8)((s > 255U) ? 255U : s);
}

void GsSortPoly(void *p, GsOT *ot, u_short pri)
{
    if (!p || !ot) return;
    P_TAG *tag = (P_TAG *)p;
    u8 raw_code = (u8)(tag->code[0] >> 24);
    u8 code = raw_code & 0xFC;
    bool semi = (raw_code & 0x02) != 0;

    if (code == 0x28) {
        POLY_F4 *q = (POLY_F4 *)p;
        DrawCmd *c = alloc_cmd(ot);
        if (!c) return;
        c->type = CMD_POLY;
        c->pri = pri;
        c->num_verts = 4;
        c->is_tex = 0;
        c->is_gouraud = 0;
        c->blend_mode = 0;
        c->x[0] = q->x0; c->y[0] = q->y0;
        c->x[1] = q->x1; c->y[1] = q->y1;
        c->x[2] = q->x2; c->y[2] = q->y2;
        c->x[3] = q->x3; c->y[3] = q->y3;
        c->rgba[0] = pack_rgba(q->r0, q->g0, q->b0, semi ? 128 : 255);
    } else if (code == 0x38) {
        POLY_G4 *q = (POLY_G4 *)p;
        DrawCmd *c = alloc_cmd(ot);
        if (!c) return;
        c->type = CMD_POLY;
        c->pri = pri;
        c->num_verts = 4;
        c->is_tex = 0;
        c->is_gouraud = 1;
        c->blend_mode = 0;
        u8 a = semi ? 128 : 255;
        c->x[0] = q->x0; c->y[0] = q->y0; c->rgba[0] = pack_rgba(q->r0, q->g0, q->b0, a);
        c->x[1] = q->x1; c->y[1] = q->y1; c->rgba[1] = pack_rgba(q->r1, q->g1, q->b1, a);
        c->x[2] = q->x2; c->y[2] = q->y2; c->rgba[2] = pack_rgba(q->r2, q->g2, q->b2, a);
        c->x[3] = q->x3; c->y[3] = q->y3; c->rgba[3] = pack_rgba(q->r3, q->g3, q->b3, a);
    } else if (code == 0x2C) {
        POLY_FT4 *q = (POLY_FT4 *)p;
        DrawCmd *c = alloc_cmd(ot);
        if (!c) return;
        c->type = CMD_POLY;
        c->pri = pri;
        c->num_verts = 4;
        c->is_tex = 1;
        c->is_gouraud = 0;
        c->tpage = q->tpage;
        c->clut = q->clut;
        c->x[0] = q->x0; c->y[0] = q->y0; c->u[0] = q->u0; c->v[0] = q->v0;
        c->x[1] = q->x1; c->y[1] = q->y1; c->u[1] = q->u1; c->v[1] = q->v1;
        c->x[2] = q->x2; c->y[2] = q->y2; c->u[2] = q->u2; c->v[2] = q->v2;
        c->x[3] = q->x3; c->y[3] = q->y3; c->u[3] = q->u3; c->v[3] = q->v3;
        u8 min_u = c->u[0], max_u = c->u[0], min_v = c->v[0], max_v = c->v[0];
        for (int k = 1; k < 4; k++) {
            if (c->u[k] < min_u) min_u = c->u[k];
            if (c->u[k] > max_u) max_u = c->u[k];
            if (c->v[k] < min_v) min_v = c->v[k];
            if (c->v[k] > max_v) max_v = c->v[k];
        }
        c->tex_u0 = min_u;
        c->tex_v0 = min_v;
        c->w = (short)(max_u - min_u + 1);
        c->h = (short)(max_v - min_v + 1);
        u8 abr = (u8)((q->tpage >> 5) & 3);
        u8 alpha;
        if (semi && abr == 1) {
            c->blend_mode = 1;
            alpha = 255;
        } else {
            c->blend_mode = 0;
            alpha = semi ? 160 : 255;
        }
        c->rgba[0] = pack_rgba(scale_psx_tex_rgb(q->r0), scale_psx_tex_rgb(q->g0), scale_psx_tex_rgb(q->b0), alpha);
    }
}

static C3D_Tex sDispSliceTex[2];
static bool sDispSliceTexInit[2] = { false, false };

static void draw_vram_dispbuf_vbo(int buf, GfxVtx *vbo, int *vtx_count,
                                  DrawBatch *batches, int *batch_count)
{
    int base_y = (buf & 1) ? 240 : 0;
    static const struct { short x; u16 tp_x; u16 w; } slices[2] = {
        { 0, 0, 256 },
        { 256, 256, 64 }
    };
    for (int s = 0; s < 2; s++) {
        u16 w = slices[s].w;
        if (!sDispSliceTexInit[s]) {
            if (!C3D_TexInit(&sDispSliceTex[s], w, 256, GPU_RGBA5551)) continue;
            C3D_TexSetFilter(&sDispSliceTex[s], GPU_NEAREST, GPU_NEAREST);
            C3D_TexSetWrap(&sDispSliceTex[s], GPU_CLAMP_TO_EDGE, GPU_CLAMP_TO_EDGE);
            sDispSliceTexInit[s] = true;
        }
        u16 *dst = (u16 *)sDispSliceTex[s].data;
        u32 tiles_x = w >> 3;
        for (u32 ty = 0; ty < 30; ty++) {
            int row_y = base_y + (int)(ty << 3);
            for (u32 tx = 0; tx < tiles_x; tx++) {
                u32 *tile32 = (u32 *)(dst + ((ty * tiles_x + tx) << 6));
                int vx = (int)slices[s].tp_x + (int)(tx << 3);
                for (int ly = 0; ly < 8; ly++) {
                    const u32 *row32 = (const u32 *)&sVram[((size_t)(row_y + ly) << 10) + vx];
                    int rb = kRowBase32[ly];
                    tile32[rb + 0] = psx32_to_5551(row32[0]);
                    tile32[rb + 2] = psx32_to_5551(row32[1]);
                    tile32[rb + 8] = psx32_to_5551(row32[2]);
                    tile32[rb + 10] = psx32_to_5551(row32[3]);
                }
            }
        }
        memset(dst + (30U * tiles_x << 6), 0, (size_t)2U * tiles_x * 128U);
        GSPGPU_FlushDataCache(sDispSliceTex[s].data, (size_t)w * 256U * 2U);

        if (*vtx_count + 6 > VBO_MAX_VERTS) break;
        float v_top = 1.0f;
        float v_bot = 1.0f - (240.0f / 256.0f);
        float x0 = (float)slices[s].x;
        float x1 = x0 + (float)w;
        int start = *vtx_count;
        GfxVtx *v = vbo + start;
        emit_vbo_vtx(&v[0], x0, 0.0f,   255, 255, 255, 255, 0.0f, v_top);
        emit_vbo_vtx(&v[1], x1, 0.0f,   255, 255, 255, 255, 1.0f, v_top);
        emit_vbo_vtx(&v[2], x1, 240.0f, 255, 255, 255, 255, 1.0f, v_bot);
        emit_vbo_vtx(&v[3], x0, 0.0f,   255, 255, 255, 255, 0.0f, v_top);
        emit_vbo_vtx(&v[4], x1, 240.0f, 255, 255, 255, 255, 1.0f, v_bot);
        emit_vbo_vtx(&v[5], x0, 240.0f, 255, 255, 255, 255, 0.0f, v_bot);
        *vtx_count += 6;

        DrawBatch *b = &batches[(*batch_count)++];
        b->start = start;
        b->count = 6;
        b->blend = 0;
        b->tev = 2;
        b->tex = &sDispSliceTex[s];
    }
}

void GsDrawOt(GsOT *otp)
{
#ifdef TEST_AUTO_FMV
    u64 draw_t0 = svcGetSystemTick();
#endif
#ifdef TEST_HW_LOG
    u64 hw_t0 = svcGetSystemTick();
#endif
    ensure_c3d_init();
    sFrameCounter++;
    sOtDrawnSinceSwap = true;
    if (!otp) return;

    OtQueue *q = find_or_alloc_queue(otp);
    if (q->count > 0) {
        for (int i = 0; i < q->count; i++) {
            const DrawCmd *c = &q->cmds[i];
            sSortItems[i].key = ((u64)(65535U - c->pri) << 32) | (u64)(0xFFFFFFFFU - c->seq);
            sSortItems[i].idx = (u16)i;
        }
        if (q->count > 1) {
            sort_items(sSortItems, q->count);
        }
    }

#ifdef TEST_AUTO_FMV
    u64 draw_t_qsort = svcGetSystemTick();
#endif
#ifdef TEST_HW_LOG
    u64 hw_tb0 = svcGetSystemTick();
#endif
    C3D_FrameBegin(0);
#ifdef TEST_HW_LOG
    u64 hw_tb1 = svcGetSystemTick();
#endif
#ifdef TEST_AUTO_FMV
    u64 draw_t_begin = svcGetSystemTick();
#endif
    C3D_RenderTargetClear(sTopTarget, C3D_CLEAR_COLOR, 0x000000FFU, 0);
    C3D_FrameDrawOn(sTopTarget);

    C3D_BindProgram(&sShaderProg);
    C3D_FVUnifMtx4x4(GPU_VERTEX_SHADER, sProjLoc, &sOrthoProj);

    C3D_AttrInfo *attr = C3D_GetAttrInfo();
    AttrInfo_Init(attr);
    AttrInfo_AddLoader(attr, 0, GPU_FLOAT, 2);
    AttrInfo_AddLoader(attr, 1, GPU_UNSIGNED_BYTE, 4);
    AttrInfo_AddLoader(attr, 2, GPU_FLOAT, 2);

    C3D_DepthTest(false, GPU_ALWAYS, GPU_WRITE_COLOR);
    C3D_CullFace(GPU_CULL_NONE);
    C3D_AlphaBlend(GPU_BLEND_ADD, GPU_BLEND_ADD, GPU_SRC_ALPHA, GPU_ONE_MINUS_SRC_ALPHA, GPU_SRC_ALPHA, GPU_ONE_MINUS_SRC_ALPHA);

    sVboIdx ^= 1;
    GfxVtx *vbo = sVboBufs[sVboIdx];
    int vtx_count = 0;
    int batch_count = 0;
    int cur_blend = 0;
    int cur_tev = 0;
    C3D_Tex *cur_tex = NULL;

    if (sDispBufDirty[sActiveBuff]) {
#ifdef TEST_AUTO_FMV
        sProfDispBufDraws++;
#endif
        draw_vram_dispbuf_vbo(sActiveBuff, vbo, &vtx_count, sDrawBatches, &batch_count);
        if (batch_count > 0) {
            cur_blend = sDrawBatches[batch_count - 1].blend;
            cur_tev = sDrawBatches[batch_count - 1].tev;
            cur_tex = sDrawBatches[batch_count - 1].tex;
        }
    }

    C3D_Tex *last_tex = NULL;
    u16 last_tpage = 0, last_clut = 0, last_w = 0, last_h = 0;
    u8 last_u0 = 0, last_v0 = 0;
    float last_inv_tw = 0.0f, last_inv_th = 0.0f;

    for (int si = 0; si < q->count; si++) {
        const DrawCmd *c = &q->cmds[sSortItems[si].idx];
        int target_blend = (c->type == CMD_POLY) ? (int)c->blend_mode : 0;
        int target_tev = 1;
        C3D_Tex *target_tex = NULL;
        float inv_tw = 0.0f, inv_th = 0.0f;
        u16 spr_sw = 0, spr_sh = 0;
        int nverts = 6;

        if (c->type == CMD_SPRITE || (c->type == CMD_POLY && c->is_tex)) {
            u8 req_u0, req_v0;
            u16 req_w, req_h;
            if (c->type == CMD_SPRITE) {
                spr_sw = (c->x[1] > 0.0f) ? (u16)c->x[1] : (u16)c->w;
                spr_sh = (c->y[1] > 0.0f) ? (u16)c->y[1] : (u16)c->h;
                req_u0 = c->u[0];
                req_v0 = c->v[0];
                req_w = spr_sw;
                req_h = spr_sh;
            } else {
                nverts = (c->num_verts == 4) ? 6 : 3;
                req_u0 = c->tex_u0;
                req_v0 = c->tex_v0;
                req_w = (u16)c->w;
                req_h = (u16)c->h;
            }
            u16 eff_clut = (((c->tpage >> 7) & 3) >= 2) ? 0 : c->clut;
            if (last_tex != NULL &&
                c->tpage == last_tpage && eff_clut == last_clut &&
                req_u0 == last_u0 && req_v0 == last_v0 &&
                req_w == last_w && req_h == last_h) {
                target_tex = last_tex;
                inv_tw = last_inv_tw;
                inv_th = last_inv_th;
#ifdef TEST_AUTO_FMV
                sProfTexHits++;
#endif
            } else {
                target_tex = get_psx_texture(c->tpage, eff_clut, req_u0, req_v0, req_w, req_h, &inv_tw, &inv_th);
                if (!target_tex) continue;
                last_tex = target_tex;
                last_tpage = c->tpage;
                last_clut = eff_clut;
                last_u0 = req_u0;
                last_v0 = req_v0;
                last_w = req_w;
                last_h = req_h;
                last_inv_tw = inv_tw;
                last_inv_th = inv_th;
            }
            target_tev = 2;
        } else if (c->type == CMD_POLY) {
            nverts = (c->num_verts == 4) ? 6 : 3;
        } else if (c->type != CMD_BOX && c->type != CMD_LINE) {
            continue;
        }

        if (vtx_count + nverts > VBO_MAX_VERTS) break;

        GfxVtx *v = vbo + vtx_count;
        if (c->type == CMD_BOX) {
            float x0 = c->x[0], y0 = c->y[0], x1 = x0 + c->w, y1 = y0 + c->h;
            u32 rgba = c->rgba[0];
            emit_vbo_vtx_rgba(&v[0], x0, y0, rgba, 0.0f, 0.0f);
            emit_vbo_vtx_rgba(&v[1], x1, y0, rgba, 0.0f, 0.0f);
            emit_vbo_vtx_rgba(&v[2], x1, y1, rgba, 0.0f, 0.0f);
            emit_vbo_vtx_rgba(&v[3], x0, y0, rgba, 0.0f, 0.0f);
            emit_vbo_vtx_rgba(&v[4], x1, y1, rgba, 0.0f, 0.0f);
            emit_vbo_vtx_rgba(&v[5], x0, y1, rgba, 0.0f, 0.0f);
        } else if (c->type == CMD_LINE) {
            float dx = c->x[1] - c->x[0];
            float dy = c->y[1] - c->y[0];
            float len = sqrtf(dx * dx + dy * dy);
            float nx = (len > 0.01f) ? (-dy / len) * 0.6f : 0.0f;
            float ny = (len > 0.01f) ? (dx / len) * 0.6f : 0.6f;
            u32 rgba0 = c->rgba[0], rgba1 = c->rgba[1];
            emit_vbo_vtx_rgba(&v[0], c->x[0] - nx, c->y[0] - ny, rgba0, 0.0f, 0.0f);
            emit_vbo_vtx_rgba(&v[1], c->x[0] + nx, c->y[0] + ny, rgba0, 0.0f, 0.0f);
            emit_vbo_vtx_rgba(&v[2], c->x[1] + nx, c->y[1] + ny, rgba1, 0.0f, 0.0f);
            emit_vbo_vtx_rgba(&v[3], c->x[0] - nx, c->y[0] - ny, rgba0, 0.0f, 0.0f);
            emit_vbo_vtx_rgba(&v[4], c->x[1] + nx, c->y[1] + ny, rgba1, 0.0f, 0.0f);
            emit_vbo_vtx_rgba(&v[5], c->x[1] - nx, c->y[1] - ny, rgba1, 0.0f, 0.0f);
        } else if (c->type == CMD_SPRITE) {
            float u1 = (float)spr_sw * inv_tw;
            float v_top = 1.0f;
            float v_bot = 1.0f - ((float)spr_sh * inv_th);
            float x0 = c->x[0], y0 = c->y[0], x1 = x0 + c->w, y1 = y0 + c->h;
            u32 rgba = c->rgba[0];
            emit_vbo_vtx_rgba(&v[0], x0, y0, rgba, 0.0f, v_top);
            emit_vbo_vtx_rgba(&v[1], x1, y0, rgba, u1,   v_top);
            emit_vbo_vtx_rgba(&v[2], x1, y1, rgba, u1,   v_bot);
            emit_vbo_vtx_rgba(&v[3], x0, y0, rgba, 0.0f, v_top);
            emit_vbo_vtx_rgba(&v[4], x1, y1, rgba, u1,   v_bot);
            emit_vbo_vtx_rgba(&v[5], x0, y1, rgba, 0.0f, v_bot);
        } else if (c->type == CMD_POLY) {
            float fu[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
            float fv[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
            if (c->is_tex) {
                for (int k = 0; k < c->num_verts; k++) {
                    fu[k] = ((float)(c->u[k] - c->tex_u0) + 0.5f) * inv_tw;
                    fv[k] = 1.0f - (((float)(c->v[k] - c->tex_v0) + 0.5f) * inv_th);
                }
            }
            u32 c0 = c->rgba[0];
            u32 c1 = c->is_gouraud ? c->rgba[1] : c0;
            u32 c2 = c->is_gouraud ? c->rgba[2] : c0;
            u32 c3 = c->is_gouraud ? c->rgba[3] : c0;
            emit_vbo_vtx_rgba(&v[0], c->x[0], c->y[0], c0, fu[0], fv[0]);
            emit_vbo_vtx_rgba(&v[1], c->x[1], c->y[1], c1, fu[1], fv[1]);
            emit_vbo_vtx_rgba(&v[2], c->x[2], c->y[2], c2, fu[2], fv[2]);
            if (c->num_verts == 4) {
                emit_vbo_vtx_rgba(&v[3], c->x[1], c->y[1], c1, fu[1], fv[1]);
                emit_vbo_vtx_rgba(&v[4], c->x[3], c->y[3], c3, fu[3], fv[3]);
                emit_vbo_vtx_rgba(&v[5], c->x[2], c->y[2], c2, fu[2], fv[2]);
            }
        }

        bool state_changed = (batch_count == 0) ||
                             (target_blend != cur_blend) ||
                             (target_tev != cur_tev) ||
                             (target_tev == 2 && target_tex != cur_tex);
        if (state_changed) {
            DrawBatch *b = &sDrawBatches[batch_count++];
            b->start = vtx_count;
            b->count = nverts;
            b->blend = (u8)target_blend;
            b->tev = (u8)target_tev;
            b->tex = target_tex;
            cur_blend = target_blend;
            cur_tev = target_tev;
            if (target_tev == 2) cur_tex = target_tex;
        } else {
            sDrawBatches[batch_count - 1].count += nverts;
        }
        vtx_count += nverts;
    }

#ifdef TEST_AUTO_FMV
    u64 draw_t_phaseA_end = svcGetSystemTick();
#endif
    if (vtx_count > 0) {
        GSPGPU_FlushDataCache(vbo, (u32)vtx_count * (u32)sizeof(GfxVtx));
    }

    C3D_SetBufInfo(&sVboBufInfo[sVboIdx]);

    int sub_blend = 0;
    int sub_tev = 0;
    C3D_Tex *sub_tex = NULL;
    for (int bi = 0; bi < batch_count; bi++) {
        const DrawBatch *b = &sDrawBatches[bi];
        if ((int)b->blend != sub_blend) {
            sub_blend = (int)b->blend;
            if (sub_blend == 1) {
                C3D_AlphaBlend(GPU_BLEND_ADD, GPU_BLEND_ADD, GPU_SRC_ALPHA, GPU_ONE, GPU_SRC_ALPHA, GPU_ONE);
            } else {
                C3D_AlphaBlend(GPU_BLEND_ADD, GPU_BLEND_ADD, GPU_SRC_ALPHA, GPU_ONE_MINUS_SRC_ALPHA, GPU_SRC_ALPHA, GPU_ONE_MINUS_SRC_ALPHA);
            }
        }
        if (b->tev == 2 && b->tex != sub_tex) {
            C3D_TexBind(0, b->tex);
            sub_tex = b->tex;
        }
        if ((int)b->tev != sub_tev) {
            sub_tev = (int)b->tev;
            C3D_SetTexEnv(0, (sub_tev == 2) ? &sTevTextured : &sTevColorOnly);
        }
        C3D_DrawArrays(GPU_TRIANGLES, b->start, b->count);
    }
#ifdef TEST_AUTO_FMV
    u64 draw_t_loop_end = svcGetSystemTick();
#endif

#ifdef LANG_EN
    extern void pal_en_subs_draw(void);
    if (sub_blend != 0) {
        C3D_AlphaBlend(GPU_BLEND_ADD, GPU_BLEND_ADD, GPU_SRC_ALPHA, GPU_ONE_MINUS_SRC_ALPHA, GPU_SRC_ALPHA, GPU_ONE_MINUS_SRC_ALPHA);
    }
    if (sub_tev != 2) {
        C3D_SetTexEnv(0, &sTevTextured);
    }
    C3D_AttrInfo *imm_attr = C3D_GetAttrInfo();
    AttrInfo_Init(imm_attr);
    AttrInfo_AddLoader(imm_attr, 0, GPU_FLOAT, 3);
    AttrInfo_AddLoader(imm_attr, 1, GPU_FLOAT, 4);
    AttrInfo_AddLoader(imm_attr, 2, GPU_FLOAT, 2);
    pal_en_subs_draw();
#endif
#ifdef TEST_AUTO_FMV
    int log_this_draw = 0;
    {
        extern int gTestAfter265;
        extern int gTrackIndex;
        extern unsigned char gTrackXaFile;
        extern u_char gXaReading;
        if (gTestAfter265) {
            extern void pal_fmv_log(const char *fmt, ...);
            static int sDrawLogCount = 0;
            static int sXaDrawLogCount = 0;
            if (sDrawLogCount < 5 || (gXaReading && sXaDrawLogCount < 5)) {
                uintptr_t sp_val;
                __asm__ volatile("mov %0, sp" : "=r"(sp_val));
                if (gXaReading) sXaDrawLogCount++;
                sDrawLogCount++;
                log_this_draw = sDrawLogCount;
                pal_fmv_log("[FMV] GsDrawOt #%d trk=%d xa=%u xard=%u sp=0x%08lx\n",
                            sDrawLogCount, gTrackIndex, gTrackXaFile, gXaReading, (unsigned long)sp_val);
            }
        }
    }
    u64 draw_t_end_pre = svcGetSystemTick();
#endif

#ifdef TEST_HW_LOG
    u64 hw_te0 = svcGetSystemTick();
#endif
    C3D_FrameEnd(0);
#ifdef TEST_HW_LOG
    {
        u64 hw_te1 = svcGetSystemTick();
        double tot_ms = (double)(hw_te1 - hw_t0) / CPU_TICKS_PER_MSEC;
        double beg_ms = (double)(hw_tb1 - hw_tb0) / CPU_TICKS_PER_MSEC;
        double end_ms = (double)(hw_te1 - hw_te0) / CPU_TICKS_PER_MSEC;
        extern void pal_hw_log(const char *fmt, ...);
        if (tot_ms > 50.0 || beg_ms > 20.0 || end_ms > 20.0) {
            pal_hw_log("[HW] SLOW GsDrawOt tot=%.1fms begin=%.1fms end=%.1fms\n", tot_ms, beg_ms, end_ms);
        }
        extern short gXaReading;
        extern int gXaSector, gXaStartSector, gXaEndSector;
        extern int gTrackIndex;
        extern unsigned char gTrackXaFile;
        static short sPrevXa = -1;
        static u64 sLastXaLog = 0;
        if (gXaReading != sPrevXa) {
            sPrevXa = gXaReading;
            sLastXaLog = hw_te1;
            pal_hw_log("[HW] XA state=%d trk=%d xa=%u sec=%d..%d (cur=%d)\n",
                       (int)gXaReading, gTrackIndex, (unsigned)gTrackXaFile,
                       gXaStartSector, gXaEndSector, gXaSector);
        } else if (gXaReading && (double)(hw_te1 - sLastXaLog) > 500.0 * CPU_TICKS_PER_MSEC) {
            sLastXaLog = hw_te1;
            pal_hw_log("[HW] XA tick sec=%d/%d (start=%d) draw=%.1fms\n",
                       gXaSector, gXaEndSector, gXaStartSector, tot_ms);
        }
    }
#endif
#ifdef TEST_AUTO_FMV
    u64 now_t = svcGetSystemTick();
    u64 draw_dt = now_t - draw_t0;
    u64 body_dt = now_t - draw_t_begin;
    {
        extern int gTestAfter265;
        static u64 sLastProfT = 0;
        static u32 sProfFrames = 0;
        static u64 sProfDrawSum = 0;
        static u64 sProfBodySum = 0;
        static u64 sProfQsortSum = 0;
        static u64 sProfBeginSum = 0;
        static u64 sProfLoopSum = 0;
        static u64 sProfPhaseASum = 0;
        static u32 sProfBatchesSum = 0;
        static u32 sProfVertsSum = 0;
        static u64 sProfSubSum = 0;
        static u64 sProfEndSum = 0;
        static u32 sProfCmdsSum = 0;
        if (gTestAfter265) {
            if (sLastProfT == 0) {
                sLastProfT = now_t;
                reset_prof_stats();
            } else {
                sProfFrames++;
                sProfDrawSum += draw_dt;
                sProfBodySum += body_dt;
                sProfQsortSum += (draw_t_qsort - draw_t0);
                sProfBeginSum += (draw_t_begin - draw_t_qsort);
                sProfLoopSum += (draw_t_loop_end - draw_t_begin);
                sProfPhaseASum += (draw_t_phaseA_end - draw_t_begin);
                sProfBatchesSum += (u32)batch_count;
                sProfVertsSum += (u32)vtx_count;
                sProfSubSum += (draw_t_end_pre - draw_t_loop_end);
                sProfEndSum += (now_t - draw_t_end_pre);
                sProfCmdsSum += (u32)q->count;
                if ((sProfFrames % 20) == 0) {
                    extern void pal_fmv_log(const char *fmt, ...);
                    const double k = 1.0 / CPU_TICKS_PER_MSEC;
                    double spanMs = (double)(now_t - sLastProfT) * k;
                    double drawMs = (double)sProfDrawSum * k;
                    double bodyMs = (double)sProfBodySum * k;
                    double qsortMs = (double)sProfQsortSum * k;
                    double beginMs = (double)sProfBeginSum * k;
                    double loopMs = (double)sProfLoopSum * k;
                    double subMs = (double)sProfSubSum * k;
                    double endMs = (double)sProfEndSum * k;
                    double obj4Ms = (double)sProfObj4Ticks * k;
                    double vsyncMs = (double)gProfVsyncTicks * k;
                    double loadMs = (double)sProfLoadImgTicks * k;
                    double moveMs = (double)sProfMoveImgTicks * k;
                    double clearMs = (double)sProfClearImgTicks * k;
                    double storeMs = (double)sProfStoreImgTicks * k;
                    double imgMs = loadMs + moveMs + clearMs + storeMs;
                    double sprMs = (double)sProfSortSprTicks * k;
                    double swapMs = (double)sProfSwapTicks * k;
                    double cdpollMs = (double)gProfCdPollTicks * k;
                    double otherMs = spanMs - (drawMs + vsyncMs + obj4Ms + imgMs + sprMs + swapMs + cdpollMs);

                    pal_fmv_log("[FMV] PROF 20f=%.2fms (%.1ffps) draw=%.2f body=%.2f (qsort=%.2f begin=%.2f loop=%.2f[A=%.2f B=%.2f b=%lu v=%lu] sub=%.2f end=%.2f) obj4=%.2f(%lu) vs=%.2f(%lu) img=%.2f other=%.2f\n",
                                spanMs, spanMs > 0.0 ? (20000.0 / spanMs) : 0.0,
                                drawMs, bodyMs, qsortMs, beginMs, loopMs,
                                (double)sProfPhaseASum * k, loopMs - (double)sProfPhaseASum * k,
                                (unsigned long)(sProfBatchesSum / 20U), (unsigned long)(sProfVertsSum / 20U),
                                subMs, endMs,
                                obj4Ms, (unsigned long)sProfObj4Calls,
                                vsyncMs, (unsigned long)gProfVsyncCalls,
                                imgMs, otherMs);

                    pal_fmv_log("[FMV] PROF_TEX qAvg=%.1f hit=%lu miss=%lu alloc=%lu missMs=%.2f (initMs=%.2f) dispbuf=%lu spr=%.2f(%lu) swap=%.2f(%lu)\n",
                                (double)sProfCmdsSum / 20.0,
                                (unsigned long)sProfTexHits, (unsigned long)sProfTexMisses, (unsigned long)sProfTexAllocs,
                                (double)sProfTexMissTicks * k, (double)sProfTexInitTicks * k,
                                (unsigned long)sProfDispBufDraws,
                                sprMs, (unsigned long)sProfSortSprCalls,
                                swapMs, (unsigned long)sProfSwapCalls);

                    pal_fmv_log("[FMV] PROF_VS tot=%.2f pump=%.2f(%lu cd=%.2f xa=%.2f aud=%.2f) vbl=%.2f cb=%.2f cdpoll=%.2f(%lu)\n",
                                vsyncMs, (double)gProfVsyncPumpTicks * k, (unsigned long)gProfCdPumpCalls,
                                (double)gProfCdPumpAllTicks * k, (double)gProfCdPumpXaTicks * k, (double)gProfCdPumpAudioTicks * k,
                                (double)gProfVsyncVblTicks * k, (double)gProfVsyncCbTicks * k,
                                cdpollMs, (unsigned long)gProfCdPollCalls);

                    pal_fmv_log("[FMV] PROF_GTE prim=%lu lit=%lu nclip3=%lu rtp=%lu rotM=%lu compM=%lu mulM=%lu appM=%lu appLV=%lu trig=%lu sqrt=%lu\n",
                                (unsigned long)sProfObj4Prims, (unsigned long)sProfObj4LitCalls,
                                gProfGteNclip3Calls, gProfGteRtpCalls,
                                gProfGteRotMtxCalls, gProfGteCompMtxCalls, gProfGteMulMtxCalls,
                                gProfGteApplyMtxCalls, gProfGteApplyRotLVCalls,
                                gProfGteTrigCalls, gProfGteSqrtCalls);
                    pal_fmv_log("[FMV] PROF_OTH rotM=%.2f compM=%.2f nitrbs=%.2f mdec=%.2f(wait=%.2f wrk=%.2f mbs=%lu blk=%lu/%lu) pad=%.2f\n",
                                (double)gProfGteRotMtxTicks * k, (double)gProfGteCompMtxTicks * k,
                                (double)gProfNitrbsTicks * k, (double)gProfMdecTicks * k,
                                (double)gProfMdecWaitTicks * k, (double)gProfMdecWorkerTicks * k,
                                (unsigned long)gProfMdecMbs, (unsigned long)gProfMdecDcBlocks, (unsigned long)gProfMdecBlocks,
                                (double)gProfPadTicks * k);

                    if (sProfLoadImgCalls || sProfMoveImgCalls || sProfClearImgCalls || sProfStoreImgCalls) {
                        char rbuf[384];
                        int rpos = 0;
                        rbuf[0] = '\0';
                        for (int ri = 0; ri < sProfImgRegionCount && rpos < (int)sizeof(rbuf) - 48; ri++) {
                            const ProfImgRegion *r = &sProfImgRegions[ri];
                            rpos += snprintf(rbuf + rpos, sizeof(rbuf) - (size_t)rpos, " %c(%d,%d,%d,%d)x%lu",
                                             r->op, (int)r->x, (int)r->y, (int)r->w, (int)r->h, (unsigned long)r->count);
                        }
                        if (sProfImgRegionOverflow > 0 && rpos < (int)sizeof(rbuf) - 24) {
                            snprintf(rbuf + rpos, sizeof(rbuf) - (size_t)rpos, " +%lu_more", (unsigned long)sProfImgRegionOverflow);
                        }
                        pal_fmv_log("[FMV] PROF_IMG L=%.2f(%lu) M=%.2f(%lu) C=%.2f(%lu) S=%.2f(%lu)%s\n",
                                    loadMs, (unsigned long)sProfLoadImgCalls,
                                    moveMs, (unsigned long)sProfMoveImgCalls,
                                    clearMs, (unsigned long)sProfClearImgCalls,
                                    storeMs, (unsigned long)sProfStoreImgCalls,
                                    rbuf);
                    }

                    sLastProfT = now_t;
                    sProfDrawSum = 0;
                    sProfBodySum = 0;
                    sProfQsortSum = 0;
                    sProfBeginSum = 0;
                    sProfLoopSum = 0;
                    sProfPhaseASum = 0;
                    sProfBatchesSum = 0;
                    sProfVertsSum = 0;
                    sProfSubSum = 0;
                    sProfEndSum = 0;
                    sProfCmdsSum = 0;
                    reset_prof_stats();
                }
            }
        }
    }
    if ((double)draw_dt > 100.0 * CPU_TICKS_PER_MSEC) {
        extern void pal_fmv_log(const char *fmt, ...);
        pal_fmv_log("[FMV] SLOW GsDrawOt dt=%.1fms q=%d\n", (double)draw_dt / CPU_TICKS_PER_MSEC, q->count);
    }
    if (log_this_draw) {
        extern void pal_fmv_log(const char *fmt, ...);
        uintptr_t sp_val;
        __asm__ volatile("mov %0, sp" : "=r"(sp_val));
        pal_fmv_log("[FMV] GsDrawOt #%d end sp=0x%08lx\n", log_this_draw, (unsigned long)sp_val);
    }
#endif
}

void GsSwapDispBuff(void)
{
    if (!aptMainLoop()) {
        exit(0);
    }
#ifdef TEST_AUTO_FMV
    u64 t0 = svcGetSystemTick();
#endif
    if (!sOtDrawnSinceSwap && sDispBufDirty[sActiveBuff]) {
        ensure_c3d_init();
        sFrameCounter++;
        C3D_FrameBegin(0);
        C3D_RenderTargetClear(sTopTarget, C3D_CLEAR_COLOR, 0x000000FFU, 0);
        C3D_FrameDrawOn(sTopTarget);
        C3D_BindProgram(&sShaderProg);
        C3D_FVUnifMtx4x4(GPU_VERTEX_SHADER, sProjLoc, &sOrthoProj);
        C3D_AttrInfo *attr = C3D_GetAttrInfo();
        AttrInfo_Init(attr);
        AttrInfo_AddLoader(attr, 0, GPU_FLOAT, 2);
        AttrInfo_AddLoader(attr, 1, GPU_UNSIGNED_BYTE, 4);
        AttrInfo_AddLoader(attr, 2, GPU_FLOAT, 2);
        C3D_DepthTest(false, GPU_ALWAYS, GPU_WRITE_COLOR);
        C3D_CullFace(GPU_CULL_NONE);
        C3D_AlphaBlend(GPU_BLEND_ADD, GPU_BLEND_ADD, GPU_SRC_ALPHA, GPU_ONE_MINUS_SRC_ALPHA, GPU_SRC_ALPHA, GPU_ONE_MINUS_SRC_ALPHA);

        sVboIdx ^= 1;
        GfxVtx *vbo = sVboBufs[sVboIdx];
        int vtx_count = 0;
        int batch_count = 0;
        draw_vram_dispbuf_vbo(sActiveBuff, vbo, &vtx_count, sDrawBatches, &batch_count);
        if (vtx_count > 0) {
            GSPGPU_FlushDataCache(vbo, (u32)vtx_count * (u32)sizeof(GfxVtx));
        }
        C3D_SetBufInfo(&sVboBufInfo[sVboIdx]);
        C3D_SetTexEnv(0, &sTevTextured);
        for (int bi = 0; bi < batch_count; bi++) {
            C3D_TexBind(0, sDrawBatches[bi].tex);
            C3D_DrawArrays(GPU_TRIANGLES, sDrawBatches[bi].start, sDrawBatches[bi].count);
        }

        C3D_FrameEnd(0);
    }
    sOtDrawnSinceSwap = false;
    sActiveBuff ^= 1;
#ifdef TEST_AUTO_FMV
    sProfSwapTicks += (svcGetSystemTick() - t0);
    sProfSwapCalls++;
#endif
}

int GsGetActiveBuff(void) { return sActiveBuff; }
void GsSetWorkBase(PACKET *base_addr) { sWorkBase = base_addr; GsOUT_PACKET_P = base_addr; }
PACKET *GsGetWorkBase(void) { return sWorkBase; }

void GsMapModelingData(u_long *p)
{
    if (!p) return;
    if (p[0] & 1U) return;
    p[0] |= 1U;
    u_long nobj = p[1];
    u_char *base = (u_char *)&p[2];
    struct TMD_STRUCT *objs = (struct TMD_STRUCT *)base;
    for (u_long i = 0; i < nobj; i++) {
        objs[i].vertop = (u_long *)(base + (uintptr_t)objs[i].vertop);
        objs[i].nortop = (u_long *)(base + (uintptr_t)objs[i].nortop);
        objs[i].primtop = (u_long *)(base + (uintptr_t)objs[i].primtop);
    }
}

void GsLinkObject4(u_long tmd_base, GsDOBJ2 *objp, int n)
{
    if (!objp || !tmd_base || n < 0) return;
    struct TMD_STRUCT *objs = (struct TMD_STRUCT *)tmd_base;
    objp->tmd = (u_long *)&objs[n];
}

typedef struct {
    u16 tpage;
    u16 clut;
    u8  min_u, min_v, max_u, max_v;
} TmdTexBounds;

static void add_tmd_tex_bounds(TmdTexBounds *bounds, int *count, int max_count,
                               u16 tpage, u16 clut, const u8 *u, const u8 *v, int nverts)
{
    for (int i = 0; i < *count; i++) {
        if (bounds[i].tpage == tpage && bounds[i].clut == clut) {
            for (int k = 0; k < nverts; k++) {
                if (u[k] < bounds[i].min_u) bounds[i].min_u = u[k];
                if (u[k] > bounds[i].max_u) bounds[i].max_u = u[k];
                if (v[k] < bounds[i].min_v) bounds[i].min_v = v[k];
                if (v[k] > bounds[i].max_v) bounds[i].max_v = v[k];
            }
            return;
        }
    }
    if (*count < max_count) {
        TmdTexBounds *b = &bounds[(*count)++];
        b->tpage = tpage;
        b->clut = clut;
        b->min_u = b->max_u = u[0];
        b->min_v = b->max_v = v[0];
        for (int k = 1; k < nverts; k++) {
            if (u[k] < b->min_u) b->min_u = u[k];
            if (u[k] > b->max_u) b->max_u = u[k];
            if (v[k] < b->min_v) b->min_v = v[k];
            if (v[k] > b->max_v) b->max_v = v[k];
        }
    }
}

static const TmdTexBounds *find_tmd_tex_bounds(const TmdTexBounds *bounds, int count,
                                                u16 tpage, u16 clut)
{
    for (int i = 0; i < count; i++) {
        if (bounds[i].tpage == tpage && bounds[i].clut == clut) {
            return &bounds[i];
        }
    }
    return NULL;
}

#define TMD_BOUNDS_CACHE_SIZE 256
typedef struct {
    const u_long *primtop;
    u_long        primn;
    int           num_bounds;
    TmdTexBounds  bounds[16];
} TmdBoundsCacheEntry;

static TmdBoundsCacheEntry sTmdBoundsCache[TMD_BOUNDS_CACHE_SIZE];

#define OBJ4_CACHE_MAX 512
static u32   sObj4VStamp[OBJ4_CACHE_MAX];
static long  sObj4VSxy[OBJ4_CACHE_MAX];
static long  sObj4VZ[OBJ4_CACHE_MAX];
static long  sObj4VFlg[OBJ4_CACHE_MAX];
static float sObj4VX[OBJ4_CACHE_MAX];
static float sObj4VY[OBJ4_CACHE_MAX];

static u32   sObj4NStamp[OBJ4_CACHE_MAX];
static float sObj4NLR[OBJ4_CACHE_MAX];
static float sObj4NLG[OBJ4_CACHE_MAX];
static float sObj4NLB[OBJ4_CACHE_MAX];
static u32   sObj4Gen = 1;

static inline float inv_sqrt_fast(float x)
{
    float half = 0.5f * x;
    u32 i;
    memcpy(&i, &x, sizeof(i));
    i = 0x5f3759dfU - (i >> 1);
    float y;
    memcpy(&y, &i, sizeof(y));
    y = y * (1.5f - half * y * y);
    y = y * (1.5f - half * y * y);
    return y;
}

static inline void compute_normal_light(const SVECTOR *n_local,
                                        float *out_lr, float *out_lg, float *out_lb)
{
#ifdef TEST_AUTO_FMV
    sProfObj4LitCalls++;
#endif
    u32 mask = sActiveLightMask;
    if (mask == 0) {
        *out_lr = sAmbientR;
        *out_lg = sAmbientG;
        *out_lb = sAmbientB;
        return;
    }

    bool use_local = sUseLocalLights;
    float nx, ny, nz;
    if (use_local) {
        nx = (float)n_local->vx;
        ny = (float)n_local->vy;
        nz = (float)n_local->vz;
    } else {
        VECTOR nw;
        gte_apply_mtx_fast(&sLightWorldMtx, n_local, &nw);
        nx = (float)nw.vx;
        ny = (float)nw.vy;
        nz = (float)nw.vz;
    }
    float nlen_sq = nx * nx + ny * ny + nz * nz;
    if (nlen_sq > 1e-8f) {
        float inv_len = inv_sqrt_fast(nlen_sq);
        nx *= inv_len;
        ny *= inv_len;
        nz *= inv_len;
    } else {
        nx = 0.0f; ny = 0.0f; nz = 0.0f;
    }

    float lr = sAmbientR;
    float lg = sAmbientG;
    float lb = sAmbientB;
    while (mask) {
        int i = __builtin_ctz(mask);
        mask &= mask - 1U;
        float lx = use_local ? sLocalLightX[i] : sLights[i].nx;
        float ly = use_local ? sLocalLightY[i] : sLights[i].ny;
        float lz = use_local ? sLocalLightZ[i] : sLights[i].nz;
        float dot = nx * lx + ny * ly + nz * lz;
        if (dot > 0.0f) {
            lr += dot * sLights[i].r;
            lg += dot * sLights[i].g;
            lb += dot * sLights[i].b;
        }
    }
    *out_lr = lr;
    *out_lg = lg;
    *out_lb = lb;
}

static inline u32 clamp_pack_rgb(float fr, float fg, float fb, u8 alpha)
{
    if (fr < 0.0f) fr = 0.0f; else if (fr > 255.0f) fr = 255.0f;
    if (fg < 0.0f) fg = 0.0f; else if (fg > 255.0f) fg = 255.0f;
    if (fb < 0.0f) fb = 0.0f; else if (fb > 255.0f) fb = 255.0f;
    return pack_rgba((u8)(fr + 0.5f), (u8)(fg + 0.5f), (u8)(fb + 0.5f), alpha);
}

static inline u32 apply_light_and_fog(float lr, float lg, float lb,
                                      u8 base_r, u8 base_g, u8 base_b,
                                      u8 alpha, long z_eye)
{
    float fr = (float)base_r * lr;
    float fg = (float)base_g * lg;
    float fb = (float)base_b * lb;

    if (sLightMode != 1 || z_eye <= 0) {
        return clamp_pack_rgb(fr, fg, fb, alpha);
    }

    float fog_p = ((float)sFogParam.dqa + (float)sFogParam.dqb / (4096.0f * (float)z_eye)) * (1.0f / 4096.0f);
    if (fog_p < 0.0f) fog_p = 0.0f;
    if (fog_p > 1.0f) fog_p = 1.0f;
    float one_minus = 1.0f - fog_p;
    fr = fr * one_minus + (float)sFogParam.rfc * fog_p;
    fg = fg * one_minus + (float)sFogParam.gfc * fog_p;
    fb = fb * one_minus + (float)sFogParam.bfc * fog_p;
    return clamp_pack_rgb(fr, fg, fb, alpha);
}

static SVECTOR scale_tmd_vertex(SVECTOR v, long scale)
{
    if (scale > 0 && scale < 16) {
        v.vx = (short)(v.vx << scale);
        v.vy = (short)(v.vy << scale);
        v.vz = (short)(v.vz << scale);
    } else if (scale < 0 && scale > -16) {
        v.vx = (short)(v.vx >> (-scale));
        v.vy = (short)(v.vy >> (-scale));
        v.vz = (short)(v.vz >> (-scale));
    }
    return v;
}

static void GsSortObject4_inner(GsDOBJ2 *objp, GsOT *ot, int shift, u_long *scratch);

void GsSortObject4(GsDOBJ2 *objp, GsOT *ot, int shift, u_long *scratch)
{
#ifdef TEST_AUTO_FMV
    u64 t0 = svcGetSystemTick();
    sProfObj4Calls++;
    GsSortObject4_inner(objp, ot, shift, scratch);
    sProfObj4Ticks += (svcGetSystemTick() - t0);
#else
    GsSortObject4_inner(objp, ot, shift, scratch);
#endif
}

static void GsSortObject4_inner(GsDOBJ2 *objp, GsOT *ot, int shift, u_long *scratch)
{
    (void)scratch;
    if (!objp || !ot || !objp->tmd) return;
    if (objp->attribute & GsDOFF) return;

    const struct TMD_STRUCT *tmd = (const struct TMD_STRUCT *)objp->tmd;
    if (!tmd->vertop || !tmd->primtop || tmd->primn == 0) return;

    const SVECTOR *verts = (const SVECTOR *)tmd->vertop;
    const SVECTOR *norms = (const SVECTOR *)tmd->nortop;

    /* Pass 1 (cached by primtop): gather per-(tpage, clut) UV bounding boxes */
    u32 tb_hash = (u32)((((uintptr_t)tmd->primtop >> 4) * 0x9E3779B1U) >> 24) & (TMD_BOUNDS_CACHE_SIZE - 1);
    TmdBoundsCacheEntry *tb_entry = &sTmdBoundsCache[tb_hash];
    if (tb_entry->primtop != tmd->primtop || tb_entry->primn != tmd->primn) {
        tb_entry->primtop = tmd->primtop;
        tb_entry->primn = tmd->primn;
        tb_entry->num_bounds = 0;
        const u_long *p1 = (const u_long *)tmd->primtop;
        for (u_long i = 0; i < tmd->primn; i++) {
            u_long hdr = *p1++;
            u8 mode = (u8)((hdr >> 24) & 0xFF);
            u8 ilen = (u8)((hdr >> 8) & 0xFF);
            if ((mode & 0xE0) == 0x20 && (mode & 0x04) && ilen >= 3) {
                bool is_quad = (mode & 0x08) != 0;
                u16 clut = (u16)((p1[0] >> 16) & 0xFFFF);
                u16 tpage = (u16)((p1[1] >> 16) & 0xFFFF);
                u8 u[4], v[4];
                u[0] = (u8)(p1[0] & 0xFF); v[0] = (u8)((p1[0] >> 8) & 0xFF);
                u[1] = (u8)(p1[1] & 0xFF); v[1] = (u8)((p1[1] >> 8) & 0xFF);
                u[2] = (u8)(p1[2] & 0xFF); v[2] = (u8)((p1[2] >> 8) & 0xFF);
                if (is_quad && ilen >= 4) {
                    u[3] = (u8)(p1[3] & 0xFF); v[3] = (u8)((p1[3] >> 8) & 0xFF);
                }
                add_tmd_tex_bounds(tb_entry->bounds, &tb_entry->num_bounds, 16,
                                   tpage, clut, u, v, is_quad ? 4 : 3);
            }
            p1 += ilen;
        }
    }
    const TmdTexBounds *tex_bounds = tb_entry->bounds;
    int num_tex_bounds = tb_entry->num_bounds;

    bool obj_semi = (objp->attribute & GsALON) != 0;
    u8 obj_abr = (u8)((objp->attribute >> 28) & 3);
    long max_pri = (ot->length > 0 && ot->length <= 16) ? ((1L << ot->length) - 1L) : 16383L;

    bool use_vcache = (tmd->vern <= OBJ4_CACHE_MAX);
    bool use_ncache = (tmd->norn <= OBJ4_CACHE_MAX);
    if (++sObj4Gen == 0) {
        memset(sObj4VStamp, 0, sizeof(sObj4VStamp));
        memset(sObj4NStamp, 0, sizeof(sObj4NStamp));
        sObj4Gen = 1;
    }
    u32 gen = sObj4Gen;
    OtQueue *q = find_or_alloc_queue(ot);

    /* Pass 2: transform, cull, light, and queue each polygon primitive */
    const u_long *p = (const u_long *)tmd->primtop;
    for (u_long i = 0; i < tmd->primn; i++) {
        u_long hdr = *p++;
        u8 mode = (u8)((hdr >> 24) & 0xFF);
        u8 flag = (u8)((hdr >> 16) & 0xFF);
        u8 ilen = (u8)((hdr >> 8) & 0xFF);
        const u_long *next_p = p + ilen;

        if ((mode & 0xE0) != 0x20) {
            p = next_p;
            continue;
        }
#ifdef TEST_AUTO_FMV
        sProfObj4Prims++;
#endif

        bool is_gouraud = (mode & 0x10) != 0;
        bool is_quad = (mode & 0x08) != 0;
        bool is_tex = (mode & 0x04) != 0;
        bool is_prim_semi = (mode & 0x02) != 0;
        bool is_unlit = ((flag & 0x01) != 0) || ((mode & 0x01) != 0);
        bool is_dbl = (flag & 0x02) != 0;
        bool is_grad = (flag & 0x04) != 0;
        int nverts = is_quad ? 4 : 3;

        u16 clut = 0, tpage = 0;
        u8 u[4] = {0}, v[4] = {0};
        u8 br[4] = {255, 255, 255, 255};
        u8 bg[4] = {255, 255, 255, 255};
        u8 bb[4] = {255, 255, 255, 255};
        u16 v_idx[4] = {0}, n_idx[4] = {0};
        int idx = 0;

        if (is_tex) {
            clut = (u16)((p[0] >> 16) & 0xFFFF);
            tpage = (u16)((p[1] >> 16) & 0xFFFF);
            u[0] = (u8)(p[0] & 0xFF); v[0] = (u8)((p[0] >> 8) & 0xFF);
            u[1] = (u8)(p[1] & 0xFF); v[1] = (u8)((p[1] >> 8) & 0xFF);
            u[2] = (u8)(p[2] & 0xFF); v[2] = (u8)((p[2] >> 8) & 0xFF);
            idx = 3;
            if (is_quad) {
                u[3] = (u8)(p[3] & 0xFF); v[3] = (u8)((p[3] >> 8) & 0xFF);
                idx = 4;
            }
            if (is_unlit) {
                int ncol = (is_gouraud && is_grad) ? nverts : 1;
                for (int k = 0; k < ncol; k++) {
                    u_long cw = p[idx++];
                    br[k] = scale_psx_tex_rgb((u8)(cw & 0xFF));
                    bg[k] = scale_psx_tex_rgb((u8)((cw >> 8) & 0xFF));
                    bb[k] = scale_psx_tex_rgb((u8)((cw >> 16) & 0xFF));
                }
                v_idx[0] = (u16)(p[idx] & 0xFFFF);
                v_idx[1] = (u16)((p[idx] >> 16) & 0xFFFF);
                v_idx[2] = (u16)(p[idx + 1] & 0xFFFF);
                if (is_quad) v_idx[3] = (u16)((p[idx + 1] >> 16) & 0xFFFF);
            } else if (!is_gouraud) {
                n_idx[0] = (u16)(p[idx] & 0xFFFF);
                v_idx[0] = (u16)((p[idx] >> 16) & 0xFFFF);
                v_idx[1] = (u16)(p[idx + 1] & 0xFFFF);
                v_idx[2] = (u16)((p[idx + 1] >> 16) & 0xFFFF);
                if (is_quad) v_idx[3] = (u16)(p[idx + 2] & 0xFFFF);
            } else {
                for (int k = 0; k < nverts; k++) {
                    n_idx[k] = (u16)(p[idx + k] & 0xFFFF);
                    v_idx[k] = (u16)((p[idx + k] >> 16) & 0xFFFF);
                }
            }
        } else {
            br[0] = (u8)(p[0] & 0xFF);
            bg[0] = (u8)((p[0] >> 8) & 0xFF);
            bb[0] = (u8)((p[0] >> 16) & 0xFF);
            idx = 1;
            if (is_unlit) {
                if (is_gouraud && is_grad) {
                    for (int k = 1; k < nverts; k++) {
                        u_long cw = p[idx++];
                        br[k] = (u8)(cw & 0xFF);
                        bg[k] = (u8)((cw >> 8) & 0xFF);
                        bb[k] = (u8)((cw >> 16) & 0xFF);
                    }
                }
                v_idx[0] = (u16)(p[idx] & 0xFFFF);
                v_idx[1] = (u16)((p[idx] >> 16) & 0xFFFF);
                v_idx[2] = (u16)(p[idx + 1] & 0xFFFF);
                if (is_quad) v_idx[3] = (u16)((p[idx + 1] >> 16) & 0xFFFF);
            } else if (!is_gouraud) {
                n_idx[0] = (u16)(p[idx] & 0xFFFF);
                v_idx[0] = (u16)((p[idx] >> 16) & 0xFFFF);
                v_idx[1] = (u16)(p[idx + 1] & 0xFFFF);
                v_idx[2] = (u16)((p[idx + 1] >> 16) & 0xFFFF);
                if (is_quad) v_idx[3] = (u16)(p[idx + 2] & 0xFFFF);
            } else {
                for (int k = 0; k < nverts; k++) {
                    n_idx[k] = (u16)(p[idx + k] & 0xFFFF);
                    v_idx[k] = (u16)((p[idx + k] >> 16) & 0xFFFF);
                }
            }
        }

        bool valid = true;
        for (int k = 0; k < nverts; k++) {
            if (v_idx[k] >= tmd->vern) { valid = false; break; }
            if (!is_unlit && (is_gouraud || k == 0)) {
                if (!norms || n_idx[k] >= tmd->norn) { valid = false; break; }
            }
        }
        if (!valid) {
            p = next_p;
            continue;
        }

        long sxy[4], vz[4], vflg[4];
        float vx[4], vy[4];
        if (use_vcache) {
            for (int k = 0; k < nverts; k++) {
                u16 vi = v_idx[k];
                if (sObj4VStamp[vi] != gen) {
                    SVECTOR sv = scale_tmd_vertex(verts[vi], tmd->scale);
                    long t_sxy = 0, t_flg = 0;
                    long t_z = gte_rot_trans_pers_fast(&sv, &t_sxy, NULL, &t_flg);
                    sObj4VStamp[vi] = gen;
                    sObj4VSxy[vi] = t_sxy;
                    sObj4VZ[vi] = t_z;
                    sObj4VFlg[vi] = t_flg;
                    sObj4VX[vi] = (float)(short)(t_sxy & 0xFFFF);
                    sObj4VY[vi] = (float)(short)(t_sxy >> 16);
                }
                sxy[k] = sObj4VSxy[vi];
                vz[k] = sObj4VZ[vi];
                vflg[k] = sObj4VFlg[vi];
                vx[k] = sObj4VX[vi];
                vy[k] = sObj4VY[vi];
            }
        } else {
            for (int k = 0; k < nverts; k++) {
                SVECTOR sv = scale_tmd_vertex(verts[v_idx[k]], tmd->scale);
                sxy[k] = 0;
                vflg[k] = 0;
                vz[k] = gte_rot_trans_pers_fast(&sv, &sxy[k], NULL, &vflg[k]);
                vx[k] = (float)(short)(sxy[k] & 0xFFFF);
                vy[k] = (float)(short)(sxy[k] >> 16);
            }
        }

#ifdef TEST_AUTO_FMV
        gProfGteNclip3Calls++;
#endif
        if ((vflg[0] | vflg[1] | vflg[2]) < 0 || (is_quad && vflg[3] < 0)) {
            p = next_p;
            continue;
        }
        if (!is_dbl) {
            long x0 = (short)(sxy[0] & 0xFFFF), y0 = (short)(sxy[0] >> 16);
            long x1 = (short)(sxy[1] & 0xFFFF), y1 = (short)(sxy[1] >> 16);
            long x2 = (short)(sxy[2] & 0xFFFF), y2 = (short)(sxy[2] >> 16);
            long cross = (x1 - x0) * (y2 - y0) - (y1 - y0) * (x2 - x0);
            if (cross <= 0) {
                p = next_p;
                continue;
            }
        }

        bool off_left = true, off_right = true, off_top = true, off_bot = true;
        for (int k = 0; k < nverts; k++) {
            if (vx[k] >= -64.0f) off_left = false;
            if (vx[k] <= 384.0f) off_right = false;
            if (vy[k] >= -64.0f) off_top = false;
            if (vy[k] <= 304.0f) off_bot = false;
        }
        if (off_left || off_right || off_top || off_bot) {
            p = next_p;
            continue;
        }

        long otz = (long)(((u32)(vz[0] + vz[1] + vz[2]) * 21846U) >> 16);
        if (is_quad) {
            otz = (otz * 3 + vz[3]) >> 2;
        }

        DrawCmd *c = alloc_cmd_q(q);
        if (!c) break;
        c->type = CMD_POLY;
        c->num_verts = (u8)nverts;
        c->is_tex = is_tex ? 1 : 0;
        c->is_gouraud = (is_gouraud && (!is_unlit || is_grad)) ? 1 : 0;
        for (int k = 0; k < nverts; k++) {
            c->x[k] = vx[k];
            c->y[k] = vy[k];
        }

        int rshift = 14 - (int)ot->length + shift;
        long pri = (rshift >= 0) ? (otz >> rshift) : (otz << (-rshift));
        if (pri < 0) pri = 0;
        if (pri > max_pri) pri = max_pri;
        if (pri > 65535L) pri = 65535L;
        c->pri = (u16)pri;

        u8 alpha = 255;
        if (obj_semi && obj_abr == 1) {
            c->blend_mode = 1;
            alpha = 255;
        } else {
            c->blend_mode = 0;
            if (obj_semi || is_prim_semi) alpha = 160;
        }

        long z_eye = otz << 2;
        if (is_unlit) {
            int ncol = c->is_gouraud ? nverts : 1;
            for (int k = 0; k < ncol; k++) {
                c->rgba[k] = pack_rgba(br[k], bg[k], bb[k], alpha);
            }
        } else {
            int ncol = is_gouraud ? nverts : 1;
            for (int k = 0; k < ncol; k++) {
                float lr, lg, lb;
                u16 ni = n_idx[k];
                if (use_ncache) {
                    if (sObj4NStamp[ni] != gen) {
                        compute_normal_light(&norms[ni], &sObj4NLR[ni], &sObj4NLG[ni], &sObj4NLB[ni]);
                        sObj4NStamp[ni] = gen;
                    }
                    lr = sObj4NLR[ni];
                    lg = sObj4NLG[ni];
                    lb = sObj4NLB[ni];
                } else {
                    compute_normal_light(&norms[ni], &lr, &lg, &lb);
                }
                c->rgba[k] = apply_light_and_fog(lr, lg, lb, br[0], bg[0], bb[0], alpha, z_eye);
            }
        }

        if (is_tex) {
            c->tpage = tpage;
            c->clut = clut;
            for (int k = 0; k < nverts; k++) {
                c->u[k] = u[k];
                c->v[k] = v[k];
            }
            const TmdTexBounds *tb = find_tmd_tex_bounds(tex_bounds, num_tex_bounds, tpage, clut);
            if (tb) {
                c->tex_u0 = tb->min_u;
                c->tex_v0 = tb->min_v;
                c->w = (short)(tb->max_u - tb->min_u + 1);
                c->h = (short)(tb->max_v - tb->min_v + 1);
            } else {
                c->tex_u0 = 0;
                c->tex_v0 = 0;
                c->w = 256;
                c->h = 256;
            }
        }

        p = next_p;
    }
}

void GsGetTimInfo(u_long *im, GsIMAGE *tim)
{
    if (!tim || !im) return;
    memset(tim, 0, sizeof(*tim));
    u_long flags = im[0];
    tim->pmode = flags;
    const u_long *p = &im[1];

    if (flags & 0x08) {
        u_long csize = *p++;
        const u_short *h = (const u_short *)p;
        tim->cx = (short)h[0];
        tim->cy = (short)h[1];
        tim->cw = h[2];
        tim->ch = h[3];
        tim->clut = (u_long *)(p + 2);
        p = (const u_long *)((const u_char *)(p - 1) + csize);
    }

    p++; /* psize */
    const u_short *ph = (const u_short *)p;
    tim->px = (short)ph[0];
    tim->py = (short)ph[1];
    tim->pw = ph[2];
    tim->ph = ph[3];
    tim->pixel = (u_long *)(p + 2);
}


