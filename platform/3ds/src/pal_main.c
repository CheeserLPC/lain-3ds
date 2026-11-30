#include <3ds.h>
#include <citro3d.h>
#include <malloc.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>

extern int __real_main(void);
extern void pal_mdec_shutdown(void);
extern void pal_cd_shutdown(void);
extern void pal_audio_shutdown(void);
extern void pal_en_subs_shutdown(void);

static bool sPalShutDown = false;

static void pal_shutdown(void)
{
    if (sPalShutDown) return;
    sPalShutDown = true;

    pal_mdec_shutdown();
    pal_cd_shutdown();
    pal_audio_shutdown();
    pal_en_subs_shutdown();

    romfsExit();
    ndspExit();
    C3D_Fini();
    gfxExit();
}

static PrintConsole sBottomConsole;
#if defined(TEST_AUTO_FMV) || defined(TEST_HW_LOG)
static bool sShowFps = true;
#else
static bool sShowFps = false;
#endif

#ifdef TEST_AUTO_FMV
void pal_fmv_log(const char *fmt, ...)
{
    FILE *f = fopen("sdmc:/3ds/fmv_log.txt", "a");
    if (!f) return;
    va_list ap;
    va_start(ap, fmt);
    vfprintf(f, fmt, ap);
    va_end(ap);
    fclose(f);
}
#endif

#ifdef TEST_HW_LOG
#include <arpa/inet.h>
#include <netinet/in.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

static int sHwLogSock = -1;

void pal_hw_log(const char *fmt, ...)
{
    char buf[512];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    if (n <= 0) return;
    if (n >= (int)sizeof(buf)) n = (int)sizeof(buf) - 1;
    if (sHwLogSock >= 0) {
        send(sHwLogSock, buf, (size_t)n, 0);
    } else {
        fwrite(buf, 1, (size_t)n, stderr);
        fflush(stderr);
    }
}
#endif

void pal_3ds_log(const char *msg)
{
    if (msg) {
#if defined(TEST_AUTO_FMV) || defined(TEST_HW_LOG)
        fputs(msg, stdout);
#endif
        svcOutputDebugString(msg, (s32)__builtin_strlen(msg));
    }
}

void pal_fps_toggle(void)
{
    sShowFps = !sShowFps;
    if (sShowFps) {
        if (!sBottomConsole.consoleInitialised) {
            consoleInit(GFX_BOTTOM, &sBottomConsole);
        }
    } else if (sBottomConsole.consoleInitialised) {
        consoleClear();
    }
}

void pal_fps_update(void)
{
    static u64 sLastTick = 0;
    static u32 sFrames = 0;
    if (!sShowFps || !sBottomConsole.consoleInitialised) {
        sLastTick = 0;
        sFrames = 0;
        return;
    }
    u64 now = svcGetSystemTick();
    if (sLastTick == 0) {
        sLastTick = now;
        return;
    }
    sFrames++;
    u64 dt = now - sLastTick;
    if (dt < ((u64)SYSCLOCK_ARM11 / 4ULL)) {
        return;
    }
    double fps = (double)sFrames * (double)SYSCLOCK_ARM11 / (double)dt;
    const char *color = (fps >= 50.0) ? CONSOLE_GREEN
                      : ((fps >= 30.0) ? CONSOLE_YELLOW : CONSOLE_RED);
    int saved_x = sBottomConsole.cursorX;
    int saved_y = sBottomConsole.cursorY;
    printf("\x1b[1;31H%s%5.1f FPS" CONSOLE_RESET, color, fps);
    fflush(stdout);
    sBottomConsole.cursorX = saved_x;
    sBottomConsole.cursorY = saved_y;
    sFrames = 0;
    sLastTick = now;
}

int __wrap_main(int argc, char **argv)
{
    (void)argc;
    (void)argv;

    gfxInitDefault();
    osSetSpeedupEnable(true);
#if defined(TEST_AUTO_FMV) || defined(TEST_HW_LOG)
    consoleInit(GFX_BOTTOM, &sBottomConsole);
#endif
    C3D_Init(C3D_DEFAULT_CMDBUF_SIZE * 4);
    ndspInit();
    romfsInit();
    atexit(pal_shutdown);

#ifdef TEST_HW_LOG
    u32 *soc_buf = (u32 *)aligned_alloc(0x1000, 0x100000);
    if (soc_buf && R_SUCCEEDED(socInit(soc_buf, 0x100000))) {
        if (__3dslink_host.s_addr != 0) {
            sHwLogSock = socket(AF_INET, SOCK_STREAM, 0);
            if (sHwLogSock >= 0) {
                struct sockaddr_in sa;
                memset(&sa, 0, sizeof(sa));
                sa.sin_family = AF_INET;
                sa.sin_port = htons(17492);
                sa.sin_addr = __3dslink_host;
                if (connect(sHwLogSock, (struct sockaddr *)&sa, sizeof(sa)) != 0) {
                    close(sHwLogSock);
                    sHwLogSock = -1;
                }
            }
        }
        pal_hw_log("[HW] connected (host=0x%08lx)\n", (unsigned long)__3dslink_host.s_addr);
    }
#endif

#ifdef TEST_AUTO_FMV
    {
        FILE *f = fopen("sdmc:/3ds/fmv_log.txt", "w");
        if (f) {
            fputs("[FMV] boot\n", f);
            fclose(f);
        }
    }
#endif

#if defined(TEST_AUTO_FMV) || defined(TEST_HW_LOG)
    printf("Serial Experiments Lain - New 3DS Port\n");
    printf("CPU speedup enabled (804 MHz)\n");
    printf("Entering PS1 main()...\n");
#endif
    gfxFlushBuffers();
    gfxSwapBuffers();
    gspWaitForVBlank();

    __real_main();

#ifdef TEST_HW_LOG
    if (sHwLogSock >= 0) {
        close(sHwLogSock);
        sHwLogSock = -1;
    }
    socExit();
    free(soc_buf);
#endif
    pal_shutdown();
    return 0;
}
