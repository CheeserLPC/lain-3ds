#include <libgte.h>
#include <libgs.h>
#include <math.h>
#include <string.h>
#include "pal_gte_fast.h"

#ifdef TEST_AUTO_FMV
unsigned long gProfGteRtpCalls = 0;
unsigned long gProfGteNclip3Calls = 0;
unsigned long gProfGteRotMtxCalls = 0;
unsigned long gProfGteCompMtxCalls = 0;
unsigned long gProfGteMulMtxCalls = 0;
unsigned long gProfGteApplyMtxCalls = 0;
unsigned long gProfGteApplyRotLVCalls = 0;
unsigned long gProfGteTrigCalls = 0;
unsigned long gProfGteSqrtCalls = 0;
u64 gProfGteRotMtxTicks = 0;
u64 gProfGteCompMtxTicks = 0;
#endif

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

GteFastState gGteState = {
    { { { ONE, 0, 0 }, { 0, ONE, 0 }, { 0, 0, ONE } }, { 0, 0, 0 } },
    160,
    120,
    512
};

s16 gGteSinLut[4096];
bool gGteSinLutInit = false;

static MATRIX sLightMtx = { { { ONE, 0, 0 }, { 0, ONE, 0 }, { 0, 0, ONE } }, { 0, 0, 0 } };
static MATRIX sColorMtx = { { { ONE, 0, 0 }, { 0, ONE, 0 }, { 0, 0, ONE } }, { 0, 0, 0 } };
static MATRIX sMtxStack[20];
static int sMtxSp = 0;

void gte_ensure_sin_lut(void)
{
    if (gGteSinLutInit) return;
    gGteSinLutInit = true;
    for (int i = 0; i < 4096; i++) {
        double rad = ((double)i / 4096.0) * (2.0 * M_PI);
        gGteSinLut[i] = (s16)llround(sin(rad) * 4096.0);
    }
}

int rsin(int a)
{
#ifdef TEST_AUTO_FMV
    gProfGteTrigCalls++;
#endif
    return gte_rsin_fast(a);
}

int rcos(int a)
{
#ifdef TEST_AUTO_FMV
    gProfGteTrigCalls++;
#endif
    return gte_rcos_fast(a);
}

long SquareRoot0(long a)
{
#ifdef TEST_AUTO_FMV
    gProfGteSqrtCalls++;
#endif
    return (a > 0) ? (long)sqrt((double)a) : 0;
}

long SquareRoot12(long a)
{
#ifdef TEST_AUTO_FMV
    gProfGteSqrtCalls++;
#endif
    return (a > 0) ? (long)(sqrt((double)a) * 64.0) : 0;
}

void InitGeom(void)
{
    gte_ensure_sin_lut();
    gGteState.geom_ofx = 160;
    gGteState.geom_ofy = 120;
    gGteState.geom_screen = 512;
}

void SetGeomOffset(long ofx, long ofy)
{
    gGteState.geom_ofx = ofx;
    gGteState.geom_ofy = ofy;
}

void SetGeomScreen(long h)
{
    gGteState.geom_screen = h;
}

long ReadGeomScreen(void)
{
    return gGteState.geom_screen;
}

void SetRotMatrix(MATRIX *m)   { if (m) gGteState.rot_mtx = *m; }
void SetTransMatrix(MATRIX *m) { if (m) { gGteState.rot_mtx.t[0] = m->t[0]; gGteState.rot_mtx.t[1] = m->t[1]; gGteState.rot_mtx.t[2] = m->t[2]; } }
void SetLightMatrix(MATRIX *m) { if (m) sLightMtx = *m; }
void SetColorMatrix(MATRIX *m) { if (m) sColorMtx = *m; }
void SetBackColor(long rbk, long gbk, long bbk) { (void)rbk; (void)gbk; (void)bbk; }
void SetFarColor(long rfc, long gfc, long bfc) { (void)rfc; (void)gfc; (void)bfc; }
void SetFogNearFar(long a, long b, long h) { (void)a; (void)b; (void)h; }

void PushMatrix(void)
{
    if (sMtxSp < 20) sMtxStack[sMtxSp++] = gGteState.rot_mtx;
}

