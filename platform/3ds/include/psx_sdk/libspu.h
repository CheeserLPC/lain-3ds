#ifndef PSX_SDK_LIBSPU_H
#define PSX_SDK_LIBSPU_H

#include <sys/types.h>

#define SPU_OFF 0
#define SPU_ON  1
#define SPU_WAIT 1
#define SPU_TRANSFER_BY_DMA 0
#define SPU_TRANSFER_BY_IO  1

#define SPU_VOICE_VOLL   (1L << 0)
#define SPU_VOICE_VOLR   (1L << 1)
#define SPU_VOICE_PITCH  (1L << 4)
#define SPU_VOICE_WDSA   (1L << 7)
#define SPU_VOICE_ADSR_AMODE (1L << 8)
#define SPU_VOICE_ADSR_SMODE (1L << 9)
#define SPU_VOICE_ADSR_RMODE (1L << 10)
#define SPU_VOICE_ADSR_AR (1L << 11)
#define SPU_VOICE_ADSR_DR (1L << 12)
#define SPU_VOICE_ADSR_SR (1L << 13)
#define SPU_VOICE_ADSR_RR (1L << 14)
#define SPU_VOICE_ADSR_SL (1L << 15)

#define SPU_VOICE_LINEARIncN 1
#define SPU_VOICE_LINEARDecN 5

#define SPU_COMMON_MVOLL  (1L << 0)
#define SPU_COMMON_MVOLR  (1L << 1)
#define SPU_COMMON_CDVOLL (1L << 10)
#define SPU_COMMON_CDVOLR (1L << 11)
#define SPU_COMMON_CDMIX  (1L << 12)

#define SPU_0CH  (1L << 0)
#define SPU_23CH (1L << 23)
#define SPU_ALLCH 0x00ffffffL

typedef struct {
    short left;
    short right;
} SpuVolume;

typedef struct {
    u_long    voice;
    u_long    mask;
    SpuVolume volume;
    SpuVolume volmode;
    SpuVolume volumex;
    u_short   pitch;
    u_short   note;
    u_short   sample_note;
    short     envx;
    u_long    addr;
    u_long    loop_addr;
    long      a_mode;
    long      s_mode;
    long      r_mode;
    u_short   ar;
    u_short   dr;
    u_short   sr;
    u_short   rr;
    u_short   sl;
    u_short   adsr1;
    u_short   adsr2;
} SpuVoiceAttr;

typedef struct {
    SpuVolume volume;
    long      reverb;
    long      mix;
} SpuExtAttr;

typedef struct {
    u_long     mask;
    SpuVolume  mvol;
    SpuVolume  mvolmode;
    SpuVolume  mvolx;
    SpuExtAttr cd;
    SpuExtAttr ext;
} SpuCommonAttr;

typedef struct {
    u_long    mask;
    long      mode;
    SpuVolume depth;
    long      delay;
    long      feedback;
} SpuReverbAttr;

typedef struct {
    short cd_left[0x200];
    short cd_right[0x200];
    short voice1[0x200];
    short voice3[0x200];
} SpuDecodedData;

void SpuInit(void);
void SpuQuit(void);
long SpuSetTransferMode(long mode);
u_long SpuSetTransferStartAddr(u_long addr);
u_long SpuWrite(u_char *addr, u_long size);
long SpuIsTransferCompleted(long flag);
void SpuSetCommonAttr(SpuCommonAttr *attr);
void SpuSetVoiceAttr(SpuVoiceAttr *arg);
void SpuSetKey(long on_off, u_long voice_bit);
long SpuSetReverb(long on_off);
long SpuSetReverbModeParam(SpuReverbAttr *attr);
long SpuSetReverbDepth(SpuReverbAttr *attr);
long SpuMalloc(long size);
void SpuFree(u_long addr);
long SpuInitMalloc(long num, char *top);
long SpuReadDecodedData(SpuDecodedData *d_data, long flag);

#endif
