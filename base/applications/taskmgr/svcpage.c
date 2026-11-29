/*
 * PROJECT:     TimeOS Task Manager
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Services page: every service Dinit supervises (Linux ones and
 *              the NT services it watches), tagged Linux or NT, plus the NT
 *              services and drivers it does not supervise
 *              (docs/design/dinit-init.md, stage 3). The list comes from
 *              `tmctl services --all --tsv`, a Linux shell script started
 *              through the image's busybox with a pipe for its output;
 *              Start and Stop go through tmctl (Dinit) or, for services
 *              Dinit does not supervise, the Service Control Manager.
 */

#include "precomp.h"
#include <winsvc.h>

#define IDC_SVC_LIST     4001
#define IDC_SVC_REFRESH  4002
#define IDC_SVC_START    4003
#define IDC_SVC_STOP     4004
#define SVC_OUTPUT_MAX   (256 * 1024)

HWND hServicesPage;
static HWND hServicesList, hRefresh, hStart, hStop;

static BOOL RunLinux(LPCWSTR Arguments, char **Output)
{
    WCHAR Busybox[MAX_PATH], Command[1024];
    SECURITY_ATTRIBUTES sa = { sizeof(sa), NULL, TRUE };
    STARTUPINFOW si;
    PROCESS_INFORMATION pi;
    HANDLE ReadEnd = NULL, WriteEnd = NULL;
    char *Buffer = NULL;
    DWORD Used = 0, Waited = 0;
    BOOL Ok;

    if (Output)
        *Output = NULL;
    GetWindowsDirectoryW(Busybox, MAX_PATH);
    StringCchCatW(Busybox, MAX_PATH, L"\\TimeOS\\linux\\rootbin\\busybox");
    StringCchPrintfW(Command, _countof(Command), L"busybox sh /usr/bin/tmctl %s", Arguments);
    if (!CreatePipe(&ReadEnd, &WriteEnd, &sa, 0))
        return FALSE;
    SetHandleInformation(ReadEnd, HANDLE_FLAG_INHERIT, 0);
    ZeroMemory(&si, sizeof(si));
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdInput = NULL;
    si.hStdOutput = WriteEnd;
    si.hStdError = WriteEnd;
    Ok = CreateProcessW(Busybox, Command, NULL, NULL, TRUE, CREATE_NO_WINDOW, NULL, NULL, &si, &pi);
    CloseHandle(WriteEnd);
    if (!Ok)
    {
        CloseHandle(ReadEnd);
        return FALSE;
    }
    Buffer = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, SVC_OUTPUT_MAX + 1);
    for (;;)
    {
        DWORD Avail = 0, Got = 0;

        if (!PeekNamedPipe(ReadEnd, NULL, 0, NULL, &Avail, NULL))
            break;
        if (Avail != 0 && Buffer != NULL && Used < SVC_OUTPUT_MAX)
        {
            if (!ReadFile(ReadEnd, Buffer + Used, min(Avail, SVC_OUTPUT_MAX - Used), &Got, NULL) || Got == 0)
                break;
            Used += Got;
            continue;
        }
        if (WaitForSingleObject(pi.hProcess, 50) == WAIT_OBJECT_0)
        {
            if (!PeekNamedPipe(ReadEnd, NULL, 0, NULL, &Avail, NULL) || Avail == 0)
                break;
        }
        else if ((Waited += 50) > 30000)
        {
            TerminateProcess(pi.hProcess, 1);
            break;
        }
    }
    CloseHandle(ReadEnd);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    if (Output)
        *Output = Buffer;
    else if (Buffer)
        HeapFree(GetProcessHeap(), 0, Buffer);
    return TRUE;
}

static void AddRow(int Row, LPCWSTR Type, LPCWSTR Name, LPCWSTR State)
{
    LVITEMW item;

    ZeroMemory(&item, sizeof(item));
    item.mask = LVIF_TEXT;
    item.iItem = Row;
    item.pszText = (LPWSTR)Name;
    ListView_InsertItem(hServicesList, &item);
    ListView_SetItemText(hServicesList, Row, 1, (LPWSTR)Type);
    ListView_SetItemText(hServicesList, Row, 2, (LPWSTR)State);
}

