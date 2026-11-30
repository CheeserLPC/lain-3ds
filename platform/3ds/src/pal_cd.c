#include <3ds.h>
#include <libcd.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "disc_lba_map.h"

extern int gCurrentDisc;

extern void pal_audio_xa_start(int start_lba);
extern void pal_audio_xa_stop(void);
extern int pal_audio_xa_need_sectors(void);
extern void pal_audio_xa_feed_sector(const u_char *raw2352, int lba);
extern int pal_audio_xa_get_lba(int fallback_lba);
extern void pal_audio_pump(void);

static CdlCB sSyncCb = NULL;
static CdlCB sReadyCb = NULL;
static int sCurLba = 0;
static bool sReading = false;
static u_char sLastCom = 0;

/* CD-XA mode, subheader filter, and streaming state */
static u_char sCdMode = 0;
static u_char sFilterFile = 0;
static u_char sFilterChan = 0;
static bool sXaStreaming = false;
static int sXaReadLba = 0;

/* Current sector buffer for CdGetSector */
static u_char sSectorBuf[12 + 2048];
static int sSectorCursor = 0;

/* Cached open file for main-thread LBA streaming (XA / STR / sync fallback) */
static FILE *sOpenFile = NULL;
static const DiscLbaEntry *sOpenEntry = NULL;
static int sOpenDisc = -1;

/* 128 KiB read-ahead sector cache (64 * 2048 bytes) */
#define CD_CACHE_SECTORS 64
#define CD_BG_STACK_SIZE (16 * 1024)

static u8 sSectorCache[CD_CACHE_SECTORS][2048];
static u8 sRawCacheBuf[CD_CACHE_SECTORS * 2352];
static int sCacheDisc = -1;
static const DiscLbaEntry *sCacheEntry = NULL;
static int sCacheStartLba = 0;
static int sCacheCount = 0;

/* Background async CD prefetch thread state */
static LightLock sCdCacheLock;
static LightEvent sBgJobEvent;
static LightEvent sBgDoneEvent;
static Thread sBgThread = NULL;
static bool sBgInitAttempted = false;
static bool sBgOnCore2 = false;

static bool sBgBusy = false;
static bool sBgError = false;
static int sBgReqLba = 0;
static int sBgReqDisc = -1;
static const DiscLbaEntry *sBgReqEntry = NULL;

/* Background thread private file handle (independent from main thread's sOpenFile) */
static FILE *sBgFile = NULL;
static const DiscLbaEntry *sBgEntry = NULL;
static int sBgDisc = -1;

static void ensure_cd_bg_init(void);

static int bcd_to_int(u_char b) { return ((b >> 4) * 10) + (b & 0x0F); }
static u_char int_to_bcd(int v) { return (u_char)(((v / 10) << 4) | (v % 10)); }

int CdInit(void)
{
    ensure_cd_bg_init();
    return 1;
}

int CdStatus(void)
{
    return CdlStatStandby;
}

int CdLastCom(void)
{
    return (int)sLastCom;
}

CdlLOC *CdIntToPos(int i, CdlLOC *p)
{
    int total_sec = (i + 150) / 75;
    p->minute = int_to_bcd(total_sec / 60);
    p->second = int_to_bcd(total_sec % 60);
    p->sector = int_to_bcd((i + 150) % 75);
    p->track = 0;
    return p;
}

int CdPosToInt(CdlLOC *p)
{
    int m = bcd_to_int(p->minute);
    int s = bcd_to_int(p->second);
    int f = bcd_to_int(p->sector);
    return (m * 60 + s) * 75 + f - 150;
}

CdlCB CdSyncCallback(CdlCB func)
{
    CdlCB prev = sSyncCb;
    sSyncCb = func;
    return prev;
}

CdlCB CdReadyCallback(CdlCB func)
{
    CdlCB prev = sReadyCb;
    sReadyCb = func;
    return prev;
}

static FILE *open_disc_relpath(int disc, const char *rel_path)
{
    static const char *prefixes[2] = {
        "sdmc:/3ds/assets/disc",
        "sdmc:/lain/disc"
    };
    char path[256];
    for (int i = 0; i < 2; i++) {
        snprintf(path, sizeof(path), "%s%d/%s", prefixes[i], disc, rel_path);
        FILE *f = fopen(path, "rb");
        if (f) return f;
    }
    return NULL;
}

