/* PatchworkOS X11-style protocol messages, shared by X, wm and the clients.
 *
 * Every message has the same fixed size (XMSG). The kernel copies the whole
 * struct between process inboxes and fills in Sender with the sender pid.
 * The protocol follows X11 concepts: windows, map/unmap, configure, focus,
 * draw requests, properties, Expose/Configure/Button/Motion/Focus events.
 */

#ifndef PATCHWORK_XPROTO_H
#define PATCHWORK_XPROTO_H

#include "bootinfo.h"

#define X_TEXT_MAX 80

/* Requests: clients -> X server (pid X_PID). */
#define XREQ_CREATE        2  /* Win=id, Flags bit0 override, bit1 frame (Param3=client), X,Y,W,H, Text=title */
#define XREQ_MAP           3  /* Win */
#define XREQ_UNMAP         4  /* Win */
#define XREQ_MOVE          5  /* Win, X,Y,W,H: move/resize (alias XREQ_CONFIGURE) */
#define XREQ_DESTROY       6  /* Win */
#define XREQ_CLEAR         7  /* Win, Color: reset draw list to full window fill */
#define XREQ_RESET         8  /* Win: empty draw list, keep contents */
#define XREQ_FILL          9  /* Win, X,Y,W,H, Color (alias XREQ_FILL_RECT) */
#define XREQ_TEXT          10 /* Win, X,Y, Color, Text */
#define XREQ_CIRCLE        11 /* Win, X,Y=center, Param1=radius, Color */
#define XREQ_RING          12 /* Win, X,Y=center, Param1=radius, Param2=thickness, Color */
#define XREQ_FOCUS         13 /* Win: focus and raise a normal window */
#define XREQ_SET_TITLE     14 /* Win, Text=new title (also sets WM_NAME) */
#define XREQ_GET_GEOMETRY  15 /* Win: reply XEV_GEOMETRY to sender */
#define XREQ_SET_BACKGROUND 16 /* Win, Color: background pixel */
#define XREQ_LINE          17 /* Win, X,Y=start, W,H=end, Color */
#define XREQ_RECT          18 /* Win, X,Y,W,H, Color: outline rectangle */
#define XREQ_SET_PROPERTY  19 /* Win, Text="NAME=VALUE" */
#define XREQ_GET_PROPERTY  20 /* Win, Text=name: reply XEV_PROPERTY */
#define XREQ_DELETE_PROPERTY 21 /* Win, Text=name */
#define XREQ_BELL          22 /* Win: beep request (no-op) */

/* X11-style aliases for the request names. */
#define XREQ_CONFIGURE     XREQ_MOVE
#define XREQ_FILL_RECT     XREQ_FILL
#define XREQ_FOCUS_WINDOW  XREQ_FOCUS
#define XREQ_CHANGE_PROPERTY XREQ_SET_PROPERTY

/* Events: X server -> wm or client. */
#define XEV_WINDOW        101 /* Win, Sender=owner pid, Flags, X,Y,W,H, Text: sent to wm */
#define XEV_CONFIGURE     102 /* Win, X,Y,W,H: sent to wm when a normal window moves/resizes */
#define XEV_KEY           103 /* Win, Param1=char, Param2=keysym, Param3=1 press/0 release */
#define XEV_MOUSE         104 /* X,Y absolute, Param1=buttons, Param2=0 motion/1 button, Param3=1 press/0 release: to wm */
#define XEV_CLOSE         105 /* Win: sent to client when wm closes its window */
#define XEV_FOCUS         106 /* Win: sent to wm when the focused window changes (0=none) */
#define XEV_EXPOSE        107 /* Win, X,Y,W,H: client should repaint */
#define XEV_BUTTON        108 /* Win, X,Y=window-relative, Param1=button(1..3), Param3=1 press/0 release */
#define XEV_MOTION        109 /* Win, X,Y=window-relative, Param1=buttons */
#define XEV_CONFIGURE_NOTIFY 110 /* Win, X,Y,W,H: sent to client after move/resize */
#define XEV_FOCUS_IN      111 /* Win: client got focus */
#define XEV_FOCUS_OUT     112 /* Win: client lost focus */
#define XEV_RENAME        113 /* Win, Text=new title: sent to wm */
#define XEV_GEOMETRY      114 /* Win, X,Y,W,H: reply to XREQ_GET_GEOMETRY */
#define XEV_PROPERTY      115 /* Win, Param1=found, Text=value: reply to XREQ_GET_PROPERTY */
#define XEV_ERROR         116 /* Win, Param1=bad request type, Param2=XERR_* code */
#define XEV_MAP_NOTIFY    117 /* Win: window mapped */
#define XEV_UNMAP_NOTIFY  118 /* Win: window unmapped */
#define XEV_DESTROY_NOTIFY 119 /* Win: window destroyed */
#define XEV_ENTER         120 /* Win, X,Y=window-relative */
#define XEV_LEAVE         121 /* Win */

/* Error codes for XEV_ERROR (X11-style). */
#define XERR_BAD_WINDOW   1
#define XERR_BAD_REQUEST  2
#define XERR_BAD_VALUE    3

/* xterm <-> sh messages (not X). Sender holds the pid of the other side. */
#define XSH_INPUT     200 /* xterm -> sh: Param1 = character */
#define XSH_OUTPUT    201 /* sh -> xterm: Text = character stream (\n, \b allowed) */
#define XSH_CLEAR     202 /* sh -> xterm: clear the terminal screen */
#define XSH_INIT      203 /* xterm -> sh: "your input comes from me" (Sender = xterm pid) */
#define XSH_EXIT      204 /* xterm -> sh: terminal window closed, exit */
#define XSH_FG        205 /* sh -> xterm: Param1 = foreground child pid (0 = shell) */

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