void PopMatrix(void)
{
    if (sMtxSp > 0) gGteState.rot_mtx = sMtxStack[--sMtxSp];
}

static void mul_mat3x3(const MATRIX *a, const MATRIX *b, MATRIX *out)
{
    MATRIX tmp;
    for (int i = 0; i < 3; i++) {
        for (int j = 0; j < 3; j++) {
            long sum = (long)a->m[i][0] * b->m[0][j] +
                       (long)a->m[i][1] * b->m[1][j] +
                       (long)a->m[i][2] * b->m[2][j];
            tmp.m[i][j] = (short)(sum >> 12);
        }
    }
    tmp.t[0] = out->t[0];
    tmp.t[1] = out->t[1];
    tmp.t[2] = out->t[2];
    *out = tmp;
}

MATRIX *RotMatrix(SVECTOR *r, MATRIX *m)
{
#ifdef TEST_AUTO_FMV
    u64 t0 = svcGetSystemTick();
    gProfGteRotMtxCalls++;
    gProfGteTrigCalls += 6;
#endif
    if (!r || !m) return m;
    if (!gGteSinLutInit) gte_ensure_sin_lut();
    s32 sx = gGteSinLut[r->vx & 4095];
    s32 cx = gGteSinLut[(r->vx + 1024) & 4095];
    s32 sy = gGteSinLut[r->vy & 4095];
    s32 cy = gGteSinLut[(r->vy + 1024) & 4095];
    s32 sz = gGteSinLut[r->vz & 4095];
    s32 cz = gGteSinLut[(r->vz + 1024) & 4095];

    s64 sx_sy = (s64)sx * sy;
    s64 cx_sy = (s64)cx * sy;

    m->m[0][0] = (short)((cy * cz) >> 12);
    m->m[0][1] = (short)(((sx_sy * cz) >> 24) - ((cx * sz) >> 12));
    m->m[0][2] = (short)(((cx_sy * cz) >> 24) + ((sx * sz) >> 12));
    m->m[1][0] = (short)((cy * sz) >> 12);
    m->m[1][1] = (short)(((sx_sy * sz) >> 24) + ((cx * cz) >> 12));
    m->m[1][2] = (short)(((cx_sy * sz) >> 24) - ((sx * cz) >> 12));
    m->m[2][0] = (short)(-sy);
    m->m[2][1] = (short)((sx * cy) >> 12);
    m->m[2][2] = (short)((cx * cy) >> 12);
#ifdef TEST_AUTO_FMV
    gProfGteRotMtxTicks += (svcGetSystemTick() - t0);
#endif
    return m;
}

MATRIX *RotMatrixYXZ(SVECTOR *r, MATRIX *m)
{
    return RotMatrix(r, m);
}

MATRIX *RotMatrix_gte(SVECTOR *r, MATRIX *m)
{
    return RotMatrix(r, m);
}

MATRIX *TransMatrix(MATRIX *m, VECTOR *v)
{
    if (m && v) {
        m->t[0] = v->vx;
        m->t[1] = v->vy;
        m->t[2] = v->vz;
    }
    return m;
}

MATRIX *ScaleMatrix(MATRIX *m, VECTOR *v)
{
    if (m && v) {
        for (int i = 0; i < 3; i++) {
            m->m[i][0] = (short)(((long)m->m[i][0] * v->vx) >> 12);
            m->m[i][1] = (short)(((long)m->m[i][1] * v->vy) >> 12);
            m->m[i][2] = (short)(((long)m->m[i][2] * v->vz) >> 12);
        }
    }
    return m;
}

MATRIX *MulMatrix0(MATRIX *m0, MATRIX *m1, MATRIX *m2)
{
#ifdef TEST_AUTO_FMV
    gProfGteMulMtxCalls++;
#endif
    if (m0 && m1 && m2) mul_mat3x3(m0, m1, m2);
    return m2;
}