static const DiscLbaEntry *find_lba_entry(int disc, int lba)
{
    const DiscLbaEntry *map = (disc == 2) ? kDisc2LbaMap : kDisc1LbaMap;
    size_t count = (disc == 2)
        ? (sizeof(kDisc2LbaMap) / sizeof(kDisc2LbaMap[0]))
        : (sizeof(kDisc1LbaMap) / sizeof(kDisc1LbaMap[0]));

    for (size_t i = 0; i < count; i++) {
        if (lba >= map[i].start_lba && lba < map[i].start_lba + map[i].sector_count) {
            return &map[i];
        }
    }
    return NULL;
}

static const DiscLbaEntry *resolve_lba_entry(int lba, int *out_disc)
{
    int disc = (gCurrentDisc == 1) ? 2 : 1;
    const DiscLbaEntry *e = find_lba_entry(disc, lba);
    if (!e) {
        /* Fallback: try the other disc if LBA is in shared range */
        int alt = (disc == 1) ? 2 : 1;
        e = find_lba_entry(alt, lba);
        if (e) disc = alt;
    }
    if (out_disc) *out_disc = disc;
    return e;
}

static bool ensure_file_for_lba(int lba)
{
    int disc = (gCurrentDisc == 1) ? 2 : 1;
    if (!sOpenFile || sOpenDisc != disc || !sOpenEntry ||
        lba < sOpenEntry->start_lba ||
        lba >= sOpenEntry->start_lba + sOpenEntry->sector_count) {
        if (sOpenFile) {
            fclose(sOpenFile);
            sOpenFile = NULL;
            sOpenEntry = NULL;
            if (!sBgThread) {
                sCacheCount = 0;
                sCacheEntry = NULL;
                sCacheDisc = -1;
            }
        }
        const DiscLbaEntry *e = resolve_lba_entry(lba, &disc);
        if (!e) {
            char msg[128];
            snprintf(msg, sizeof(msg), "[CD] LBA %d not in map (disc %d)\n", lba, disc);
            svcOutputDebugString(msg, (s32)strlen(msg));
            return false;
        }
        sOpenFile = open_disc_relpath(disc, e->rel_path);
        if (!sOpenFile) {
            char msg[128];
            snprintf(msg, sizeof(msg), "[CD] Cannot open disc%d/%s\n", disc, e->rel_path);
            svcOutputDebugString(msg, (s32)strlen(msg));
            return false;
        }
        sOpenEntry = e;
        sOpenDisc = disc;
    }
    return true;
}

static int read_sectors_into_cache(FILE *f, const DiscLbaEntry *entry, int lba)
{
    int avail = (entry->start_lba + entry->sector_count) - lba;
    int count = (avail > CD_CACHE_SECTORS) ? CD_CACHE_SECTORS : avail;
    int got_secs = 0;

    if (count > 0) {
        long sec_off = (long)(lba - entry->start_lba);
        if (entry->is_raw_2352) {
            fseek(f, sec_off * 2352L, SEEK_SET);
            size_t got = fread(sRawCacheBuf, 1, (size_t)count * 2352U, f);
            got_secs = (int)(got / 2352U);
            for (int i = 0; i < got_secs; i++) {
                memcpy(sSectorCache[i], sRawCacheBuf + (size_t)i * 2352U + 24U, 2048);
            }
            if (got_secs == 0 && got > 24U) {
                size_t rem = got - 24U;
                if (rem > 2048U) rem = 2048U;
                memcpy(sSectorCache[0], sRawCacheBuf + 24U, rem);
                memset(sSectorCache[0] + rem, 0, 2048U - rem);
                got_secs = 1;
            }
        } else {
            fseek(f, sec_off * 2048L, SEEK_SET);
            size_t got = fread(sSectorCache[0], 1, (size_t)count * 2048U, f);
            got_secs = (int)(got / 2048U);
            size_t rem = got % 2048U;
            if (rem > 0) {
                memset(sSectorCache[got_secs] + rem, 0, 2048U - rem);
                got_secs++;
            }
        }
    }

    if (got_secs <= 0) {
        memset(sSectorCache[0], 0, 2048);
        got_secs = 1;
    }
    return got_secs;
}

