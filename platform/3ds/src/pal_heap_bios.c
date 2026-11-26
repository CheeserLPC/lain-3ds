#include <3ds.h>
#include <libapi.h>
#include <libetc.h>
#include <libsn.h>
#include <stdio.h>
#include <stdlib.h>

static void (*sVSyncCb)(void) = NULL;
static long sVideoMode = MODE_NTSC;
static u32 sVSyncCounter = 0;
static bool sInVSyncCb = false;

extern int __real_rand(void);

int __wrap_rand(void)
{
    /* PS1 PsyQ rand() returns 0..0x7FFF (15-bit RAND_MAX). */
    return (__real_rand() >> 16) & 0x7FFF;
}

long SetMem(long size)
{
    (void)size;
    return 2;
}

int ResetCallback(void)
{
    return 0;
}

int StopCallback(void)
{
    return 0;
}

int RestartCallback(void)
{
    return 0;
}

int VSyncCallback(void (*f)(void))
{
    sVSyncCb = f;
    return 0;
}

extern void pal_cd_pump(void);
extern void pal_fps_update(void);

#ifdef TEST_AUTO_FMV
u64 gProfVsyncTicks = 0;
u64 gProfVsyncPumpTicks = 0;
u64 gProfVsyncVblTicks = 0;
u64 gProfVsyncCbTicks = 0;
u32 gProfVsyncCalls = 0;
#endif

static bool sSuppressFpsUpdate = false;

int VSync(int mode)
{
    static u32 sLastWaitCounter = 0;
    static u64 sPrevVSyncTick = 0;

    if (mode < 0) {
        return (int)sVSyncCounter;
    }
    if (mode == 1) {
        return (int)(sVSyncCounter - sLastWaitCounter);
    }

    int max_waits = (mode == 0) ? 1 : mode;
    u32 target = (mode == 0) ? (sVSyncCounter + 1U) : (sLastWaitCounter + (u32)mode);
    if ((s32)(target - sVSyncCounter) < 1) {
        target = sVSyncCounter + 1U;
    }

    for (int w = 0; w < max_waits; w++) {
        if (!aptMainLoop()) {
            exit(0);
        }
#if defined(TEST_AUTO_FMV) || defined(TEST_HW_LOG)
        u64 t0 = svcGetSystemTick();
#endif
#ifdef TEST_HW_LOG
        static int sVs5Trace = 0;
        bool trace_vs = (mode >= 2 && sVs5Trace < 15);
        if (trace_vs && w == 0) {
            extern void pal_hw_log(const char *fmt, ...);
            extern short gXaReading;
            pal_hw_log("[HW] VS enter m=%d xa=%d cnt=%lu\n", mode, (int)gXaReading, (unsigned long)sVSyncCounter);
        }
        if (trace_vs) {
            extern void pal_hw_log(const char *fmt, ...);
            pal_hw_log("[HW]  w=%d -> pump\n", w);
        }
#endif
        pal_cd_pump();
#if defined(TEST_AUTO_FMV) || defined(TEST_HW_LOG)
        u64 t1 = svcGetSystemTick();
#endif
#ifdef TEST_HW_LOG
        if (trace_vs) {
            extern void pal_hw_log(const char *fmt, ...);
            pal_hw_log("[HW]  w=%d -> vbl\n", w);
        }
#endif
        gspWaitForVBlank();
        {
            const u64 min_frame_ticks = (u64)SYSCLOCK_ARM11 / 64ULL;
            const u64 target_frame_ticks = (u64)SYSCLOCK_ARM11 / 60ULL;
            u64 now_tick = svcGetSystemTick();
            if (sPrevVSyncTick != 0) {
                u64 dt_tick = now_tick - sPrevVSyncTick;
                if (dt_tick < min_frame_ticks) {
                    u64 rem = target_frame_ticks - dt_tick;
                    s64 ns = (s64)(rem * 1000000000ULL / (u64)SYSCLOCK_ARM11);
                    if (ns > 0) {
                        svcSleepThread(ns);
                    }
                    now_tick = svcGetSystemTick();
                }
            }
            sPrevVSyncTick = now_tick;
        }
#if defined(TEST_AUTO_FMV) || defined(TEST_HW_LOG)
        u64 t2 = svcGetSystemTick();
#endif
        sVSyncCounter++;
#ifdef TEST_HW_LOG
        if (trace_vs) {
            extern void pal_hw_log(const char *fmt, ...);
            pal_hw_log("[HW]  w=%d -> cb\n", w);
        }
#endif
        if (sVSyncCb && !sInVSyncCb) {
            sInVSyncCb = true;
            sVSyncCb();
            sInVSyncCb = false;
        }
#ifdef TEST_HW_LOG
        if (trace_vs && w == max_waits - 1) {
            sVs5Trace++;
        }
#endif
#if defined(TEST_AUTO_FMV) || defined(TEST_HW_LOG)
        u64 t3 = svcGetSystemTick();
#endif
#ifdef TEST_AUTO_FMV
        gProfVsyncTicks += (t3 - t0);
        gProfVsyncPumpTicks += (t1 - t0);
        gProfVsyncVblTicks += (t2 - t1);
        gProfVsyncCbTicks += (t3 - t2);
        gProfVsyncCalls++;
        if ((double)(t3 - t0) > 100.0 * CPU_TICKS_PER_MSEC) {
            extern void pal_fmv_log(const char *fmt, ...);
            pal_fmv_log("[FMV] SLOW VSync total=%.1fms pump=%.1fms vbl=%.1fms cb=%.1fms\n",
                        (double)(t3 - t0) / CPU_TICKS_PER_MSEC,
                        (double)(t1 - t0) / CPU_TICKS_PER_MSEC,
                        (double)(t2 - t1) / CPU_TICKS_PER_MSEC,
                        (double)(t3 - t2) / CPU_TICKS_PER_MSEC);
        }
#endif
#ifdef TEST_HW_LOG
        if ((double)(t3 - t0) > 50.0 * CPU_TICKS_PER_MSEC) {
            extern void pal_hw_log(const char *fmt, ...);
            pal_hw_log("[HW] SLOW VSync(m=%d) tot=%.1fms pump=%.1fms vbl=%.1fms cb=%.1fms\n",
                       mode,
                       (double)(t3 - t0) / CPU_TICKS_PER_MSEC,
                       (double)(t1 - t0) / CPU_TICKS_PER_MSEC,
                       (double)(t2 - t1) / CPU_TICKS_PER_MSEC,
                       (double)(t3 - t2) / CPU_TICKS_PER_MSEC);
        }
#endif
        if ((s32)(sVSyncCounter - target) >= 0) {
            break;
        }
    }
    sLastWaitCounter = sVSyncCounter;
    if (!sSuppressFpsUpdate) {
        pal_fps_update();
    }
    return (int)sVSyncCounter;
}

