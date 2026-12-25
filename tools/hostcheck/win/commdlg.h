// Host-check stub of <commdlg.h>: the Print dialog (the only part PDFbin uses).
#pragma once
#include "windows.h"

#define PD_ALLPAGES                   0x00000000
#define PD_SELECTION                  0x00000001
#define PD_PAGENUMS                   0x00000002
#define PD_NOSELECTION                0x00000004
#define PD_NOPAGENUMS                 0x00000008
#define PD_RETURNDC                   0x00000100
#define PD_RETURNDEFAULT              0x00000400
#define PD_USEDEVMODECOPIESANDCOLLATE 0x00040000

typedef struct tagDEVNAMES {
    WORD wDriverOffset;
    WORD wDeviceOffset;
    WORD wOutputOffset;
    WORD wDefault;
} DEVNAMES;

typedef struct tagPRINTDLGW {
    DWORD     lStructSize;
    HWND      hwndOwner;
    HDC       hDC;
    HGLOBAL   hDevMode;
    HGLOBAL   hDevNames;
    DWORD     Flags;
    WORD      nFromPage;
    WORD      nToPage;
    WORD      nMinPage;
    WORD      nMaxPage;
    WORD      nCopies;
    HINSTANCE hInstance;
    LPARAM    lCustData;
    void*     lpfnPrintHook;
    void*     lpfnSetupHook;
    LPCWSTR   lpPrintTemplateName;
    LPCWSTR   lpSetupTemplateName;
    HANDLE    hPrintTemplate;
    HANDLE    hSetupTemplate;
} PRINTDLGW;

WINAPI BOOL PrintDlgW(PRINTDLGW* pd);
