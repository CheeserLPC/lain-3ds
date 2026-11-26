#ifndef PSX_SDK_LIBCD_H
#define PSX_SDK_LIBCD_H

#include <sys/types.h>

#define CdlModeStream  0x0100
#define CdlModeStream2 0x0100
#define CdlModeSpeed  0x80
#define CdlModeRT     0x40
#define CdlModeSize1  0x20
#define CdlModeSize0  0x10
#define CdlModeSF     0x08
#define CdlModeRept   0x04
#define CdlModeAP     0x02
#define CdlModeDA     0x01

#define CdlNop        0x01
#define CdlSetloc     0x02
#define CdlPlay       0x03
#define CdlForward    0x04
#define CdlBackward   0x05
#define CdlReadN      0x06
#define CdlStandby    0x07
#define CdlStop       0x08
#define CdlPause      0x09
#define CdlReset      0x0a
#define CdlMute       0x0b
#define CdlDemute     0x0c
#define CdlSetfilter  0x0d
#define CdlSetmode    0x0e
#define CdlGetparam   0x0f
#define CdlGetlocL    0x10
#define CdlGetlocP    0x11
#define CdlReadT      0x12
#define CdlGetTN      0x13
#define CdlGetTD      0x14
#define CdlSeekL      0x15
#define CdlSeekP      0x16
#define CdlReadS      0x1b

#define CdlComplete   2
#define CdlDataReady  1
#define CdlNoIntr     0
#define CdlDiskError  5

#define CdlStatError     0x01
#define CdlStatStandby   0x02
#define CdlStatShellOpen 0x10

typedef struct {
    u_short id;
    u_short type;
    u_short secCount;
    u_short nSectors;
    u_long  frameCount;
    u_long  frameSize;
    u_short width;
    u_short height;
    u_long  dummy1;
    u_long  dummy2;
} StHEADER;

typedef struct {
    u_char minute;
    u_char second;
    u_char sector;
    u_char track;
} CdlLOC;

typedef struct {
    CdlLOC pos;
    u_long size;
    char   name[16];
} CdlFILE;

typedef struct {
    u_char file;
    u_char chan;
    u_short pad;
} CdlFILTER;

typedef void (*CdlCB)(u_char, u_char *);

int CdInit(void);
int CdStatus(void);
int CdControl(u_char com, u_char *param, u_char *result);
int CdControlB(u_char com, u_char *param, u_char *result);
int CdControlF(u_char com, u_char *param);
int CdSync(int mode, u_char *result);
CdlCB CdSyncCallback(CdlCB func);
CdlCB CdReadyCallback(CdlCB func);
CdlFILE *CdSearchFile(CdlFILE *fp, char *name);
int CdRead(int sectors, u_long *buf, int mode);
int CdReadSync(int mode, u_char *result);
CdlLOC *CdIntToPos(int i, CdlLOC *p);
int CdPosToInt(CdlLOC *p);
int CdGetSector(void *madr, int size);
int StGetNext(u_long **addr, u_long **header);

#endif
