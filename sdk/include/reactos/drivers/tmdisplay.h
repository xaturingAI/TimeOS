/*
 * PROJECT:     TimeOS
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * FILE:        sdk/include/reactos/drivers/tmdisplay.h
 * PURPOSE:     Screen handoff between the Linux display device and the NT
 *              display stack: the kernel notifies the callback object
 *              TM_DISPLAY_HANDOFF_NAME with Argument1 TM_DISPLAY_TO_LINUX or
 *              TM_DISPLAY_TO_NT after it took or gave back the screen
 *              (docs/design/linux-drm.md). dxgkrnl registers on it and
 *              presents the whole desktop again when the screen comes back.
 */

#ifndef _TMDISPLAY_H_
#define _TMDISPLAY_H_

#define TM_DISPLAY_HANDOFF_NAME     L"\\Callback\\TmDisplayHandoff"

#define TM_DISPLAY_TO_NT            ((PVOID)(ULONG_PTR)0)
#define TM_DISPLAY_TO_LINUX         ((PVOID)(ULONG_PTR)1)

#endif
