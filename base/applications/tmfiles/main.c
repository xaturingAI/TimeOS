/*
 * PROJECT:     TimeOS
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * FILE:        base/applications/tmfiles/main.c
 * PURPOSE:     TimeOS Files - native Layout E file manager
 */

#include <windows.h>
#include <commctrl.h>
#include <reactos/drivers/tmfs_ioctl.h>

#define ID_PATH     100
#define ID_UP       101
#define ID_PLACES   102
#define ID_LIST     103
#define ID_STATUS   104

typedef struct _TM_ENTRY
{
    WCHAR Name[TMFS_MAX_NAME];
    ULONG Type;
    ULONG Mode;
    ULONG64 Size;
    ULONG64 InodeNumber;
} TM_ENTRY;

static HWND hPath, hUp, hPlaces, hList, hStatus;
static HANDLE hDevice = INVALID_HANDLE_VALUE;
static WCHAR CurrentPath[TMFS_MAX_PATH];
static TMFS_QUERY_CHILDREN QueryBuffer;

static void
CopyPath(
    _Out_writes_(Capacity) PWCHAR Destination,
    _In_ SIZE_T Capacity,
    _In_ PCWSTR Source)
{
    SIZE_T i;

    if (Capacity == 0)
    {
        return;
    }

    for (i = 0; i + 1 < Capacity && Source[i] != UNICODE_NULL; i++)
    {
        Destination[i] = Source[i];
    }
    Destination[i] = UNICODE_NULL;
}

static void
JoinPath(
    _Out_writes_(Capacity) PWCHAR Destination,
    _In_ SIZE_T Capacity,
    _In_ PCWSTR Base,
    _In_ PCWSTR Name)
{
    SIZE_T i = 0;
    SIZE_T j;

    for (j = 0; Base[j] != UNICODE_NULL && i + 1 < Capacity; j++)
    {
        Destination[i++] = Base[j];
    }

    if (i > 0 && i + 1 < Capacity)
    {
        Destination[i++] = L'/';
    }

    for (j = 0; Name[j] != UNICODE_NULL && i + 1 < Capacity; j++)
    {
        Destination[i++] = Name[j];
    }

    Destination[i] = UNICODE_NULL;
}

static BOOL
ParentPath(
    _Inout_ PWCHAR Path)
{
    SIZE_T Length = 0;
    SIZE_T i;

    while (Path[Length] != UNICODE_NULL)
    {
        Length++;
    }

    if (Length == 0)
    {
        return FALSE;
    }

    for (i = Length; i > 0; i--)
    {
        if (Path[i - 1] == L'/')
        {
            Path[i - 1] = UNICODE_NULL;
            return TRUE;
        }
    }

    Path[0] = UNICODE_NULL;
    return TRUE;
}

static const WCHAR *
TypeName(
    _In_ ULONG Type)
{
    switch (Type)
    {
        case TMFS_ENTRY_DIRECTORY: return L"Folder";
        case TMFS_ENTRY_FILE: return L"File";
        case TMFS_ENTRY_DEVICE: return L"Device";
        case TMFS_ENTRY_SYMLINK: return L"Link";
        default: return L"Other";
    }
}

static void
FormatSize(
    _In_ ULONG64 Size,
    _Out_writes_(32) PWCHAR Buffer)
{
    if (Size >= 1024 * 1024)
    {
        wsprintfW(Buffer, L"%lu.%lu MB",
                  (ULONG)(Size / (1024 * 1024)),
                  (ULONG)((Size % (1024 * 1024)) * 10 / (1024 * 1024)));
    }
    else if (Size >= 1024)
    {
        wsprintfW(Buffer, L"%lu.%lu KB",
                  (ULONG)(Size / 1024),
                  (ULONG)((Size % 1024) * 10 / 1024));
    }
    else
    {
        wsprintfW(Buffer, L"%lu B", (ULONG)Size);
    }
}

