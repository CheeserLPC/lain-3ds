#ifndef PSX_SDK_LIBAPI_H
#define PSX_SDK_LIBAPI_H

#include <sys/types.h>

long SetMem(long size);
int ResetCallback(void);
int StopCallback(void);
int VSync(int mode);
int VSyncCallback(void (*f)(void));

#endif