void RefreshServicesPage(void)
{
    char *Output = NULL, *Line, *Next;
    int Row = 0;

    if (hServicesList == NULL)
        return;
    SendMessageW(hServicesList, WM_SETREDRAW, FALSE, 0);
    ListView_DeleteAllItems(hServicesList);
    if (!RunLinux(L"services --tsv", &Output) || Output == NULL || Output[0] == 0)
    {
        AddRow(0, L"", L"(Linux services are not available: no Dinit or busybox)", L"");
    }
    else
    {
        for (Line = Output; Line && *Line; Line = Next)
        {
            WCHAR Fields[3][128];
            char *Tab1, *Tab2, *End;
            LPCWSTR Type;

            Next = strchr(Line, '\n');
            if (Next)
                *Next++ = 0;
            if ((End = strchr(Line, '\r')) != NULL)
                *End = 0;
            Tab1 = strchr(Line, '\t');
            Tab2 = Tab1 ? strchr(Tab1 + 1, '\t') : NULL;
            if (!Tab1 || !Tab2)
                continue;
            *Tab1 = 0;
            *Tab2 = 0;
            MultiByteToWideChar(CP_UTF8, 0, Line, -1, Fields[0], 128);
            MultiByteToWideChar(CP_UTF8, 0, Tab1 + 1, -1, Fields[1], 128);
            MultiByteToWideChar(CP_UTF8, 0, Tab2 + 1, -1, Fields[2], 128);
            if (!wcscmp(Fields[0], L"Linux"))
                Type = L"Linux";
            else if (!wcscmp(Fields[0], L"NT"))
                Type = L"NT";
            else if (!wcscmp(Fields[0], L"NT-driver"))
                Type = L"NT driver";
            else
                Type = L"NT (not supervised)";
            AddRow(Row++, Type, Fields[1], Fields[2]);
        }
    }
    if (Output)
        HeapFree(GetProcessHeap(), 0, Output);
    SendMessageW(hServicesList, WM_SETREDRAW, TRUE, 0);
    InvalidateRect(hServicesList, NULL, TRUE);
}

static void StartStop(BOOL Start)
{
    WCHAR Name[256], Type[64], Arguments[400];
    int Sel = ListView_GetNextItem(hServicesList, -1, LVNI_SELECTED);

    if (Sel < 0)
        return;
    ListView_GetItemText(hServicesList, Sel, 0, Name, _countof(Name));
    ListView_GetItemText(hServicesList, Sel, 1, Type, _countof(Type));
    if (!wcscmp(Type, L"Linux") || !wcscmp(Type, L"NT"))
    {
        StringCchPrintfW(Arguments, _countof(Arguments), L"%s %s", Start ? L"start" : L"stop", Name);
        RunLinux(Arguments, NULL);
    }
    else
    {
        SC_HANDLE Scm = OpenSCManagerW(NULL, NULL, SC_MANAGER_CONNECT);
        SC_HANDLE Svc = Scm ? OpenServiceW(Scm, Name, SERVICE_START | SERVICE_STOP) : NULL;
        SERVICE_STATUS Status;

        if (Svc)
        {
            if (Start)
                StartServiceW(Svc, 0, NULL);
            else
                ControlService(Svc, SERVICE_CONTROL_STOP, &Status);
            CloseServiceHandle(Svc);
        }
        if (Scm)
            CloseServiceHandle(Scm);
    }
    RefreshServicesPage();
}

static void Layout(HWND hWnd)
{
    RECT rc;
    int bw = 90, bh = 24, gap = 8;

    GetClientRect(hWnd, &rc);
    MoveWindow(hServicesList, 0, 0, rc.right, max(rc.bottom - bh - gap, 0), TRUE);
    MoveWindow(hStop, rc.right - bw, rc.bottom - bh, bw, bh, TRUE);
    MoveWindow(hStart, rc.right - 2 * bw - gap, rc.bottom - bh, bw, bh, TRUE);
    MoveWindow(hRefresh, rc.right - 3 * bw - 2 * gap, rc.bottom - bh, bw, bh, TRUE);
}