static void
FormatMode(
    _In_ ULONG Mode,
    _Out_writes_(5) PWCHAR Buffer)
{
    ULONG Value = Mode & 0777;
    ULONG i;

    Buffer[0] = L'0';
    for (i = 0; i < 3; i++)
    {
        Buffer[i + 1] = (WCHAR)(L'0' + ((Value >> ((2 - i) * 3)) & 7));
    }
    Buffer[4] = UNICODE_NULL;
}

static BOOL
OpenTmfsDevice(VOID)
{
    if (hDevice != INVALID_HANDLE_VALUE)
    {
        return TRUE;
    }

    hDevice = CreateFileW(TMFS_DEVICE_USER_PATH,
                          GENERIC_READ,
                          FILE_SHARE_READ | FILE_SHARE_WRITE,
                          NULL,
                          OPEN_EXISTING,
                          0,
                          NULL);

    return (hDevice != INVALID_HANDLE_VALUE);
}

static BOOL
QueryPage(
    _In_ PCWSTR Path,
    _In_ ULONG StartIndex)
{
    DWORD BytesReturned = 0;

    ZeroMemory(&QueryBuffer, sizeof(QueryBuffer));
    CopyPath(QueryBuffer.Path, TMFS_MAX_PATH, Path);
    QueryBuffer.StartIndex = StartIndex;
    QueryBuffer.MaxEntries = TMFS_MAX_CHILDREN;

    return DeviceIoControl(hDevice,
                           IOCTL_TMFS_QUERY_CHILDREN,
                           &QueryBuffer,
                           sizeof(QueryBuffer),
                           &QueryBuffer,
                           sizeof(QueryBuffer),
                           &BytesReturned,
                           NULL);
}

static int
CompareEntries(
    const void *Left,
    const void *Right)
{
    const TM_ENTRY *A = Left;
    const TM_ENTRY *B = Right;

    return lstrcmpiW(A->Name, B->Name);
}

static TM_ENTRY *
CollectEntries(
    _In_ PCWSTR Path,
    _Out_ PULONG EntryCount)
{
    TM_ENTRY *Entries = NULL;
    ULONG Count = 0;
    ULONG Capacity = 0;
    ULONG Start = 0;
    ULONG Total = 0;
    ULONG i;

    *EntryCount = 0;

    do
    {
        if (!QueryPage(Path, Start))
        {
            break;
        }

        Total = QueryBuffer.TotalEntries;

        for (i = 0; i < QueryBuffer.ReturnedEntries; i++)
        {
            PTMFS_ENTRY_INFO Info = &QueryBuffer.Entries[i];

            if (Count == Capacity)
            {
                ULONG NewCapacity = Capacity == 0 ? 32 : Capacity * 2;
                TM_ENTRY *NewEntries = Entries == NULL
                    ? HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY,
                                NewCapacity * sizeof(TM_ENTRY))
                    : HeapReAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, Entries,
                                  NewCapacity * sizeof(TM_ENTRY));
                if (NewEntries == NULL)
                {
                    HeapFree(GetProcessHeap(), 0, Entries);
                    *EntryCount = 0;
                    return NULL;
                }
                Entries = NewEntries;
                Capacity = NewCapacity;
            }

            CopyPath(Entries[Count].Name, TMFS_MAX_NAME, Info->Name);
            Entries[Count].Type = Info->Type;
            Entries[Count].Mode = Info->Mode;
            Entries[Count].Size = Info->Size;
            Entries[Count].InodeNumber = Info->InodeNumber;
            Count++;
        }

        if (QueryBuffer.ReturnedEntries == 0)
        {
            break;
        }

        Start += QueryBuffer.ReturnedEntries;
    } while (Start < Total);

    if (Count > 1)
    {
        qsort(Entries, Count, sizeof(TM_ENTRY), CompareEntries);
    }

    *EntryCount = Count;
    return Entries;
}

static void
SetStatus(
    _In_ PCWSTR Text)
{
    if (hStatus != NULL)
    {
        SendMessageW(hStatus, SB_SETTEXTW, 1, (LPARAM)Text);
    }
}

