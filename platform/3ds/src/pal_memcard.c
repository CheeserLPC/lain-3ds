#include <libmcrd.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>

static FILE *sMcFile = NULL;
static long sLastCmd = 0;
static long sLastResult = McErrNone;

static void ensure_save_dir(void)
{
    mkdir("sdmc:/lain", 0777);
}

static void make_save_path(char *out, size_t out_sz, const char *file)
{
    ensure_save_dir();
    snprintf(out, out_sz, "sdmc:/lain/%s.sav", file ? file : "LAIN");
}

void MemCardInit(long val) { (void)val; ensure_save_dir(); }
void MemCardStart(void) {}
void MemCardStop(void) {}
void MemCardEnd(void) {}

long MemCardSync(long mode, long *cmds, long *rslt)
{
    (void)mode;
    if (cmds) *cmds = sLastCmd;
    if (rslt) *rslt = sLastResult;
    return 1; /* Completed */
}

long MemCardAccept(long chan)
{
    (void)chan;
    sLastCmd = McFuncAccept;
    sLastResult = McErrNone;
    return 1;
}

long MemCardOpen(long chan, char *file, long flag)
{
    (void)chan;
    char path[256];
    make_save_path(path, sizeof(path), file);
    if (sMcFile) {
        fclose(sMcFile);
        sMcFile = NULL;
    }
    const char *mode = (flag & 2) ? "r+b" : "rb";
    sMcFile = fopen(path, mode);
    if (!sMcFile) {
        sLastResult = McErrFileNotExist;
        return McErrFileNotExist;
    }
    sLastResult = McErrNone;
    return McErrNone;
}

void MemCardClose(void)
{
    if (sMcFile) {
        fclose(sMcFile);
        sMcFile = NULL;
    }
}

long MemCardReadData(u_long *adrs, long ofs, long bytes)
{
    sLastCmd = McFuncReadData;
    if (!sMcFile) {
        sLastResult = McErrFileNotExist;
        return 0;
    }
    fseek(sMcFile, ofs, SEEK_SET);
    fread(adrs, 1, (size_t)bytes, sMcFile);
    sLastResult = McErrNone;
    return 1;
}

long MemCardWriteData(u_long *adrs, long ofs, long bytes)
{
    sLastCmd = McFuncWriteData;
    if (!sMcFile) {
        sLastResult = McErrFileNotExist;
        return 0;
    }
    fseek(sMcFile, ofs, SEEK_SET);
    fwrite(adrs, 1, (size_t)bytes, sMcFile);
    fflush(sMcFile);
    sLastResult = McErrNone;
    return 1;
}

long MemCardCreateFile(long chan, char *file, long blocks)
{
    (void)chan;
    char path[256];
    make_save_path(path, sizeof(path), file);
    FILE *f = fopen(path, "wb");
    if (!f) {
        sLastResult = McErrBlockFull;
        return McErrBlockFull;
    }
    char zero[8192];
    memset(zero, 0, sizeof(zero));
    for (long i = 0; i < blocks; i++) {
        fwrite(zero, 1, sizeof(zero), f);
    }
    fclose(f);
    sLastResult = McErrNone;
    return McErrNone;
}

long MemCardFormat(long chan)
{
    (void)chan;
    sLastResult = McErrNone;
    return McErrNone;
}
