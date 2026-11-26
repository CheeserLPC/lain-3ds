#ifndef PSX_SDK_LIBPRESS_H
#define PSX_SDK_LIBPRESS_H

#include <sys/types.h>

#define ENCSPU_ENCODE_ERROR         (-1)
#define ENCSPU_ENCODE_NO_LOOP       0
#define ENCSPU_ENCODE_LOOP          1
#define ENCSPU_ENCODE_ENDIAN_LITTLE 0
#define ENCSPU_ENCODE_ENDIAN_BIG    1
#define ENCSPU_ENCODE_WHOLE         0

typedef struct {
    short *src;
    short *dest;
    short *work;
    long   size;
    long   loop_start;
    char   loop;
    char   byte_swap;
    char   proceed;
    char   pad4;
} ENCSPUENV;

typedef struct {
    u_short *iq_y;
    u_short *iq_c;
    short   *dct;
    u_char  *lut;
} DECDCTENV;

void DecDCTReset(int mode);
void DecDCTvlcSize(int size);
int  DecDCTvlc(u_long *bs, u_long *buf);
int  DecDCTvlc2(u_long *bs, u_long *buf, u_short *table);
void DecDCTin(u_long *buf, int mode);
void DecDCTout(u_long *buf, int size);
int  DecDCTinSync(int mode);
int  DecDCToutSync(int mode);
void DecDCTinCallback(void (*func)(void));
void DecDCToutCallback(void (*func)(void));
long EncSPU(ENCSPUENV *env);

#endif