static void
UpdatePathBar(
    _In_ PCWSTR Path)
{
    WCHAR Display[TMFS_MAX_PATH + 2];

    if (Path[0] == UNICODE_NULL)
    {
        CopyPath(Display, TMFS_MAX_PATH, L"/");
    }
    else
    {
        Display[0] = L'/';
        CopyPath(Display + 1, TMFS_MAX_PATH, Path);
    }

    SetWindowTextW(hPath, Display);
    EnableWindow(hUp, Path[0] != UNICODE_NULL);
}

static void
PopulateList(
    _In_ PCWSTR Path)
{
    TM_ENTRY *Entries;
    ULONG Count = 0;
    ULONG i;
    WCHAR StatusText[128];

    ListView_DeleteAllItems(hList);

    if (!OpenTmfsDevice())
    {
        SetStatus(L"TMFS device unavailable");
        return;
    }

    Entries = CollectEntries(Path, &Count);

    for (i = 0; i < Count; i++)
    {
        LVITEMW Item;
        WCHAR SizeText[32];
        WCHAR ModeText[16];
        WCHAR InodeText[32];

        ZeroMemory(&Item, sizeof(Item));
        Item.mask = LVIF_TEXT | LVIF_PARAM;
        Item.iItem = (int)i;
        Item.pszText = Entries[i].Name;
        Item.lParam = (LPARAM)Entries[i].Type;
        ListView_InsertItem(hList, &Item);

        ListView_SetItemText(hList, (int)i, 1, (LPWSTR)TypeName(Entries[i].Type));
        FormatSize(Entries[i].Size, SizeText);
        ListView_SetItemText(hList, (int)i, 2, SizeText);
        FormatMode(Entries[i].Mode, ModeText);
        ListView_SetItemText(hList, (int)i, 3, ModeText);
        wsprintfW(InodeText, L"%lu", (ULONG)Entries[i].InodeNumber);
        ListView_SetItemText(hList, (int)i, 4, InodeText);
    }

    if (Entries != NULL)
    {
        HeapFree(GetProcessHeap(), 0, Entries);
    }

    wsprintfW(StatusText, L"%lu entries", Count);
    SetStatus(StatusText);
}

static void
PopulatePlaces(VOID)
{
    TM_ENTRY *Entries;
    ULONG Count = 0;
    ULONG i;

    SendMessageW(hPlaces, LB_RESETCONTENT, 0, 0);

    if (!OpenTmfsDevice())
    {
        return;
    }

    Entries = CollectEntries(L"", &Count);

    for (i = 0; i < Count; i++)
    {
        if (Entries[i].Type == TMFS_ENTRY_DIRECTORY)
        {
            SendMessageW(hPlaces, LB_ADDSTRING, 0, (LPARAM)Entries[i].Name);
        }
    }

    if (Entries != NULL)
    {
        HeapFree(GetProcessHeap(), 0, Entries);
    }
}

static void
Navigate(
    _In_ PCWSTR Path)
{
    CopyPath(CurrentPath, TMFS_MAX_PATH, Path);
    UpdatePathBar(CurrentPath);
    PopulateList(CurrentPath);
}

