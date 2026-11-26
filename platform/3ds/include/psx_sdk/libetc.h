#ifndef PSX_SDK_LIBETC_H
#define PSX_SDK_LIBETC_H

#include <sys/types.h>

#define MODE_NTSC 0
#define MODE_PAL  1

#define PADL2     (1 << 0)
#define PADR2     (1 << 1)
#define PADL1     (1 << 2)
#define PADR1     (1 << 3)
#define PADRup    (1 << 4)
#define PADRright (1 << 5)
#define PADRdown  (1 << 6)
#define PADRleft  (1 << 7)
#define PADselect (1 << 8)
#define PADstart  (1 << 11)
#define PADLup    (1 << 12)
#define PADLright (1 << 13)
#define PADLdown  (1 << 14)
#define PADLleft  (1 << 15)

int ResetCallback(void);
int VSync(int mode);
int VSyncCallback(void (*f)(void));
long GetVideoMode(void);
long SetVideoMode(long mode);
void PadInit(int mode);
u_long PadRead(int id);
void PadStop(void);
int StopCallback(void);
int RestartCallback(void);

#endif