MATRIX *CompMatrix(MATRIX *m0, MATRIX *m1, MATRIX *m2)
{
#ifdef TEST_AUTO_FMV
    u64 t0 = svcGetSystemTick();
    gProfGteCompMtxCalls++;
#endif
    if (!m0 || !m1 || !m2) return m2;
    MATRIX tmp;
    for (int i = 0; i < 3; i++) {
        for (int j = 0; j < 3; j++) {
            long sum = (long)m0->m[i][0] * m1->m[0][j] +
                       (long)m0->m[i][1] * m1->m[1][j] +
                       (long)m0->m[i][2] * m1->m[2][j];
            tmp.m[i][j] = (short)(sum >> 12);
        }
        tmp.t[i] = m0->t[i] + ((
            (long)m0->m[i][0] * m1->t[0] +
            (long)m0->m[i][1] * m1->t[1] +
            (long)m0->m[i][2] * m1->t[2]) >> 12);
    }
    *m2 = tmp;
#ifdef TEST_AUTO_FMV
    gProfGteCompMtxTicks += (svcGetSystemTick() - t0);
#endif
    return m2;
}

VECTOR *ApplyMatrix(MATRIX *m, SVECTOR *v0, VECTOR *v1)
{
    if (!m || !v0 || !v1) return v1;
    gte_apply_mtx_fast(m, v0, v1);
    return v1;
}

SVECTOR *ApplyMatrixSV(MATRIX *m, SVECTOR *v0, SVECTOR *v1)
{
    if (!m || !v0 || !v1) return v1;
    VECTOR tmp;
    gte_apply_mtx_fast(m, v0, &tmp);
    v1->vx = (short)tmp.vx;
    v1->vy = (short)tmp.vy;
    v1->vz = (short)tmp.vz;
    return v1;
}

VECTOR *ApplyRotMatrix(SVECTOR *v0, VECTOR *v1)
{
    return ApplyMatrix(&gGteState.rot_mtx, v0, v1);
}

VECTOR *ApplyRotMatrixLV(VECTOR *v0, VECTOR *v1)
{
#ifdef TEST_AUTO_FMV
    gProfGteApplyRotLVCalls++;
#endif
    if (!v0 || !v1) return v1;
    long x = v0->vx, y = v0->vy, z = v0->vz;
    const MATRIX *m = &gGteState.rot_mtx;
    v1->vx = ((long)m->m[0][0] * x + (long)m->m[0][1] * y + (long)m->m[0][2] * z) >> 12;
    v1->vy = ((long)m->m[1][0] * x + (long)m->m[1][1] * y + (long)m->m[1][2] * z) >> 12;
    v1->vz = ((long)m->m[2][0] * x + (long)m->m[2][1] * y + (long)m->m[2][2] * z) >> 12;
    return v1;
}

long RotTransPers(SVECTOR *v0, long *sxy, long *p, long *flag)
{
    if (!v0) {
#ifdef TEST_AUTO_FMV
        gProfGteRtpCalls++;
#endif
        return 0;
    }
    return gte_rot_trans_pers_fast(v0, sxy, p, flag);
}

long RotAverageNclip3(SVECTOR *v0, SVECTOR *v1, SVECTOR *v2,
                      long *sxy0, long *sxy1, long *sxy2,
                      long *p, long *otz, long *flag)
{
#ifdef TEST_AUTO_FMV
    gProfGteNclip3Calls++;
#endif
    long f0 = 0, f1 = 0, f2 = 0;
    long z0 = RotTransPers(v0, sxy0, p, &f0);
    long z1 = RotTransPers(v1, sxy1, p, &f1);
    long z2 = RotTransPers(v2, sxy2, p, &f2);
    long avg = (long)(((u32)(z0 + z1 + z2) * 21846U) >> 16);
    if (otz) *otz = avg;
    if (flag) *flag = f0 | f1 | f2;
    if (!sxy0 || !sxy1 || !sxy2) return 1;
    short x0 = (short)(*sxy0 & 0xFFFF), y0 = (short)(*sxy0 >> 16);
    short x1 = (short)(*sxy1 & 0xFFFF), y1 = (short)(*sxy1 >> 16);
    short x2 = (short)(*sxy2 & 0xFFFF), y2 = (short)(*sxy2 >> 16);
    long long cross = (long long)(x1 - x0) * (y2 - y0) - (long long)(y1 - y0) * (x2 - x0);
    if (cross > 0x7FFFFFFFL) return 0x7FFFFFFFL;
    if (cross < -0x7FFFFFFFL) return -0x7FFFFFFFL;
    return (long)cross;
}