static volatile bool sBgQuit = false;

static void cd_bg_thread(void *arg)
{
    (void)arg;
    for (;;) {
        LightEvent_Wait(&sBgJobEvent);
        if (sBgQuit) {
            break;
        }

        LightLock_Lock(&sCdCacheLock);
        int lba = sBgReqLba;
        int disc = sBgReqDisc;
        const DiscLbaEntry *entry = sBgReqEntry;
        bool busy = sBgBusy;
        LightLock_Unlock(&sCdCacheLock);

        if (!busy || !entry) {
            continue;
        }

        if (!sBgFile || sBgDisc != disc || sBgEntry != entry) {
            if (sBgFile) {
                fclose(sBgFile);
                sBgFile = NULL;
                sBgEntry = NULL;
                sBgDisc = -1;
            }
            sBgFile = open_disc_relpath(disc, entry->rel_path);
            if (!sBgFile) {
                char msg[128];
                snprintf(msg, sizeof(msg), "[CD] Cannot open disc%d/%s\n", disc, entry->rel_path);
                svcOutputDebugString(msg, (s32)strlen(msg));
                LightLock_Lock(&sCdCacheLock);
                sBgBusy = false;
                sBgError = true;
                LightLock_Unlock(&sCdCacheLock);
                LightEvent_Signal(&sBgDoneEvent);
                continue;
            }
            sBgDisc = disc;
            sBgEntry = entry;
        }

        int got_secs = read_sectors_into_cache(sBgFile, entry, lba);

        LightLock_Lock(&sCdCacheLock);
        sCacheDisc = disc;
        sCacheEntry = entry;
        sCacheStartLba = lba;
        sCacheCount = got_secs;
        sBgBusy = false;
        sBgError = false;
        LightLock_Unlock(&sCdCacheLock);
        LightEvent_Signal(&sBgDoneEvent);
    }
}

static void ensure_cd_bg_init(void)
{
    if (sBgInitAttempted) {
        return;
    }
    sBgInitAttempted = true;
    LightLock_Init(&sCdCacheLock);
    LightEvent_Init(&sBgJobEvent, RESET_ONESHOT);
    LightEvent_Init(&sBgDoneEvent, RESET_ONESHOT);

    s32 main_prio = 0x30;
    svcGetThreadPriority(&main_prio, CUR_THREAD_HANDLE);
    int bg_prio = (int)main_prio + 2;
    if (bg_prio < 0x18) bg_prio = 0x18;
    if (bg_prio > 0x3F) bg_prio = 0x3F;

    sBgThread = threadCreate(cd_bg_thread, NULL, CD_BG_STACK_SIZE, bg_prio, 2, false);
    if (sBgThread) {
        sBgOnCore2 = true;
    } else {
        sBgThread = threadCreate(cd_bg_thread, NULL, CD_BG_STACK_SIZE, bg_prio, -2, false);
        sBgOnCore2 = false;
    }
}

void pal_cd_shutdown(void)
{
    if (sBgThread) {
        sBgQuit = true;
        LightEvent_Signal(&sBgJobEvent);
        threadJoin(sBgThread, U64_MAX);
        threadFree(sBgThread);
        sBgThread = NULL;
    }
    if (sBgFile) {
        fclose(sBgFile);
        sBgFile = NULL;
    }
    if (sOpenFile) {
        fclose(sOpenFile);
        sOpenFile = NULL;
    }
}