extern void __real_EndFrame(void);

void __wrap_EndFrame(void)
{
    extern short gGridMenuState;
    __real_EndFrame();
    sSuppressFpsUpdate = true;
    /* System menu (Load/About/Change/Save/Exit, state 4) runs at 30 FPS (1 + 1 VBlank = VSync(0));
       the 3D Grid runs at 12 FPS (1 + 4 VBlanks = VSync(4)). */
    VSync((gGridMenuState == 4) ? 0 : 4);
    sSuppressFpsUpdate = false;
}

long GetVideoMode(void)
{
    return sVideoMode;
}

long SetVideoMode(long mode)
{
    long prev = sVideoMode;
    sVideoMode = mode;
    return prev;
}

int PCinit(void) { return 0; }
int PCopen(const char *name, int flags, int perms) { (void)name; (void)flags; (void)perms; return -1; }
int PCcreat(const char *name, int perms) { (void)name; (void)perms; return -1; }
int PClseek(int fd, int offset, int mode) { (void)fd; (void)offset; (void)mode; return -1; }
int PCread(int fd, char *buf, int len) { (void)fd; (void)buf; (void)len; return -1; }
int PCwrite(int fd, char *buf, int len) { (void)fd; (void)buf; (void)len; return -1; }
int PCclose(int fd) { (void)fd; return 0; }

void EnterCriticalSection(void) {}
void ExitCriticalSection(void) {}

/* src/system_menu.c:1589 calls free() on a block allocated by AllocHeapBlock().
 * Route any non-newlib-heap pointer to FreeHeapBlock() instead of corrupting newlib's heap. */
extern void __real_free(void *ptr);
extern int FreeHeapBlock(void *address);
extern void *__real_AllocHeapBlock(int size);
extern int __real_InitHeapArea(void *base, int size);
extern int GetLeftMemory(void);

static unsigned char s3dsHeap[4 * 1024 * 1024] __attribute__((aligned(8)));

int __wrap_InitHeapArea(void *base, int size)
{
    (void)base;
    (void)size;
    return __real_InitHeapArea(s3dsHeap, (int)sizeof(s3dsHeap));
}

void *__wrap_AllocHeapBlock(int size)
{
    void *p = __real_AllocHeapBlock(size);
    if (!p && size != 0) {
        char msg[128];
        snprintf(msg, sizeof(msg), "[HEAP] AllocHeapBlock(%d) returned NULL! left=%d\n", size, GetLeftMemory());
        svcOutputDebugString(msg, (s32)__builtin_strlen(msg));
    }
    return p;
}

void __wrap_free(void *ptr)
{
    if (!ptr) return;
    if ((uintptr_t)ptr < 0x08000000U) {
        FreeHeapBlock(ptr);
        return;
    }
    __real_free(ptr);
}
