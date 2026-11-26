#ifndef PSX_SDK_LIBGPU_H
#define PSX_SDK_LIBGPU_H

#include <sys/types.h>

typedef struct {
    short x, y;
    short w, h;
} RECT;

typedef struct {
    u_long  mode;
    u_long *caddr;
    RECT   *crect;
    u_long *paddr;
    RECT   *prect;
} TIM_IMAGE;

typedef struct {
    u_long tag;
    u_long code[15];
} P_TAG;

typedef struct {
    u_long  tag;
    u_char  r0, g0, b0, code;
    short   x0, y0;
    short   w, h;
} TILE;

typedef struct {
    u_long  tag;
    u_char  r0, g0, b0, code;
    short   x0, y0;
    short   x1, y1;
} LINE_F2;

typedef struct {
    u_long  tag;
    u_char  r0, g0, b0, code;
    short   x0, y0;
    u_char  u0, v0; u_short clut;
    short   w, h;
} SPRT;

typedef struct {
    u_long  tag;
    u_char  r0, g0, b0, code;
    short   x0, y0;
    short   x1, y1;
    short   x2, y2;
    short   x3, y3;
} POLY_F4;

typedef struct {
    u_long  tag;
    u_char  r0, g0, b0, code;
    short   x0, y0;
    u_char  u0, v0; u_short clut;
    short   x1, y1;
    u_char  u1, v1; u_short tpage;
    short   x2, y2;
    u_char  u2, v2; u_short pad1;
    short   x3, y3;
    u_char  u3, v3; u_short pad2;
} POLY_FT4;

typedef struct {
    u_long  tag;
    u_char  r0, g0, b0, code;
    short   x0, y0;
    u_char  r1, g1, b1, pad1;
    short   x1, y1;
    u_char  r2, g2, b2, pad2;
    short   x2, y2;
    u_char  r3, g3, b3, pad3;
    short   x3, y3;
} POLY_G4;

typedef struct {
    u_long  tag;
    u_long  code[2];
} DR_MODE;

typedef struct {
    u_long  tag;
    u_long  code[1];
} DR_TPAGE;

typedef struct {
    RECT    clip;
    short   ofs[2];
    RECT    tw;
    u_short tpage;
    u_char  dtd;
    u_char  dfe;
    u_char  isbg;
    u_char  r0, g0, b0;
    DR_MODE dr_env;
} DRAWENV;

typedef struct {
    RECT    disp;
    RECT    screen;
    u_char  isinter;
    u_char  isrgb24;
    u_char  pad0, pad1;
} DISPENV;

#define getTPage(tp, abr, x, y) ((((tp) & 0x3) << 7) | (((abr) & 0x3) << 5) | (((y) & 0x100) >> 4) | (((x) & 0x3ff) >> 6) | (((y) & 0x200) << 2))
#define getClut(x, y)           (((y) << 6) | (((x) >> 4) & 0x3f))
#define setlen(p, _len)         (((P_TAG *)(p))->tag = (((P_TAG *)(p))->tag & 0x00ffffff) | ((u_long)(_len) << 24))
#define setaddr(p, _addr)       (((P_TAG *)(p))->tag = (((P_TAG *)(p))->tag & 0xff000000) | ((u_long)(_addr) & 0x00ffffff))
#define setRGB0(p, _r0, _g0, _b0) ((p)->r0 = (_r0), (p)->g0 = (_g0), (p)->b0 = (_b0))
#define setXY0(p, _x0, _y0)     ((p)->x0 = (_x0), (p)->y0 = (_y0))
#define setXY2(p, _x0, _y0, _x1, _y1) ((p)->x0 = (_x0), (p)->y0 = (_y0), (p)->x1 = (_x1), (p)->y1 = (_y1))
#define setXY4(p, _x0, _y0, _x1, _y1, _x2, _y2, _x3, _y3) ((p)->x0 = (_x0), (p)->y0 = (_y0), (p)->x1 = (_x1), (p)->y1 = (_y1), (p)->x2 = (_x2), (p)->y2 = (_y2), (p)->x3 = (_x3), (p)->y3 = (_y3))
#define setWH(p, _w, _h)        ((p)->w = (_w), (p)->h = (_h))
#define setUV0(p, _u0, _v0)     ((p)->u0 = (_u0), (p)->v0 = (_v0))
#define setUV4(p, _u0, _v0, _u1, _v1, _u2, _v2, _u3, _v3) ((p)->u0 = (_u0), (p)->v0 = (_v0), (p)->u1 = (_u1), (p)->v1 = (_v1), (p)->u2 = (_u2), (p)->v2 = (_v2), (p)->u3 = (_u3), (p)->v3 = (_v3))
#define setSemiTrans(p, abe)    ((abe) ? (((P_TAG *)(p))->code[0] |= 0x02000000) : (((P_TAG *)(p))->code[0] &= ~0x02000000))
#define setShadeTex(p, tge)     ((tge) ? (((P_TAG *)(p))->code[0] |= 0x01000000) : (((P_TAG *)(p))->code[0] &= ~0x01000000))
#define setTile(p)              (setlen(p, 3), ((TILE *)(p))->code = 0x60)
#define setLineF2(p)            (setlen(p, 3), ((LINE_F2 *)(p))->code = 0x40)
#define setSprt(p)              (setlen(p, 4), ((SPRT *)(p))->code = 0x64)
#define setPolyF4(p)            (setlen(p, 5), ((POLY_F4 *)(p))->code = 0x28)
#define setPolyFT4(p)           (setlen(p, 9), ((POLY_FT4 *)(p))->code = 0x2c)
#define setPolyG4(p)            (setlen(p, 8), ((POLY_G4 *)(p))->code = 0x38)
#define setDrawMode(p, dfe, dtd, tpage, tw) ((void)(p))
#define setDrawTPage(p, dfe, dtd, tpage)    ((void)(p))
#define addPrim(ot, p)          do { (void)(ot); (void)(p); } while (0)

int ResetGraph(int mode);
void SetDispMask(int mask);
int DrawSync(int mode);
int LoadImage(RECT *rect, u_long *p);
u_short LoadClut(u_long *clut, int x, int y);
int StoreImage(RECT *rect, u_long *p);
int MoveImage(RECT *rect, int x, int y);
int ClearImage(RECT *rect, u_char r, u_char g, u_char b);
int ClearImage2(RECT *rect, u_char r, u_char g, u_char b);
int OpenTIM(u_long *addr);
TIM_IMAGE *ReadTIM(TIM_IMAGE *timimg);
void FntLoad(int tx, int ty);
int FntOpen(int x, int y, int w, int h, int isbg, int n);
int FntPrint(const char *fmt, ...);
u_long *FntFlush(int id);
void SetDumpFnt(int id);
DRAWENV *SetDefDrawEnv(DRAWENV *env, int x, int y, int w, int h);
DISPENV *SetDefDispEnv(DISPENV *env, int x, int y, int w, int h);
DRAWENV *PutDrawEnv(DRAWENV *env);
DISPENV *PutDispEnv(DISPENV *env);
void DrawOTag(u_long *p);

#endif