/* Returns: 1 = sector copied to out_buf, 0 = async prefetch pending (!blocking), -1 = error */
static int try_read_cached_sector(int lba, u8 out_buf[2048], bool blocking)
{
    ensure_cd_bg_init();

    int disc = 1;
    const DiscLbaEntry *entry = resolve_lba_entry(lba, &disc);
    if (!entry) {
        char msg[128];
        snprintf(msg, sizeof(msg), "[CD] LBA %d not in map (disc %d)\n", lba, disc);
        svcOutputDebugString(msg, (s32)strlen(msg));
        return -1;
    }

    if (!sBgThread) {
        /* Synchronous fallback if background thread creation failed */
        if (!ensure_file_for_lba(lba)) {
            return -1;
        }
        if (!(sCacheDisc == sOpenDisc && sCacheEntry == sOpenEntry &&
              lba >= sCacheStartLba && lba < sCacheStartLba + sCacheCount)) {
            sCacheStartLba = lba;
            sCacheDisc = sOpenDisc;
            sCacheEntry = sOpenEntry;
            sCacheCount = read_sectors_into_cache(sOpenFile, sOpenEntry, lba);
        }
        memcpy(out_buf, sSectorCache[lba - sCacheStartLba], 2048);
        return 1;
    }

    for (;;) {
        LightLock_Lock(&sCdCacheLock);
        if (sCacheDisc == disc && sCacheEntry == entry &&
            lba >= sCacheStartLba && lba < sCacheStartLba + sCacheCount) {
            memcpy(out_buf, sSectorCache[lba - sCacheStartLba], 2048);
            LightLock_Unlock(&sCdCacheLock);
            return 1;
        }
        if (!sBgBusy) {
            if (sBgError && sBgReqLba == lba && sBgReqDisc == disc && sBgReqEntry == entry) {
                sBgError = false;
                LightLock_Unlock(&sCdCacheLock);
                return -1;
            }
            sCacheCount = 0;
            sCacheDisc = -1;
            sCacheEntry = NULL;
            sBgReqLba = lba;
            sBgReqDisc = disc;
            sBgReqEntry = entry;
            sBgBusy = true;
            sBgError = false;
            LightEvent_Clear(&sBgDoneEvent);
            LightEvent_Signal(&sBgJobEvent);
        }
        LightLock_Unlock(&sCdCacheLock);

        if (!blocking) {
            return 0;
        }
        LightEvent_Wait(&sBgDoneEvent);
    }
}

/* Returns: 1 = loaded into sSectorBuf, 0 = async prefetch pending (!blocking), -1 = error */
static int load_sector_for_lba_ex(int lba, bool blocking)
{
    int rc = try_read_cached_sector(lba, sSectorBuf + 12, blocking);
    if (rc <= 0) {
        return rc;
    }

    memset(sSectorBuf, 0, 12);
    CdlLOC loc;
    CdIntToPos(lba, &loc);
    sSectorBuf[0] = loc.minute;
    sSectorBuf[1] = loc.second;
    sSectorBuf[2] = loc.sector;
    sSectorBuf[3] = 2; /* Mode 2 */
    sSectorCursor = 0;
    return 1;
}

CdlFILE *CdSearchFile(CdlFILE *fp, char *name)
{
    const char *p = name;
    if (*p == '\\' || *p == '/') p++;
    char clean[192];
    size_t i = 0;
    while (*p && *p != ';' && i + 1 < sizeof(clean)) {
        clean[i++] = (*p == '\\') ? '/' : *p;
        p++;
    }
    clean[i] = '\0';

    int disc = (gCurrentDisc == 1) ? 2 : 1;
    const DiscLbaEntry *map = (disc == 2) ? kDisc2LbaMap : kDisc1LbaMap;
    size_t count = (disc == 2)
        ? (sizeof(kDisc2LbaMap) / sizeof(kDisc2LbaMap[0]))
        : (sizeof(kDisc1LbaMap) / sizeof(kDisc1LbaMap[0]));

    for (size_t k = 0; k < count; k++) {
        if (strcasecmp(map[k].rel_path, clean) == 0) {
            if (fp) {
                memset(fp, 0, sizeof(*fp));
                CdIntToPos(map[k].start_lba, &fp->pos);
                fp->size = (u_long)map[k].sector_count * 2048UL;
                strncpy(fp->name, name, sizeof(fp->name) - 1);
            }
            return fp;
        }
    }
    return NULL;
}

static bool sInPump = false;
static bool sHasPendingCom = false;
static u_char sPendingCom = 0;

#define XA_READ_CHUNK_SECTORS 32
static u_char sXaBuf[XA_READ_CHUNK_SECTORS * 2352];
static int sXaBufStartLba = -1;
static int sXaBufCount = 0;

