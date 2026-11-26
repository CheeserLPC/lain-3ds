#include <3ds.h>
#include <libpad.h>
#include <libetc.h>
#include <stdio.h>
#include <string.h>

static u_char *sPadBuf1 = NULL;
static u_char *sPadBuf2 = NULL;
#ifdef TEST_AUTO_FMV
int gTestAfter265 = 0;
u64 gProfPadTicks = 0;
#endif

static u_short sample_3ds_pad_mask(void)
{
    hidScanInput();
    u32 held = hidKeysHeld();

    /* PS1 pad buttons are active-low (0 = pressed, 1 = released) */
    u_short mask = 0xFFFF;

    if (held & KEY_DUP)     mask &= ~PADLup;
    if (held & KEY_DDOWN)   mask &= ~PADLdown;
    if (held & KEY_DLEFT)   mask &= ~PADLleft;
    if (held & KEY_DRIGHT)  mask &= ~PADLright;

    if (held & KEY_A)       mask &= ~PADRright; /* Circle (confirm in NTSC-J Lain) */
    if (held & KEY_B)       mask &= ~PADRdown;  /* Cross */
    if (held & KEY_X)       mask &= ~PADRup;    /* Triangle */
    if (held & KEY_Y)       mask &= ~PADRleft;  /* Square */

    if (held & KEY_L)       mask &= ~PADL1;
    if (held & KEY_R)       mask &= ~PADR1;
    if (held & KEY_ZL)      mask &= ~PADL2;
    if (held & KEY_ZR)      mask &= ~PADR2;

    if (held & KEY_START)   mask &= ~PADstart;
    if (held & KEY_SELECT)  mask &= ~PADselect;

    {
        static bool sPrevLR = false;
        bool cur_lr = ((held & (KEY_L | KEY_R)) == (KEY_L | KEY_R));
        if (cur_lr && !sPrevLR) {
            extern void pal_fps_toggle(void);
            pal_fps_toggle();
        }
        sPrevLR = cur_lr;
    }

#ifdef TEST_AUTO_FMV
    {
        extern void pal_fmv_log(const char *fmt, ...);
        extern short gCursorLevel;
        extern short gCursorCell;
        extern int gTrackIndex;
        extern unsigned char gTrackXaFile;
        static u32 sAutoPoll = 0;
        static int sAfter265 = 0;
        extern int gTestAfter265;
        sAutoPoll++;
        if (sAutoPoll >= 265 && !sAfter265) {
            sAfter265 = 1;
            gTestAfter265 = 1;
        }
        if (((sAutoPoll % 25) == 0 && sAutoPoll >= 240) || (sAutoPoll >= 310 && sAutoPoll <= 320)) {
            pal_fmv_log("[FMV] auto_pad poll=%lu t=%llu lvl=%d cell=%d trk=%d xa=%u\n",
                        (unsigned long)sAutoPoll, (unsigned long long)osGetTime(),
                        gCursorLevel, gCursorCell, gTrackIndex, gTrackXaFile);
        }
        if (sAutoPoll >= 340 && sAutoPoll <= 345) mask &= ~PADRright;
        else if (sAutoPoll >= 440 && sAutoPoll <= 445) mask &= ~PADRright;
        else if (sAutoPoll >= 480 && sAutoPoll <= 485) mask &= ~PADstart;
        else if (sAutoPoll >= 540 && sAutoPoll <= 545) mask &= ~PADstart;
    }
#endif

    /* Circle Pad -> D-Pad fallback */
    circlePosition cpad;
    hidCircleRead(&cpad);
    if (cpad.dy > 40)  mask &= ~PADLup;
    if (cpad.dy < -40) mask &= ~PADLdown;
    if (cpad.dx < -40) mask &= ~PADLleft;
    if (cpad.dx > 40)  mask &= ~PADLright;

    if (sPadBuf1) {
        sPadBuf1[0] = 0x00; /* Success */
        sPadBuf1[1] = 0x41; /* Standard digital pad */
        sPadBuf1[2] = (u_char)((mask >> 8) & 0xFF); /* High byte: D-Pad / Start / Select */
        sPadBuf1[3] = (u_char)(mask & 0xFF);        /* Low byte: Face & Shoulder buttons */
    }
    if (sPadBuf2) {
        sPadBuf2[0] = 0xFF; /* Disconnected */
    }
    return mask;
}

void PadInitDirect(u_char *pad1, u_char *pad2)
{
    sPadBuf1 = pad1;
    sPadBuf2 = pad2;
}

void PadStartCom(void) {}
void PadStopCom(void) {}

int PadGetState(int port)
{
    if (port == 0) {
#ifdef TEST_AUTO_FMV
        u64 t0 = svcGetSystemTick();
#endif
        sample_3ds_pad_mask();
#ifdef TEST_AUTO_FMV
        gProfPadTicks += (svcGetSystemTick() - t0);
#endif
        return PadStateStable;
    }
    return PadStateDiscon;
}

int PadInfoMode(int port, int term, int offs) { (void)port; (void)term; (void)offs; return 0; }
int PadSetMainMode(int socket, int offs, int lock) { (void)socket; (void)offs; (void)lock; return 1; }
int PadInfoAct(int port, int actno, int term) { (void)port; (void)actno; (void)term; return 0; }
void PadSetAct(int port, u_char *data, int len) { (void)port; (void)data; (void)len; }
int PadSetActAlign(int port, u_char *data) { (void)port; (void)data; return 1; }

void PadInit(int mode) { (void)mode; }
u_long PadRead(int id)
{
    (void)id;
    return (u_long)(~sample_3ds_pad_mask() & 0xFFFF);
}
void PadStop(void) {}