static LRESULT
OnCreate(
    _In_ HWND hWnd)
{
    RECT Rect;
    INITCOMMONCONTROLSEX Controls;

    Controls.dwSize = sizeof(Controls);
    Controls.dwICC = ICC_LISTVIEW_CLASSES | ICC_BAR_CLASSES;
    InitCommonControlsEx(&Controls);

    CopyPath(CurrentPath, TMFS_MAX_PATH, L"");

    hPath = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", L"/",
                            WS_CHILD | WS_VISIBLE | ES_READONLY | ES_AUTOHSCROLL,
                            0, 0, 0, 0, hWnd, (HMENU)ID_PATH, NULL, NULL);

    hUp = CreateWindowExW(0, L"BUTTON", L"Up",
                          WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON,
                          0, 0, 0, 0, hWnd, (HMENU)ID_UP, NULL, NULL);

    hPlaces = CreateWindowExW(WS_EX_CLIENTEDGE, L"LISTBOX", NULL,
                              WS_CHILD | WS_VISIBLE | WS_VSCROLL | LBS_NOTIFY,
                              0, 0, 0, 0, hWnd, (HMENU)ID_PLACES, NULL, NULL);

    hList = CreateWindowExW(WS_EX_CLIENTEDGE, WC_LISTVIEWW, NULL,
                            WS_CHILD | WS_VISIBLE | LVS_REPORT | LVS_SINGLESEL |
                            LVS_SHOWSELALWAYS,
                            0, 0, 0, 0, hWnd, (HMENU)ID_LIST, NULL, NULL);

    hStatus = CreateWindowExW(0, STATUSCLASSNAMEW, NULL,
                              WS_CHILD | WS_VISIBLE | SBARS_SIZEGRIP,
                              0, 0, 0, 0, hWnd, (HMENU)ID_STATUS, NULL, NULL);

    ListView_SetExtendedListViewStyle(hList, LVS_EX_FULLROWSELECT | LVS_EX_DOUBLEBUFFER);

    {
        LVCOLUMNW Column;

        ZeroMemory(&Column, sizeof(Column));
        Column.mask = LVCF_TEXT | LVCF_WIDTH | LVCF_SUBITEM;
        Column.pszText = L"Name";
        Column.cx = 280;
        ListView_InsertColumn(hList, 0, &Column);
        Column.pszText = L"Type";
        Column.cx = 90;
        ListView_InsertColumn(hList, 1, &Column);
        Column.pszText = L"Size";
        Column.cx = 100;
        ListView_InsertColumn(hList, 2, &Column);
        Column.pszText = L"Mode";
        Column.cx = 70;
        ListView_InsertColumn(hList, 3, &Column);
        Column.pszText = L"Inode";
        Column.cx = 70;
        ListView_InsertColumn(hList, 4, &Column);
    }

    SendMessageW(hStatus, SB_SETPARTS, 2, (LPARAM)(int[]){ 260, -1 });

    GetClientRect(hWnd, &Rect);
    SendMessageW(hWnd, WM_SIZE, 0, MAKELPARAM(Rect.right, Rect.bottom));

    PopulatePlaces();
    UpdatePathBar(CurrentPath);
    PopulateList(CurrentPath);

    if (hDevice == INVALID_HANDLE_VALUE)
    {
        MessageBoxW(hWnd,
                    L"The TMFS control device is not available.\n"
                    L"Layout E cannot be displayed.\n\n"
                    L"Build the kernel with ENABLE_TMFS enabled and boot it.",
                    L"TimeOS Files",
                    MB_ICONERROR | MB_OK);
    }

    return 0;
}

static void
OnSize(
    _In_ HWND hWnd)
{
    RECT Rect;
    RECT StatusRect;
    int TopHeight = 30;
    int PlacesWidth = 200;
    int Width;
    int Height;
    int StatusHeight = 24;

    GetClientRect(hWnd, &Rect);
    Width = Rect.right - Rect.left;
    Height = Rect.bottom - Rect.top;

    if (hStatus != NULL)
    {
        GetWindowRect(hStatus, &StatusRect);
        StatusHeight = StatusRect.bottom - StatusRect.top;
    }

    MoveWindow(hUp, 4, 4, 44, TopHeight - 8, TRUE);
    MoveWindow(hPath, 52, 4, Width - 56, TopHeight - 8, TRUE);

    MoveWindow(hPlaces, 4, TopHeight + 4, PlacesWidth, Height - TopHeight - StatusHeight - 8, TRUE);
    MoveWindow(hList, PlacesWidth + 8, TopHeight + 4,
               Width - PlacesWidth - 12, Height - TopHeight - StatusHeight - 8, TRUE);

    SendMessageW(hStatus, WM_SIZE, 0, 0);
}