static const u_char *read_raw_sector_buffered(int lba, bool *out_eof)
{
    if (out_eof) *out_eof = false;
    if (!ensure_file_for_lba(lba) || !sOpenEntry->is_raw_2352) {
        if (out_eof) *out_eof = true;
        return NULL;
    }
    int entry_end = sOpenEntry->start_lba + sOpenEntry->sector_count;
    if (lba >= entry_end) {
        if (out_eof) *out_eof = true;
        return NULL;
    }
    if (lba < sXaBufStartLba || lba >= sXaBufStartLba + sXaBufCount) {
        int rem_in_entry = entry_end - lba;
        int to_read = (rem_in_entry < XA_READ_CHUNK_SECTORS) ? rem_in_entry : XA_READ_CHUNK_SECTORS;
        long sec_off = (long)(lba - sOpenEntry->start_lba);
        if (fseek(sOpenFile, sec_off * 2352L, SEEK_SET) != 0) {
            if (out_eof) *out_eof = true;
            return NULL;
        }
        size_t got = fread(sXaBuf, 2352, (size_t)to_read, sOpenFile);
        if (got == 0) {
            if (out_eof) *out_eof = true;
            return NULL;
        }
        sXaBufStartLba = lba;
        sXaBufCount = (int)got;
    }
    return sXaBuf + (size_t)(lba - sXaBufStartLba) * 2352U;
}

static void pump_xa_sectors(void)
{
    if (!sXaStreaming) return;

    int need = pal_audio_xa_need_sectors();
    if (need <= 0) return;

    int scanned = 0;
    while (need > 0 && sXaStreaming && scanned < 64) {
        bool eof = false;
        const u_char *raw = read_raw_sector_buffered(sXaReadLba, &eof);
        if (!raw) {
            sXaStreaming = false;
            break;
        }
        int lba = sXaReadLba++;
        scanned++;

        /* Mode 2 Form 2 Audio sector: mode==2, submode bits 5 (Form2) & 2 (Audio) */
        if (raw[15] == 2 && (raw[18] & 0x24) == 0x24) {
            if (!(sCdMode & CdlModeSF) ||
                (raw[16] == sFilterFile && raw[17] == sFilterChan)) {
                pal_audio_xa_feed_sector(raw, lba);
                need--;
            }
        }
    }
}

static void pump_cd_all(void)
{
    if (sInPump) return;
    sInPump = true;

    u_char res[8] = { CdlStatStandby };
    int error_retries = 0;
    int sectors_read = 0;
    const int max_sectors_per_pump = 16;

    while (sHasPendingCom || (sReading && sReadyCb)) {
        if (sHasPendingCom) {
            u_char com = sPendingCom;
            sHasPendingCom = false;
            sLastCom = com;

            if (com == CdlPause || com == CdlStop || com == CdlReset) {
                sReading = false;
                if (sXaStreaming) {
                    sXaStreaming = false;
                    pal_audio_xa_stop();
                }
            } else if (com == CdlSetloc || com == CdlSeekL || com == CdlSeekP) {
                if (sXaStreaming) {
                    sXaStreaming = false;
                    pal_audio_xa_stop();
                }
            } else if (com == CdlReadN) {
                if (sXaStreaming) {
                    sXaStreaming = false;
                    pal_audio_xa_stop();
                }
                sReading = true;
            } else if (com == CdlReadS) {
                if (sCdMode & CdlModeRT) {
                    sReading = false;
                    sXaStreaming = true;
                    sXaReadLba = sCurLba;
                    sXaBufStartLba = -1;
                    sXaBufCount = 0;
                    pal_audio_xa_start(sCurLba);
                } else {
                    if (sXaStreaming) {
                        sXaStreaming = false;
                        pal_audio_xa_stop();
                    }
                    sReading = true;
                }
            }

            if (sSyncCb) {
                sSyncCb(CdlComplete, res);
            }
            continue;
        }

        if (sReading && sReadyCb) {
            if (sectors_read >= max_sectors_per_pump) {
                break;
            }
            int rc = load_sector_for_lba_ex(sCurLba, false);
            if (rc == 0) {
                if (!sBgOnCore2) {
                    svcSleepThread(100000LL);
                }
                break;
            }
            if (rc < 0) {
                sReading = false;
                error_retries++;
                if (error_retries > 3) {
                    char msg[128];
                    snprintf(msg, sizeof(msg), "[CD] Aborting read after 3 errors at LBA %d\n", sCurLba);
                    svcOutputDebugString(msg, (s32)strlen(msg));
                    sHasPendingCom = false;
                    break;
                }
                if (sReadyCb) sReadyCb(CdlDiskError, res);
            } else {
                sCurLba++;
                sectors_read++;
                sReadyCb(CdlDataReady, res);
            }
        }
    }

    sInPump = false;
}

