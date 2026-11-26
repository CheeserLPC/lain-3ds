#ifndef PSX_SDK_LIBSN_H
#define PSX_SDK_LIBSN_H

int PCinit(void);
int PCopen(const char *name, int flags, int perms);
int PCcreat(const char *name, int perms);
int PClseek(int fd, int offset, int mode);
int PCread(int fd, char *buf, int len);
int PCwrite(int fd, char *buf, int len);
int PCclose(int fd);

#endif
