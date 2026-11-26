#ifndef PAL_GTE_FAST_H
#define PAL_GTE_FAST_H

#include <3ds.h>
#include <stdbool.h>
#include <libgte.h>

typedef struct {
    MATRIX rot_mtx;
    long   geom_ofx;
    long   geom_ofy;
    long   geom_screen;
} GteFastState;

extern GteFastState gGteState;
extern s16 gGteSinLut[4096];
extern bool gGteSinLutInit;
void gte_ensure_sin_lut(void);

#ifdef TEST_AUTO_FMV
extern unsigned long gProfGteRtpCalls;
extern unsigned long gProfGteNclip3Calls;
extern unsigned long gProfGteApplyMtxCalls;
#endif

static inline int gte_rsin_fast(int a)
{
    if (!gGteSinLutInit) gte_ensure_sin_lut();
    return (int)gGteSinLut[a & 4095];
}

static inline int gte_rcos_fast(int a)
{
    if (!gGteSinLutInit) gte_ensure_sin_lut();
    return (int)gGteSinLut[(a + 1024) & 4095];
}

static inline void gte_apply_mtx_fast(const MATRIX *m, const SVECTOR *v0, VECTOR *v1)
{
#ifdef TEST_AUTO_FMV
    gProfGteApplyMtxCalls++;
#endif
    long vx = v0->vx, vy = v0->vy, vz = v0->vz;
    v1->vx = ((long)m->m[0][0] * vx + (long)m->m[0][1] * vy + (long)m->m[0][2] * vz) >> 12;
    v1->vy = ((long)m->m[1][0] * vx + (long)m->m[1][1] * vy + (long)m->m[1][2] * vz) >> 12;
    v1->vz = ((long)m->m[2][0] * vx + (long)m->m[2][1] * vy + (long)m->m[2][2] * vz) >> 12;
}

static inline long gte_rot_trans_pers_fast(const SVECTOR *v0, long *sxy, long *p, long *flag)
{
#ifdef TEST_AUTO_FMV
    gProfGteRtpCalls++;
#endif
    const MATRIX *m = &gGteState.rot_mtx;
    long vx = v0->vx, vy = v0->vy, vz = v0->vz;
    long x = (((long)m->m[0][0] * vx + (long)m->m[0][1] * vy + (long)m->m[0][2] * vz) >> 12) + m->t[0];
    long y = (((long)m->m[1][0] * vx + (long)m->m[1][1] * vy + (long)m->m[1][2] * vz) >> 12) + m->t[1];
    long z = (((long)m->m[2][0] * vx + (long)m->m[2][1] * vy + (long)m->m[2][2] * vz) >> 12) + m->t[2];

    long flg = 0;
    if (z <= 8) flg |= (1L << 31);
    long z_safe = (z <= 0) ? 1 : z;
    float inv_z = (float)gGteState.geom_screen / (float)z_safe;
    long sx = gGteState.geom_ofx + (long)((float)x * inv_z);
    long sy = gGteState.geom_ofy + (long)((float)y * inv_z);
    if (sx < -8192) sx = -8192; else if (sx > 8191) sx = 8191;
    if (sy < -8192) sy = -8192; else if (sy > 8191) sy = 8191;
    if (sxy) *sxy = ((sy & 0xFFFF) << 16) | (sx & 0xFFFF);
    if (p) *p = (long)(inv_z * 4096.0f);
    if (flag) *flag = flg;
    return (z <= 0) ? 0 : (z >> 2);
}

#endif