#ifdef TEST_AUTO_FMV
u64 gProfCdPumpAllTicks = 0;
u64 gProfCdPumpXaTicks = 0;
u64 gProfCdPumpAudioTicks = 0;
u64 gProfCdPollTicks = 0;
u32 gProfCdPumpCalls = 0;
u32 gProfCdPollCalls = 0;
#endif

void pal_cd_pump(void)
{
#if defined(TEST_AUTO_FMV) || defined(TEST_HW_LOG)
    u64 t0 = svcGetSystemTick();
#endif
    pump_cd_all();
#if defined(TEST_AUTO_FMV) || defined(TEST_HW_LOG)
    u64 t1 = svcGetSystemTick();
#endif
    pump_xa_sectors();
#if defined(TEST_AUTO_FMV) || defined(TEST_HW_LOG)
    u64 t2 = svcGetSystemTick();
#endif
    pal_audio_pump();
#if defined(TEST_AUTO_FMV) || defined(TEST_HW_LOG)
    u64 t3 = svcGetSystemTick();
#endif
#ifdef TEST_AUTO_FMV
    gProfCdPumpAllTicks += (t1 - t0);
    gProfCdPumpXaTicks += (t2 - t1);
    gProfCdPumpAudioTicks += (t3 - t2);
    gProfCdPumpCalls++;
#endif
#ifdef TEST_HW_LOG
    if ((double)(t3 - t0) > 50.0 * CPU_TICKS_PER_MSEC) {
        extern void pal_hw_log(const char *fmt, ...);
        pal_hw_log("[HW] SLOW pal_cd_pump tot=%.1fms cd=%.1fms xa=%.1fms aud=%.1fms\n",
                   (double)(t3 - t0) / CPU_TICKS_PER_MSEC,
                   (double)(t1 - t0) / CPU_TICKS_PER_MSEC,
                   (double)(t2 - t1) / CPU_TICKS_PER_MSEC,
                   (double)(t3 - t2) / CPU_TICKS_PER_MSEC);
    }
#endif
}

extern int __real_PollCdRequest(int handle);

int __wrap_PollCdRequest(int handle)
{
#ifdef TEST_AUTO_FMV
    u64 t0 = svcGetSystemTick();
#endif
    pump_cd_all();
    int r = __real_PollCdRequest(handle);
#ifdef TEST_AUTO_FMV
    gProfCdPollTicks += (svcGetSystemTick() - t0);
    gProfCdPollCalls++;
    {
        static int sLastHandle = -999;
        static int sPollDoneLogged = -999;
        extern void pal_fmv_log(const char *fmt, ...);
        if (handle != sLastHandle) {
            sLastHandle = handle;
            pal_fmv_log("[FMV] PollCdRequest new h=%d r=%d\n", handle, r);
        } else if (r != 0 && sPollDoneLogged != handle) {
            sPollDoneLogged = handle;
            pal_fmv_log("[FMV] PollCdRequest done h=%d r=%d\n", handle, r);
        }
    }
#endif
    return r;
}