static void
OnListDoubleClick(VOID)
{
    int Index = ListView_GetNextItem(hList, -1, LVNI_SELECTED);
    WCHAR Name[TMFS_MAX_NAME];
    LPARAM Type;
    WCHAR NewPath[TMFS_MAX_PATH];

    if (Index < 0)
    {
        return;
    }

    ListView_GetItemText(hList, Index, 0, Name, TMFS_MAX_NAME);

    {
        LVITEMW Item;

        ZeroMemory(&Item, sizeof(Item));
        Item.mask = LVIF_PARAM;
        Item.iItem = Index;

        if (!SendMessageW(hList, LVM_GETITEMW, 0, (LPARAM)&Item))
        {
            return;
        }

        Type = Item.lParam;
    }
    if (Type != TMFS_ENTRY_DIRECTORY)
    {
        return;
    }

    JoinPath(NewPath, TMFS_MAX_PATH, CurrentPath, Name);
    Navigate(NewPath);
}

static void
OnPlaceSelected(VOID)
{
    int Index = (int)SendMessageW(hPlaces, LB_GETCURSEL, 0, 0);
    WCHAR Name[TMFS_MAX_NAME];

    if (Index == LB_ERR)
    {
        return;
    }

    SendMessageW(hPlaces, LB_GETTEXT, Index, (LPARAM)Name);
    Navigate(Name);
}

static LRESULT CALLBACK
WndProc(
    _In_ HWND hWnd,
    _In_ UINT Message,
    _In_ WPARAM wParam,
    _In_ LPARAM lParam)
{
    switch (Message)
    {
        case WM_CREATE:
            return OnCreate(hWnd);

        case WM_SIZE:
            OnSize(hWnd);
            return 0;

        case WM_COMMAND:
            if (LOWORD(wParam) == ID_UP)
            {
                if (ParentPath(CurrentPath))
                {
                    Navigate(CurrentPath);
                    SendMessageW(hPlaces, LB_SETCURSEL, (WPARAM)-1, 0);
                }
                return 0;
            }
            if (LOWORD(wParam) == ID_PLACES && HIWORD(wParam) == LBN_DBLCLK)
            {
                OnPlaceSelected();
                return 0;
            }
            break;

        case WM_NOTIFY:
        {
            NMHDR *Header = (NMHDR *)lParam;

            if (Header->idFrom == ID_LIST && Header->code == NM_DBLCLK)
            {
                OnListDoubleClick();
                return 0;
            }
            break;
        }

        case WM_DESTROY:
            if (hDevice != INVALID_HANDLE_VALUE)
            {
                CloseHandle(hDevice);
                hDevice = INVALID_HANDLE_VALUE;
            }
            PostQuitMessage(0);
            return 0;
    }

    return DefWindowProcW(hWnd, Message, wParam, lParam);
}

int WINAPI
wWinMain(
    _In_ HINSTANCE hInstance,
    _In_opt_ HINSTANCE hPrevInstance,
    _In_opt_ LPWSTR lpCmdLine,
    _In_ int nCmdShow)
{
    WNDCLASSEXW WindowClass;
    HWND hWnd;
    MSG Message;

    UNREFERENCED_PARAMETER(hPrevInstance);
    UNREFERENCED_PARAMETER(lpCmdLine);

    ZeroMemory(&WindowClass, sizeof(WindowClass));
    WindowClass.cbSize = sizeof(WindowClass);
    WindowClass.lpfnWndProc = WndProc;
    WindowClass.hInstance = hInstance;
    WindowClass.hCursor = LoadCursorW(NULL, IDC_ARROW);
    WindowClass.hbrBackground = (HBRUSH)(COLOR_WINDOW + 1);
    WindowClass.lpszClassName = L"TimeOSFilesWindow";

    if (!RegisterClassExW(&WindowClass))
    {
        return 1;
    }

    hWnd = CreateWindowExW(0,
                           WindowClass.lpszClassName,
                           L"TimeOS Files",
                           WS_OVERLAPPEDWINDOW,
                           CW_USEDEFAULT, CW_USEDEFAULT,
                           900, 600,
                           NULL, NULL, hInstance, NULL);
    if (hWnd == NULL)
    {
        return 1;
    }

    ShowWindow(hWnd, nCmdShow);
    UpdateWindow(hWnd);

    while (GetMessageW(&Message, NULL, 0, 0) > 0)
    {
        TranslateMessage(&Message);
        DispatchMessageW(&Message);
    }

    return 0;
}
