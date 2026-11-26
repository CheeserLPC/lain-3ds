#ifndef PSX_SDK_LIBPAD_H
#define PSX_SDK_LIBPAD_H

#include <sys/types.h>

#define PadStateDiscon  0
#define PadStateFindPad 1
#define PadStateFindCTP1 2
#define PadStateFindCTP2 3
#define PadStateReqInfo 4
#define PadStateExecCmd 5
#define PadStateStable  6

void PadInitDirect(u_char *pad1, u_char *pad2);
void PadStartCom(void);
void PadStopCom(void);
int  PadGetState(int port);
int  PadInfoMode(int port, int term, int offs);
int  PadSetMainMode(int socket, int offs, int lock);
int  PadInfoAct(int port, int actno, int term);
void PadSetAct(int port, u_char *data, int len);
int  PadSetActAlign(int port, u_char *data);

#endif
