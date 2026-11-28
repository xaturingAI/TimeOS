/*
 * PROJECT:     TimeOS
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * FILE:        sdk/include/reactos/drivers/tminput.h
 * PURPOSE:     Input tap shared by kbdclass, mouclass and the kernel:
 *              the class drivers hand every packet from the port driver to
 *              the callback object TM_INPUT_TAP_NAME (Argument1 is the class
 *              device object, Argument2 a TM_INPUT_TAP_PACKETS) before they
 *              queue it for win32k. The Linux personality registers on it to
 *              feed /dev/input/event* (docs/design/linux-evdev.md) and sets
 *              HideFromNt while a Linux session is on the screen
 *              (docs/design/linux-vt.md): win32k then gets only key and
 *              button releases, so nothing stays pressed on the NT side.
 *              Nobody registered: no effect.
 */

#ifndef _TMINPUT_H_
#define _TMINPUT_H_

#define TM_INPUT_TAP_NAME       L"\\Callback\\TmInputTap"

#define TM_INPUT_TAP_KEYBOARD   1
#define TM_INPUT_TAP_MOUSE      2

typedef struct _TM_INPUT_TAP_PACKETS
{
    ULONG Kind;
    ULONG Count;
    PVOID Data;
    BOOLEAN HideFromNt;
} TM_INPUT_TAP_PACKETS, *PTM_INPUT_TAP_PACKETS;

#endif
