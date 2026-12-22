/* PatchworkOS X11-style protocol messages, shared by X, wm and the clients.
 *
 * Every message has the same fixed size (XMSG). The kernel copies the whole
 * struct between process inboxes and fills in Sender with the sender pid.
 */

#ifndef PATCHWORK_XPROTO_H
#define PATCHWORK_XPROTO_H

#include "bootinfo.h"

#define X_TEXT_MAX 80

/* Requests: clients -> X server (pid X_PID). */
#define XREQ_CREATE   2  /* Win = id, Flags bit0 = override, bit1 = frame (Param3 = client Win), X,Y,W,H, Text = title */
#define XREQ_MAP      3  /* Win */
#define XREQ_UNMAP    4  /* Win: hide the window */
#define XREQ_MOVE     5  /* Win, X,Y,W,H: move and/or resize */
#define XREQ_DESTROY  6  /* Win: remove the window */
#define XREQ_CLEAR    7  /* Win, Color: reset draw list to full window fill */
#define XREQ_RESET    8  /* Win: empty draw list, keep window contents */
#define XREQ_FILL     9  /* Win, X,Y,W,H (window-relative), Color */
#define XREQ_TEXT     10 /* Win, X,Y (window-relative), Color, Text */
#define XREQ_CIRCLE   11 /* Win, X,Y = center, Param1 = radius, Color */
#define XREQ_RING     12 /* Win, X,Y = center, Param1 = radius, Param2 = thickness, Color */
#define XREQ_FOCUS    13 /* Win: focus and raise a normal window */

/* Events: X server -> wm or client. */
#define XEV_WINDOW    101 /* Win, Sender = owner pid, Flags, X,Y,W,H, Text: sent to wm */
#define XEV_CONFIGURE 102 /* Win, X,Y,W,H: sent to wm when a normal window moves or resizes */
#define XEV_KEY       103 /* Win, Param1 = character: sent to the focused client */
#define XEV_MOUSE     104 /* X,Y = absolute, Param1 = buttons, Param2 = 0 motion / 1 button, Param3 = 1 press / 0 release: sent to wm */
#define XEV_CLOSE     105 /* Win: sent to the client when wm closes its window */
#define XEV_FOCUS     106 /* Win: sent to wm when the focused window changes (0 = none) */

/* xterm <-> sh messages (not X). Sender holds the pid of the other side. */
#define XSH_INPUT     200 /* xterm -> sh: Param1 = character */
#define XSH_OUTPUT    201 /* sh -> xterm: Text = character stream (\n, \b allowed) */
#define XSH_CLEAR     202 /* sh -> xterm: clear the terminal screen */
#define XSH_INIT      203 /* xterm -> sh: "your input comes from me" (Sender = xterm pid) */
#define XSH_EXIT      204 /* xterm -> sh: terminal window closed, exit */

typedef struct {
    UINT32 Type;
    UINT32 Win;
    UINT32 Sender;  /* filled in by the kernel */
    UINT32 Flags;
    INT32  X, Y, W, H;
    UINT32 Color;
    INT32  Param1, Param2, Param3;
    char   Text[X_TEXT_MAX];
} XMSG;

#endif