int CdControlF(u_char com, u_char *param)
{
#ifdef TEST_AUTO_FMV
    {
        extern int gTrackIndex;
        extern unsigned char gTrackXaFile;
        if ((gTrackIndex != 0 || gTrackXaFile != 0) &&
            (com == CdlSetloc || com == CdlSeekL || com == CdlSeekP || com == CdlReadS || com == CdlReadN || com == CdlPause || com == CdlStop)) {
            extern void pal_fmv_log(const char *fmt, ...);
            static int sCdCmdCount = 0;
            if (sCdCmdCount < 25) {
                sCdCmdCount++;
                pal_fmv_log("[FMV] CdControlF com=0x%02x lba=%d trk=%d xa=%u\n",
                            com, param ? CdPosToInt((CdlLOC *)param) : sCurLba, gTrackIndex, gTrackXaFile);
            }
        }
    }
#endif
    if ((com == CdlSetloc || com == CdlSeekL || com == CdlSeekP) && param) {
        sCurLba = CdPosToInt((CdlLOC *)param);
        if (sXaStreaming) {
            sXaStreaming = false;
            pal_audio_xa_stop();
        }
    } else if (com == CdlSetmode && param) {
        sCdMode = param[0];
    } else if (com == CdlSetfilter && param) {
        sFilterFile = param[0];
        sFilterChan = param[1];
    } else if (com == CdlPause || com == CdlStop || com == CdlReset) {
        if (sXaStreaming) {
            sXaStreaming = false;
            pal_audio_xa_stop();
        }
    }
    sPendingCom = com;
    sHasPendingCom = true;
    return 1;
}

int CdControl(u_char com, u_char *param, u_char *result)
{
    if (result) result[0] = CdlStatStandby;
    return CdControlF(com, param);
}

int CdControlB(u_char com, u_char *param, u_char *result)
{
    return CdControl(com, param, result);
}

int CdSync(int mode, u_char *result)
{
    (void)mode;
    if (result) {
        if (sLastCom == CdlGetlocP) {
            CdlLOC loc;
            int lba = pal_audio_xa_get_lba(sCurLba);
            CdIntToPos(lba, &loc);
            result[0] = 1;
            result[1] = 1;
            result[2] = 0;
            result[3] = 0;
            result[4] = 0;
            result[5] = loc.minute;
            result[6] = loc.second;
            result[7] = loc.sector;
        } else {
            result[0] = CdlStatStandby;
        }
    }
    return CdlComplete;
}

int CdRead(int sectors, u_long *buf, int mode)
{
    (void)mode;
    u_char *dst = (u_char *)buf;
    for (int i = 0; i < sectors; i++) {
        if (load_sector_for_lba_ex(sCurLba++, true) <= 0) break;
        memcpy(dst + i * 2048, sSectorBuf + 12, 2048);
    }
    return 1;
}

static u_long *sRingAddr = NULL;
static u_long sRingSize = 0;
static bool sStreamActive = false;
static bool sStreamXaStarted = false;
static int sStreamReadLba = 0;
static int sStreamStartLba = 0;
static u64 sStreamStartTick = 0;
static StHEADER sStreamHeader;

int CdRead2(long mode)
{
    sCdMode = (u_char)(mode & 0xFF);
    sStreamActive = true;
    sStreamReadLba = sCurLba;
    sStreamStartLba = sCurLba;
    sStreamStartTick = 0;
    sXaBufStartLba = -1;
    sXaBufCount = 0;
    if (sStreamXaStarted) {
        sStreamXaStarted = false;
        pal_audio_xa_stop();
    }
#ifdef TEST_AUTO_FMV
    {
        extern void pal_fmv_log(const char *fmt, ...);
        pal_fmv_log("[FMV] CdRead2 mode=0x%lx lba=%d ring=%p size=%lu\n",
                    mode, sStreamReadLba, (void *)sRingAddr, sRingSize);
    }
#endif
    return 1;
}
int CdReadSync(int mode, u_char *result) { (void)mode; if (result) result[0] = CdlStatStandby; return 0; }

int CdGetSector(void *madr, int size)
{
    int bytes = size * 4;
    if (sSectorCursor + bytes > (int)sizeof(sSectorBuf)) {
        bytes = (int)sizeof(sSectorBuf) - sSectorCursor;
    }
    if (madr && bytes > 0) {
        memcpy(madr, sSectorBuf + sSectorCursor, (size_t)bytes);
    }
    sSectorCursor += bytes;
    return 1;
}

