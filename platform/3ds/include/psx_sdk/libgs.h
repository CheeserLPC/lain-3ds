#ifndef PSX_SDK_LIBGS_H
#define PSX_SDK_LIBGS_H

#include <sys/types.h>
#include <libgte.h>
#include <libgpu.h>

typedef u_char PACKET;

typedef struct {
    u_long  p;
    u_long  num;
} GsOT_TAG;

typedef struct {
    u_long   length;
    GsOT_TAG *org;
    u_long   offset;
    u_long   point;
    GsOT_TAG *tag;
} GsOT;

typedef struct _GsCOORDINATE2 {
    u_long               flg;
    MATRIX               coord;
    MATRIX               workm;
    SVECTOR              *param;
    struct _GsCOORDINATE2 *super;
    struct _GsCOORDINATE2 *sub;
} GsCOORDINATE2;

typedef struct {
    VECTOR        scale;
    SVECTOR       rotate;
    VECTOR        trans;
} GsCOORD2PARAM;

typedef struct {
    u_long        attribute;
    GsCOORDINATE2 *coord2;
    u_long        *tmd;
    u_long        id;
} GsDOBJ2;

typedef struct {
    long          vpx, vpy, vpz;
    long          vrx, vry, vrz;
    long          rz;
    GsCOORDINATE2 *super;
} GsRVIEW2;

typedef struct {
    int   vx, vy, vz;
    u_char r, g, b;
} GsF_LIGHT;

typedef struct {
    u_long pmode;
    short  px, py;
    u_short pw, ph;
    u_long *pixel;
    short  cx, cy;
    u_short cw, ch;
    u_long *clut;
} GsIMAGE;

typedef struct {
    u_long  attribute;
    short   x, y;
    u_short w, h;
    u_short tpage;
    u_char  u, v;
    short   cx, cy;
    u_char  r, g, b;
    short   mx, my;
    short   scalex, scaley;
    long    rotate;
} GsSPRITE;

typedef struct {
    u_long attribute;
    short  x, y;
    u_short w, h;
    u_char r, g, b;
} GsBOXF;

typedef struct {
    u_long attribute;
    short  x0, y0;
    short  x1, y1;
    u_char r, g, b;
} GsLINE;

typedef struct {
    u_long attribute;
    short  x0, y0;
    short  x1, y1;
    u_char r0, g0, b0;
    u_char r1, g1, b1;
} GsGLINE;

typedef struct {
    long   dqa;
    long   dqb;
    u_char rfc, gfc, bfc;
} GsFOGPARAM;

struct TMD_STRUCT {
    u_long *vertop;
    u_long  vern;
    u_long *nortop;
    u_long  norn;
    u_long *primtop;
    u_long  primn;
    long    scale;
};

#define WORLD       ((GsCOORDINATE2 *)0)
#define GsUNIT_DIV1 0
#define GsDOFF      (1L << 31)
#define GsALON      (1L << 30)
#define GsAONE      (0L << 28)

extern MATRIX GsIDMATRIX;
extern PACKET *GsOUT_PACKET_P;

u_long *getScratchAddr(u_long offset);

void GsInitGraph(u_short x, u_short y, u_short intmode, u_short dither, u_short vrammode);
void GsDefDispBuff(u_short x0, u_short y0, u_short x1, u_short y1);
void GsInit3D(void);
void GsSetProjection(long h);
void GsSetRefView2(GsRVIEW2 *pv);
void GsSetFlatLight(int id, GsF_LIGHT *lt);
void GsSetAmbient(long r, long g, long b);
void GsSetLightMode(int mode);
void GsSetFogParam(void *fogparm);
void GsInitCoordinate2(GsCOORDINATE2 *super, GsCOORDINATE2 *coord);
void GsGetLw(GsCOORDINATE2 *m, MATRIX *out);
void GsGetLs(GsCOORDINATE2 *m, MATRIX *out);
void GsGetLws(GsCOORDINATE2 *m, MATRIX *outw, MATRIX *outs);
void GsSetLwMatrix(MATRIX *mp);
void GsSetLsMatrix(MATRIX *mp);
void GsSetLightMatrix(MATRIX *mp);
void GsClearOt(u_short offset, u_short point, GsOT *otp);
GsOT *GsSortOt(GsOT *ot_src, GsOT *ot_dest);
void GsDrawOt(GsOT *otp);
void GsSwapDispBuff(void);
int GsGetActiveBuff(void);
void GsSetWorkBase(PACKET *base_addr);
PACKET *GsGetWorkBase(void);
void GsMapModelingData(u_long *p);
void GsLinkObject4(u_long tmd_base, GsDOBJ2 *objp, int n);
void GsSortObject4(GsDOBJ2 *objp, GsOT *ot, int shift, u_long *scratch);
void GsSortFastSprite(GsSPRITE *sp, GsOT *ot, u_short pri);
void GsSortSprite(GsSPRITE *sp, GsOT *ot, u_short pri);
void GsSortBoxFill(GsBOXF *bp, GsOT *ot, u_short pri);
void GsSortLine(GsLINE *lp, GsOT *ot, u_short pri);
void GsGetTimInfo(u_long *im, GsIMAGE *tim);
void GsSetOrign(short x, short y);

#endif