static LRESULT CALLBACK ServicesPageWndProc(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam)
{
    switch (msg)
    {
        case WM_CREATE:
        {
            LVCOLUMNW col;
            HFONT Font = (HFONT)GetStockObject(DEFAULT_GUI_FONT);

            hServicesList = CreateWindowExW(WS_EX_CLIENTEDGE, WC_LISTVIEWW, NULL,
                                            WS_CHILD | WS_VISIBLE | LVS_REPORT | LVS_SINGLESEL | LVS_SHOWSELALWAYS,
                                            0, 0, 0, 0, hWnd, (HMENU)IDC_SVC_LIST, hInst, NULL);
            ListView_SetExtendedListViewStyle(hServicesList, LVS_EX_FULLROWSELECT);
            ZeroMemory(&col, sizeof(col));
            col.mask = LVCF_TEXT | LVCF_WIDTH;
            col.cx = 170;
            col.pszText = L"Name";
            ListView_InsertColumn(hServicesList, 0, &col);
            col.cx = 70;
            col.pszText = L"Type";
            ListView_InsertColumn(hServicesList, 1, &col);
            col.cx = 90;
            col.pszText = L"State";
            ListView_InsertColumn(hServicesList, 2, &col);
            hRefresh = CreateWindowExW(0, L"BUTTON", L"&Refresh", WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON,
                                       0, 0, 0, 0, hWnd, (HMENU)IDC_SVC_REFRESH, hInst, NULL);
            hStart = CreateWindowExW(0, L"BUTTON", L"&Start", WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON,
                                     0, 0, 0, 0, hWnd, (HMENU)IDC_SVC_START, hInst, NULL);
            hStop = CreateWindowExW(0, L"BUTTON", L"S&top", WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON,
                                    0, 0, 0, 0, hWnd, (HMENU)IDC_SVC_STOP, hInst, NULL);
            SendMessageW(hServicesList, WM_SETFONT, (WPARAM)Font, FALSE);
            SendMessageW(hRefresh, WM_SETFONT, (WPARAM)Font, FALSE);
            SendMessageW(hStart, WM_SETFONT, (WPARAM)Font, FALSE);
            SendMessageW(hStop, WM_SETFONT, (WPARAM)Font, FALSE);
            return 0;
        }
        case WM_SIZE:
            Layout(hWnd);
            return 0;
        case WM_COMMAND:
            switch (LOWORD(wParam))
            {
                case IDC_SVC_REFRESH: RefreshServicesPage(); break;
                case IDC_SVC_START: StartStop(TRUE); break;
                case IDC_SVC_STOP: StartStop(FALSE); break;
            }
            return 0;
    }
    return DefWindowProcW(hWnd, msg, wParam, lParam);
}

HWND CreateServicesPage(HWND hParent, HWND hLikePage)
{
    WNDCLASSW wc;
    RECT rc;

    ZeroMemory(&wc, sizeof(wc));
    wc.lpfnWndProc = ServicesPageWndProc;
    wc.hInstance = hInst;
    wc.hCursor = LoadCursorW(NULL, (LPCWSTR)IDC_ARROW);
    wc.hbrBackground = (HBRUSH)(COLOR_BTNFACE + 1);
    wc.lpszClassName = L"TimeOSServicesPage";
    RegisterClassW(&wc);
    GetWindowRect(hLikePage, &rc);
    MapWindowPoints(NULL, hParent, (LPPOINT)&rc, 2);
    hServicesPage = CreateWindowExW(WS_EX_CONTROLPARENT, wc.lpszClassName, NULL, WS_CHILD | WS_CLIPCHILDREN,
                                    rc.left, rc.top, rc.right - rc.left, rc.bottom - rc.top,
                                    hParent, NULL, hInst, NULL);
    return hServicesPage;
}