int StGetNext(u_long **addr, u_long **header)
{
    if (!sStreamActive || !sRingAddr || sRingSize == 0 || !addr || !header) {
        return 1;
    }

    u_char *dst = (u_char *)sRingAddr;
    u32 max_bytes = sRingSize * 2048U;
    u16 expected_sec = 0;
    u16 total_secs = 0;
    u32 cur_frame = 0;
    bool assembling = false;

    /* Scan sectors until a complete video frame is assembled or EOF is reached */
    for (int guard = 0; guard < 256; guard++) {
        const u_char *raw = read_raw_sector_buffered(sStreamReadLba, NULL);
        if (!raw) {
            sStreamActive = false;
            return 1;
        }
        int lba = sStreamReadLba++;
        sCurLba = sStreamReadLba;

        u_char submode = raw[18];
        if ((submode & 0x44) == 0x44) {
            /* Interleaved CD-XA audio sector inside .STR stream */
            if (sCdMode & CdlModeRT) {
                if (!sStreamXaStarted) {
                    pal_audio_xa_start(lba);
                    sStreamXaStarted = true;
                }
                pal_audio_xa_feed_sector(raw, lba);
            }
            continue;
        }

        const u_char *user = raw + 24;
        StHEADER hdr;
        memcpy(&hdr, user, sizeof(StHEADER));
        if (hdr.id != 0x0160U || hdr.nSectors == 0 || hdr.secCount >= hdr.nSectors) {
            continue;
        }

        if (!assembling) {
            if (hdr.secCount != 0) {
                continue;
            }
            assembling = true;
            expected_sec = 0;
            total_secs = hdr.nSectors;
            cur_frame = hdr.frameCount;
            sStreamHeader = hdr;
        } else if (hdr.frameCount != cur_frame || hdr.secCount != expected_sec) {
            /* Resync if a sector was skipped */
            if (hdr.secCount == 0) {
                expected_sec = 0;
                total_secs = hdr.nSectors;
                cur_frame = hdr.frameCount;
                sStreamHeader = hdr;
            } else {
                assembling = false;
                continue;
            }
        }

        u32 off = (u32)expected_sec * 2016U;
        if (off + 2016U <= max_bytes) {
            memcpy(dst + off, user + 32, 2016U);
        }
        expected_sec++;
        if (expected_sec >= total_secs) {
            /* Pace .STR playback to 2x CD speed (150 sectors/sec) so video and XA audio stay in sync */
            if (sStreamStartTick == 0) {
                sStreamStartTick = svcGetSystemTick();
                sStreamStartLba = sStreamReadLba;
            } else {
                u64 target_sec = (u64)(sStreamReadLba - sStreamStartLba);
                u64 rate = (sCdMode & CdlModeSpeed) ? 150ULL : 75ULL;
                for (;;) {
                    u64 now = svcGetSystemTick();
                    u64 elapsed_sec = ((now - sStreamStartTick) * rate) / (u64)SYSCLOCK_ARM11;
                    if (elapsed_sec >= target_sec) break;
                    if (!aptMainLoop()) exit(0);
                    pal_audio_pump();
                    svcSleepThread(2000000LL);
                }
            }
            *addr = sRingAddr;
            *header = (u_long *)&sStreamHeader;
#ifdef TEST_AUTO_FMV
            {
                static int sGetNextLog = 0;
                if (sGetNextLog < 10) {
                    extern void pal_fmv_log(const char *fmt, ...);
                    pal_fmv_log("[FMV] StGetNext #%d frame=%lu secs=%u size=%lu %ux%u\n",
                                sGetNextLog++, sStreamHeader.frameCount, sStreamHeader.nSectors,
                                sStreamHeader.frameSize, sStreamHeader.width, sStreamHeader.height);
                }
            }
#endif
            return 0;
        }
    }
    return 1;
}

u_long StCdIntrFlag = 0;
void StSetRing(u_long *ring_addr, u_long ring_size)
{
    sRingAddr = ring_addr;
    sRingSize = ring_size;
}
void StUnSetRing(void)
{
    sStreamActive = false;
    if (sStreamXaStarted) {
        sStreamXaStarted = false;
        pal_audio_xa_stop();
    }
    sRingAddr = NULL;
    sRingSize = 0;
}
void StFreeRing(u_long *ring_addr) { (void)ring_addr; }
void StSetStream(u_long mode, u_long start_frame, u_long end_frame, void (*func1)(), void (*func2)())
{
    (void)mode; (void)start_frame; (void)end_frame; (void)func1; (void)func2;
}
void StCdInterrupt(void) {}
