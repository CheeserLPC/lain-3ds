#ifndef PSX_SDK_LIBMCRD_H
#define PSX_SDK_LIBMCRD_H

#include <sys/types.h>

#define McFuncExist    1
#define McFuncAccept   2
#define McFuncReadFile 3
#define McFuncWriteFile 4
#define McFuncReadData 5
#define McFuncWriteData 6

#define McErrNone        0
#define McErrCardNotExist 1
#define McErrCardInvalid 2
#define McErrNewCard     3
#define McErrNotFormat   4
#define McErrFileNotExist 5
#define McErrAlreadyExist 6
#define McErrBlockFull   7

void MemCardInit(long val);
void MemCardStart(void);
void MemCardStop(void);
void MemCardEnd(void);
long MemCardSync(long mode, long *cmds, long *rslt);
long MemCardAccept(long chan);
long MemCardOpen(long chan, char *file, long flag);
void MemCardClose(void);
long MemCardReadData(u_long *adrs, long ofs, long bytes);
long MemCardWriteData(u_long *adrs, long ofs, long bytes);
long MemCardCreateFile(long chan, char *file, long blocks);
long MemCardFormat(long chan);

#endif
