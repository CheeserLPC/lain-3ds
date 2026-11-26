#ifndef PSX_SDK_LIBGTE_H
#define PSX_SDK_LIBGTE_H

#include <sys/types.h>

#define ONE 4096

typedef struct {
    short m[3][3];
    long  t[3];
} MATRIX;

typedef struct {
    long vx, vy, vz;
    long pad;
} VECTOR;

typedef struct {
    short vx, vy, vz;
    short pad;
} SVECTOR;

typedef struct {
    u_char r, g, b, cd;
} CVECTOR;

typedef struct {
    short vx, vy;
} DVECTOR;

void InitGeom(void);
void SetGeomOffset(long ofx, long ofy);
void SetGeomScreen(long h);
void SetRotMatrix(MATRIX *m);
void SetTransMatrix(MATRIX *m);
void SetLightMatrix(MATRIX *m);
void SetColorMatrix(MATRIX *m);
void SetBackColor(long rbk, long gbk, long bbk);
void SetFarColor(long rfc, long gfc, long bfc);
void SetFogNearFar(long a, long b, long h);
MATRIX *RotMatrix(SVECTOR *r, MATRIX *m);
MATRIX *RotMatrixYXZ(SVECTOR *r, MATRIX *m);
MATRIX *TransMatrix(MATRIX *m, VECTOR *v);
MATRIX *ScaleMatrix(MATRIX *m, VECTOR *v);
MATRIX *MulMatrix0(MATRIX *m0, MATRIX *m1, MATRIX *m2);
MATRIX *CompMatrix(MATRIX *m0, MATRIX *m1, MATRIX *m2);
VECTOR *ApplyMatrix(MATRIX *m, SVECTOR *v0, VECTOR *v1);
SVECTOR *ApplyMatrixSV(MATRIX *m, SVECTOR *v0, SVECTOR *v1);
long RotTransPers(SVECTOR *v0, long *sxy, long *p, long *flag);
long RotAverageNclip3(SVECTOR *v0, SVECTOR *v1, SVECTOR *v2, long *sxy0, long *sxy1, long *sxy2, long *p, long *otz, long *flag);
int rsin(int a);
int rcos(int a);
long SquareRoot0(long a);
long SquareRoot12(long a);
void PushMatrix(void);
void PopMatrix(void);

#endif
