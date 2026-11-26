#ifndef PSX_SDK_LIBSND_H
#define PSX_SDK_LIBSND_H

#include <sys/types.h>

#define SS_PLAY  1
#define SSPLAY_PLAY 1
#define SSPLAY_INFINITY 0
#define SS_PAUSE 2
#define SS_STOP  0
#define SS_MUTE  1
#define SS_MONO  0
#define SS_STEREO 1
#define SS_IMMEDIATE 0
#define SS_IMEDIATE  0
#define SS_WAIT_VBLANK 1
#define SS_SEQ_TABSIZ 176
#define SS_TICK240 2
#define SS_REV_TYPE_ROOM 2

typedef struct {
    short left;
    short right;
} SndVolume;

void SsInit(void);
void SsInitHot(void);
void SsStart(void);
void SsStart2(void);
void SsEnd(void);
void SsQuit(void);
void SsSetTableSize(char *table, short s_max, short t_max);
void SsSetTickMode(long tick_mode);
void SsSetMVol(short voll, short volr);
void SsSetSerialAttr(char s_num, char attr, char mode);
void SsSetSerialVol(char s_num, short voll, short volr);
void SsSetMono(void);
void SsSetStereo(void);
void SsSeqCalledTbyT(void);
short SsVabOpenHead(u_char *addr, short vabid);
short SsVabTransBody(u_char *addr, short vabid);
short SsVabTransCompleted(short flag);
void SsVabClose(short vabid);
short SsSeqOpen(u_long *addr, short vab_id);
void SsSeqClose(short seq_access_num);
void SsSeqPlay(short seq_access_num, char play_mode, short l_count);
void SsSeqStop(short seq_access_num);
void SsSeqPause(short seq_access_num);
void SsSeqReplay(short seq_access_num);
void SsSeqSetVol(short seq_access_num, short voll, short volr);
long SsUtKeyOn(short vab_id, short prog, short tone, short note, short fine, short voll, short volr);
short SsUtKeyOff(short voice, short vab_id, short prog, short tone, short note);
short SsUtAllKeyOff(short mode);

#endif
