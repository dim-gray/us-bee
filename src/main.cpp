// us-bee - USB partition & format tool for Windows (32-bit)
// Native Win32 controls, laid out in the style of Rufus. MIT License.
#define UNICODE
#define _UNICODE
#ifndef WINVER
#define WINVER 0x0601
#endif
#define _WIN32_WINNT 0x0601
#include <windows.h>
#include <windowsx.h>
#include <commctrl.h>
#include <algorithm>
#include <string>
#include <vector>
#include <functional>
#include <stdio.h>
#include <stdlib.h>
#include <wchar.h>
#include "disk.h"

#define APP_VERSION L"1.0.0"

// ===== ids =======================================================================================
enum {
    UB_DEVICE = 100, UB_LIST, UB_PARTLBL, UB_DELETE, UB_ACTIVE, UB_APPLY,
    UB_SCHEME, UB_CONVERT, UB_CLEAN, UB_WIPE, UB_RO,
    UB_LABEL, UB_FS, UB_LETTER, UB_SIZE, UB_UNIT, UB_ALL, UB_QUICK,
    UB_CREATE, UB_FORMAT, UB_STATUS, UB_REFRESH, UB_ABOUT, UB_CLOSE, UB_SB
};

// ===== state =====================================================================================
static HINSTANCE g_inst;
static HWND g_hwnd, g_sb;
static HFONT g_font, g_fontH;
static float g_s = 1.f;
static std::vector<DiskInfo> g_disks;
static int g_sel = -1, g_part = -1;
static bool g_busy = false, g_fill = false;
static std::wstring g_stText = L"READY";
static int g_stPct = 0, g_anim = 0;

static int S(int v) { return (int)(v * g_s + 0.5f); }
static HWND C(int id) { return GetDlgItem(g_hwnd, id); }
static DiskInfo* CurDisk() { return (g_sel >= 0 && g_sel < (int)g_disks.size()) ? &g_disks[g_sel] : NULL; }
static PartInfo* CurPart() {
    DiskInfo* d = CurDisk();
    if (!d || g_part < 0 || g_part >= (int)d->parts.size()) return NULL;
    return &d->parts[g_part];
}
static std::wstring Num(int n) { wchar_t b[16]; _snwprintf(b, 15, L"%d", n); b[15] = 0; return b; }
static std::wstring GetText(int id) {
    wchar_t b[256]; GetWindowTextW(C(id), b, 255); b[255] = 0; return b;
}
static void En(int id, bool on) { EnableWindow(C(id), on ? TRUE : FALSE); }
static const wchar_t* FSN[] = { L"FAT32", L"exFAT", L"NTFS", L"" };

static std::wstring PartDesc(PartInfo* p) {
    std::wstring s;
    if (p->letter) { s += p->letter; s += L": "; }
    if (!p->label.empty()) s += L"\"" + p->label + L"\" ";
    s += L"(" + FormatSize(p->length) + L")";
    return s;
}

// ===== status bar control (Rufus-style progress with centered text) ==============================
static void SetStatus(const std::wstring& t, int pct) {
    g_stText = t; g_stPct = pct;
    if (g_hwnd) InvalidateRect(C(UB_STATUS), NULL, FALSE);
}

static LRESULT CALLBACK StatusProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    switch (m) {
    case WM_ERASEBKGND: return 1;
    case WM_PAINT: {
        PAINTSTRUCT ps; HDC dc = BeginPaint(h, &ps);
        RECT rc; GetClientRect(h, &rc);
        HDC mem = CreateCompatibleDC(dc);
        HBITMAP bm = CreateCompatibleBitmap(dc, rc.right, rc.bottom);
        HGDIOBJ old = SelectObject(mem, bm);
        HBRUSH bg = CreateSolidBrush(RGB(230, 230, 230)); FillRect(mem, &rc, bg); DeleteObject(bg);
        HBRUSH fg = CreateSolidBrush(RGB(6, 176, 37));
        int bw = rc.right - 2;
        if (g_stPct < 0) {
            int seg = bw / 3, pos = (g_anim * 7) % (bw + seg) - seg;
            RECT f = { 1 + std::max(0, pos), 1, 1 + std::min(bw, pos + seg), rc.bottom - 1 };
            if (f.right > f.left) FillRect(mem, &f, fg);
        } else if (g_stPct > 0) {
            RECT f = { 1, 1, 1 + bw * std::min(100, g_stPct) / 100, rc.bottom - 1 };
            FillRect(mem, &f, fg);
        }
        DeleteObject(fg);
        HBRUSH bd = CreateSolidBrush(RGB(188, 188, 188)); FrameRect(mem, &rc, bd); DeleteObject(bd);
        SelectObject(mem, g_font);
        SetBkMode(mem, TRANSPARENT); SetTextColor(mem, RGB(0, 0, 0));
        DrawTextW(mem, g_stText.c_str(), -1, &rc, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
        BitBlt(dc, 0, 0, rc.right, rc.bottom, mem, 0, 0, SRCCOPY);
        SelectObject(mem, old); DeleteObject(bm); DeleteDC(mem);
        EndPaint(h, &ps);
        return 0; }
    }
    return DefWindowProcW(h, m, w, l);
}

// ===== jobs ======================================================================================
struct Job {
    std::function<bool(std::wstring&)> fn;
    std::wstring title, okMsg, err;
    bool ok;
};

static void UpdateUi();
static void RefreshDisks();

static DWORD WINAPI JobProc(LPVOID p) {
    Job* j = (Job*)p;
    CoInitialize(NULL);
    std::wstring e;
    j->ok = j->fn(e);
    j->err = e;
    CoUninitialize();
    PostMessageW(g_hwnd, WM_APP + 1, 0, (LPARAM)j);
    return 0;
}

static void StartJob(const wchar_t* title, std::function<bool(std::wstring&)> fn, const wchar_t* okMsg) {
    Job* j = new Job;
    j->fn = fn; j->title = title; j->okMsg = okMsg; j->ok = false;
    g_busy = true;
    InterlockedExchange(&g_progress, -1);
    SetStatus(std::wstring(title) + L"...", -1);
    UpdateUi();
    SetTimer(g_hwnd, 1, 33, NULL);
    HANDLE t = CreateThread(NULL, 0, JobProc, j, 0, NULL);
    if (t) CloseHandle(t);
}

static bool Confirm(const std::wstring& what) {
    std::wstring t = L"WARNING: " + what + L"\n\nTo continue with this operation, click OK. To quit click CANCEL.";
    return MessageBoxW(g_hwnd, t.c_str(), L"us-bee", MB_OKCANCEL | MB_ICONWARNING | MB_DEFBUTTON2) == IDOK;
}
static void Info(const std::wstring& t, UINT icon = MB_ICONINFORMATION) {
    MessageBoxW(g_hwnd, t.c_str(), L"us-bee", MB_OK | icon);
}

// ===== list / combo population ===================================================================
static std::wstring DiskTitle(const DiskInfo& d) {
    std::wstring s = d.name;
    std::wstring letters;
    for (size_t i = 0; i < d.parts.size(); i++)
        if (d.parts[i].letter) { if (!letters.empty()) letters += L", "; letters += d.parts[i].letter; letters += L":"; }
    if (!letters.empty()) s += L" (" + letters + L")";
    s += L" [" + FormatSize(d.size) + L"]";
    return s;
}

static void FillList() {
    g_fill = true;
    HWND lv = C(UB_LIST);
    ListView_DeleteAllItems(lv);
    DiskInfo* d = CurDisk();
    ULONGLONG freeTotal = 0;
    if (d) {
        for (size_t i = 0; i < d->gaps.size(); i++) freeTotal += d->gaps[i].length;
        for (size_t i = 0; i < d->parts.size(); i++) {
            PartInfo& p = d->parts[i];
            std::wstring num = Num((int)i + 1);
            LVITEMW it; ZeroMemory(&it, sizeof it);
            it.mask = LVIF_TEXT; it.iItem = (int)i; it.pszText = (LPWSTR)num.c_str();
            ListView_InsertItem(lv, &it);
            std::wstring letter = p.letter ? std::wstring(1, p.letter) + L":" : L"";
            std::wstring label = p.extended ? L"(extended)" : p.label;
            std::wstring fs = p.hasFs ? p.fs : (p.extended ? L"" : L"RAW");
            std::wstring flags = p.active ? L"Active" : L"";
            ListView_SetItemText(lv, (int)i, 1, (LPWSTR)letter.c_str());
            ListView_SetItemText(lv, (int)i, 2, (LPWSTR)label.c_str());
            ListView_SetItemText(lv, (int)i, 3, (LPWSTR)fs.c_str());
            ListView_SetItemText(lv, (int)i, 4, (LPWSTR)FormatSize(p.length).c_str());
            ListView_SetItemText(lv, (int)i, 5, (LPWSTR)(p.hasFs ? FormatSize(p.freeBytes).c_str() : L""));
            ListView_SetItemText(lv, (int)i, 6, (LPWSTR)flags.c_str());
        }
    }
    std::wstring cap = L"Partitions";
    if (d && d->style != 0) cap += L"  -  " + FormatSize(freeTotal) + L" unallocated";
    else if (d) cap += L"  -  disk is not initialized";
    SetWindowTextW(C(UB_PARTLBL), cap.c_str());
    g_fill = false;
}

static void ApplyLabelLimit() {
    int fs = (int)SendMessageW(C(UB_FS), CB_GETCURSEL, 0, 0);
    SendMessageW(C(UB_LABEL), EM_LIMITTEXT, fs == 2 ? 32 : 11, 0);
}

static void OnPartChanged() {
    PartInfo* p = CurPart();
    if (p && !p->extended) {
        SetWindowTextW(C(UB_LABEL), p->label.c_str());
        int fs = (p->fs == L"NTFS") ? 2 : (p->fs == L"exFAT" ? 1 : 0);
        SendMessageW(C(UB_FS), CB_SETCURSEL, fs, 0);
        ApplyLabelLimit();
    }
    SendMessageW(C(UB_LETTER), CB_SETCURSEL, 0, 0);
    UpdateUi();
}

static void OnDiskChanged() {
    g_part = -1;
    FillList();
    DiskInfo* d = CurDisk();
    SendMessageW(C(UB_SCHEME), CB_SETCURSEL, d ? (d->style == 2 ? 1 : 0) : -1, 0);
    SetWindowTextW(C(UB_LABEL), L"");
    SendMessageW(C(UB_LETTER), CB_SETCURSEL, 0, 0);
    ApplyLabelLimit();
    UpdateUi();
}

static void RefreshDisks() {
    int keep = (g_sel >= 0 && g_sel < (int)g_disks.size()) ? g_disks[g_sel].number : -1;
    g_disks = ListUsbDisks();
    g_sel = g_disks.empty() ? -1 : 0;
    for (size_t i = 0; i < g_disks.size(); i++) if (g_disks[i].number == keep) g_sel = (int)i;
    SendMessageW(C(UB_DEVICE), CB_RESETCONTENT, 0, 0);
    for (size_t i = 0; i < g_disks.size(); i++)
        SendMessageW(C(UB_DEVICE), CB_ADDSTRING, 0, (LPARAM)DiskTitle(g_disks[i]).c_str());
    SendMessageW(C(UB_DEVICE), CB_SETCURSEL, g_sel, 0);
    std::wstring sb = g_disks.empty() ? L"No USB device found" : Num((int)g_disks.size()) + (g_disks.size() == 1 ? L" device found" : L" devices found");
    SendMessageW(g_sb, SB_SETTEXTW, 0, (LPARAM)sb.c_str());
    OnDiskChanged();
}

static void UpdateUi() {
    bool en = !g_busy;
    DiskInfo* d = CurDisk(); PartInfo* p = CurPart();
    bool hasD = d != NULL, ro = hasD && d->readOnly;
    bool real = p && !p->extended;
    bool allSpace = SendMessageW(C(UB_ALL), BM_GETCHECK, 0, 0) == BST_CHECKED;
    En(UB_DEVICE, en && !g_disks.empty());
    En(UB_LIST, en && hasD);
    En(UB_DELETE, en && p && !ro);
    En(UB_ACTIVE, en && real && d->style == 1 && !p->active && !ro);
    En(UB_APPLY, en && real && !p->volume.empty());
    En(UB_SCHEME, en && hasD && !ro);
    En(UB_CONVERT, en && hasD && !ro);
    SetWindowTextW(C(UB_CONVERT), hasD && d->style == 0 ? L"Initialize" : L"Convert...");
    En(UB_CLEAN, en && hasD && !ro);
    En(UB_WIPE, en && hasD && !ro);
    En(UB_RO, en && hasD);
    SetWindowTextW(C(UB_RO), ro ? L"Clear read-only" : L"Set read-only");
    En(UB_LABEL, en && hasD);
    En(UB_FS, en && hasD);
    En(UB_LETTER, en && real);
    En(UB_ALL, en && hasD);
    En(UB_SIZE, en && hasD && !allSpace);
    En(UB_UNIT, en && hasD && !allSpace);
    En(UB_QUICK, en && hasD);
    En(UB_CREATE, en && hasD && d->style != 0 && !d->gaps.empty() && !ro);
    En(UB_FORMAT, en && real && !ro);
    En(UB_REFRESH, en);
}

// ===== actions ===================================================================================
static void DoCreate() {
    DiskInfo* d = CurDisk();
    if (!d) return;
    ULONGLONG big = 0;
    for (size_t i = 0; i < d->gaps.size(); i++) big = std::max(big, d->gaps[i].length);
    ULONGLONG sz = 0;
    bool all = SendMessageW(C(UB_ALL), BM_GETCHECK, 0, 0) == BST_CHECKED;
    if (!all) {
        std::wstring t = GetText(UB_SIZE);
        for (size_t i = 0; i < t.size(); i++) if (t[i] == L',') t[i] = L'.';
        wchar_t* end = NULL;
        double v = wcstod(t.c_str(), &end);
        if (end == t.c_str() || v <= 0) { Info(L"Enter a valid partition size.", MB_ICONWARNING); return; }
        bool gb = SendMessageW(C(UB_UNIT), CB_GETCURSEL, 0, 0) == 1;
        sz = (ULONGLONG)(v * (gb ? 1024.0 * 1024 * 1024 : 1024.0 * 1024));
        if (sz < 8ULL * 1024 * 1024) { Info(L"The partition must be at least 8 MB.", MB_ICONWARNING); return; }
        if (sz > big) { Info(L"That is larger than the largest free area (" + FormatSize(big) + L").", MB_ICONWARNING); return; }
    }
    int fi = (int)SendMessageW(C(UB_FS), CB_GETCURSEL, 0, 0);
    int dn = d->number;
    std::wstring fs = FSN[fi < 0 ? 0 : fi], lab = GetText(UB_LABEL);
    StartJob(L"Creating partition", [=](std::wstring& e) { return CreatePart(dn, sz, fs, lab, false, e); }, L"DONE");
}

static void DoFormat() {
    DiskInfo* d = CurDisk(); PartInfo* p = CurPart();
    if (!d || !p) return;
    int fi = (int)SendMessageW(C(UB_FS), CB_GETCURSEL, 0, 0);
    if (fi < 0 || fi > 2) { Info(L"Choose FAT32, exFAT or NTFS to format with.", MB_ICONWARNING); return; }
    if (!Confirm(L"ALL DATA ON PARTITION " + PartDesc(p) + L" OF '" + d->name + L"' WILL BE DESTROYED.")) return;
    int dn = d->number; ULONGLONG off = p->offset;
    std::wstring fs = FSN[fi], lab = GetText(UB_LABEL);
    bool quick = SendMessageW(C(UB_QUICK), BM_GETCHECK, 0, 0) == BST_CHECKED;
    int li = (int)SendMessageW(C(UB_LETTER), CB_GETCURSEL, 0, 0);
    bool setL = li >= 1; wchar_t letter = li >= 2 ? (wchar_t)(L'D' + (li - 2)) : 0;
    StartJob(quick ? L"Formatting (quick)" : L"Formatting",
             [=](std::wstring& e) {
                 if (!FormatPart(dn, off, fs, lab, quick, e)) return false;
                 if (setL && !SetLetterPart(dn, off, letter, e)) return false;
                 return true;
             }, L"DONE");
}

static void DoApply() {
    DiskInfo* d = CurDisk(); PartInfo* p = CurPart();
    if (!d || !p) return;
    int dn = d->number; ULONGLONG off = p->offset;
    std::wstring lab = GetText(UB_LABEL);
    bool setLab = (lab != p->label);
    int li = (int)SendMessageW(C(UB_LETTER), CB_GETCURSEL, 0, 0);
    bool setL = li >= 1; wchar_t letter = li >= 2 ? (wchar_t)(L'D' + (li - 2)) : 0;
    if (!setLab && !setL) { Info(L"Nothing to change: edit the volume label or pick a drive letter first."); return; }
    StartJob(L"Applying changes", [=](std::wstring& e) {
        if (setL && !SetLetterPart(dn, off, letter, e)) return false;
        if (setLab && !SetLabelPart(dn, off, lab, e)) return false;
        return true;
    }, L"DONE");
}

static void DoDelete() {
    DiskInfo* d = CurDisk(); PartInfo* p = CurPart();
    if (!d || !p) return;
    if (!Confirm(L"PARTITION " + PartDesc(p) + L" OF '" + d->name + L"' WILL BE DELETED. EVERYTHING STORED ON IT WILL BE LOST.")) return;
    int dn = d->number; ULONGLONG off = p->offset;
    StartJob(L"Deleting partition", [=](std::wstring& e) { return DeletePart(dn, off, e); }, L"DONE");
}

static void DoActive() {
    DiskInfo* d = CurDisk(); PartInfo* p = CurPart();
    if (!d || !p) return;
    int dn = d->number; ULONGLONG off = p->offset;
    StartJob(L"Setting active partition", [=](std::wstring& e) { return SetActivePart(dn, off, e); }, L"DONE");
}

static void DoConvert() {
    DiskInfo* d = CurDisk();
    if (!d) return;
    int sel = (int)SendMessageW(C(UB_SCHEME), CB_GETCURSEL, 0, 0);
    int style = (sel == 1) ? 2 : 1;
    int dn = d->number;
    if (d->style == 0) {
        if (!Confirm(L"'" + d->name + L"' (" + FormatSize(d->size) + L") HAS NO PARTITION TABLE. IT WILL BE INITIALIZED AS " + (style == 2 ? L"GPT." : L"MBR."))) return;
        StartJob(style == 2 ? L"Initializing as GPT" : L"Initializing as MBR", [=](std::wstring& e) { return InitDisk(dn, style, e); }, L"DONE");
        return;
    }
    if (style == d->style) { Info(std::wstring(L"This disk already uses ") + (style == 2 ? L"GPT." : L"MBR.") + L"\nPick the other partition scheme to convert it."); return; }
    if (!Confirm(L"ALL DATA ON '" + d->name + L"' (" + FormatSize(d->size) + L") WILL BE DESTROYED WHEN CONVERTING TO " + (style == 2 ? L"GPT." : L"MBR."))) return;
    StartJob(style == 2 ? L"Converting to GPT" : L"Converting to MBR", [=](std::wstring& e) { return ConvertDisk(dn, style, e); }, L"DONE");
}

static void DoClean(bool wipe) {
    DiskInfo* d = CurDisk();
    if (!d) return;
    std::wstring what = wipe ? L"EVERY SECTOR OF '" + d->name + L"' (" + FormatSize(d->size) + L") WILL BE OVERWRITTEN WITH ZEROS. THIS CAN TAKE A LONG TIME."
                             : L"ALL PARTITIONS AND DATA ON '" + d->name + L"' (" + FormatSize(d->size) + L") WILL BE DESTROYED.";
    if (!Confirm(what)) return;
    int dn = d->number;
    StartJob(wipe ? L"Wiping disk" : L"Cleaning disk", [=](std::wstring& e) { return CleanDisk(dn, wipe, e); }, L"DONE");
}

static void DoReadOnly() {
    DiskInfo* d = CurDisk();
    if (!d) return;
    int dn = d->number; bool ro = !d->readOnly;
    StartJob(L"Changing read-only attribute", [=](std::wstring& e) { return SetDiskReadOnly(dn, ro, e); }, L"DONE");
}

// ===== window ====================================================================================
static const int LM = 16, LW = 468;                 // content margin / width (logical px)
static const int Y_H1 = 6, Y_DEV_L = 40, Y_DEV = 56, Y_PART_L = 86, Y_LIST = 102, Y_PBTN = 212,
                 Y_SCH_L = 244, Y_SCH = 260, Y_H2 = 296, Y_LAB_L = 330, Y_LAB = 346, Y_FS_L = 376,
                 Y_FS = 392, Y_SZ_L = 422, Y_SZ = 438, Y_CBTN = 470, Y_H3 = 510, Y_STAT = 544,
                 Y_BOT = 580, CLIENT_H = 618;

static HWND Mk(const wchar_t* cls, const wchar_t* txt, DWORD style, int x, int y, int w, int h, int id, DWORD ex = 0) {
    HWND c = CreateWindowExW(ex, cls, txt, WS_CHILD | WS_VISIBLE | style, S(x), S(y), S(w), S(h),
                             g_hwnd, (HMENU)(INT_PTR)id, g_inst, NULL);
    SendMessageW(c, WM_SETFONT, (WPARAM)g_font, TRUE);
    return c;
}
static HWND Lbl(const wchar_t* t, int x, int y, int w, int id = -1) { return Mk(L"STATIC", t, SS_LEFT, x, y, w, 16, id); }
static HWND Btn(const wchar_t* t, int x, int y, int w, int id, int h = 24) { return Mk(L"BUTTON", t, WS_TABSTOP | BS_PUSHBUTTON, x, y, w, h, id); }
static HWND Combo(int x, int y, int w, int id) { return Mk(L"COMBOBOX", L"", WS_TABSTOP | WS_VSCROLL | CBS_DROPDOWNLIST, x, y, w, 240, id); }
static void Add(int id, const wchar_t* t) { SendMessageW(C(id), CB_ADDSTRING, 0, (LPARAM)t); }

static void CreateControls() {
    Lbl(L"Device", LM, Y_DEV_L, 200);
    Combo(LM, Y_DEV, LW, UB_DEVICE);

    Lbl(L"Partitions", LM, Y_PART_L, LW, UB_PARTLBL);
    HWND lv = Mk(WC_LISTVIEWW, L"", WS_TABSTOP | LVS_REPORT | LVS_SINGLESEL | LVS_SHOWSELALWAYS, LM, Y_LIST, LW, 104, UB_LIST, WS_EX_CLIENTEDGE);
    ListView_SetExtendedListViewStyle(lv, LVS_EX_FULLROWSELECT | LVS_EX_DOUBLEBUFFER);
    const wchar_t* cols[] = { L"#", L"Letter", L"Label", L"File system", L"Size", L"Free", L"Flags" };
    int widths[] = { 26, 46, 104, 76, 68, 68, 62 };
    for (int i = 0; i < 7; i++) {
        LVCOLUMNW c; ZeroMemory(&c, sizeof c);
        c.mask = LVCF_TEXT | LVCF_WIDTH | LVCF_SUBITEM; c.pszText = (LPWSTR)cols[i]; c.cx = S(widths[i]); c.iSubItem = i;
        ListView_InsertColumn(lv, i, &c);
    }
    Btn(L"Delete", LM, Y_PBTN, 100, UB_DELETE);
    Btn(L"Set active", LM + 106, Y_PBTN, 100, UB_ACTIVE);
    Btn(L"Apply label / letter", LM + 212, Y_PBTN, 150, UB_APPLY);

    Lbl(L"Partition scheme and disk actions", LM, Y_SCH_L, LW);
    Combo(LM, Y_SCH, 120, UB_SCHEME);
    Add(UB_SCHEME, L"MBR"); Add(UB_SCHEME, L"GPT");
    Btn(L"Convert...", LM + 124, Y_SCH - 1, 84, UB_CONVERT);
    Btn(L"Clean", LM + 212, Y_SCH - 1, 70, UB_CLEAN);
    Btn(L"Wipe (zero all)", LM + 286, Y_SCH - 1, 96, UB_WIPE);
    Btn(L"Set read-only", LM + 386, Y_SCH - 1, 82, UB_RO);

    Lbl(L"Volume label", LM, Y_LAB_L, 200);
    Mk(L"EDIT", L"", WS_TABSTOP | ES_AUTOHSCROLL, LM, Y_LAB, LW, 22, UB_LABEL, WS_EX_CLIENTEDGE);

    Lbl(L"File system", LM, Y_FS_L, 224);
    Combo(LM, Y_FS, 224, UB_FS);
    Add(UB_FS, L"FAT32"); Add(UB_FS, L"exFAT"); Add(UB_FS, L"NTFS"); Add(UB_FS, L"(don't format)");
    SendMessageW(C(UB_FS), CB_SETCURSEL, 0, 0);
    Lbl(L"Drive letter", LM + 244, Y_FS_L, 224);
    Combo(LM + 244, Y_FS, 224, UB_LETTER);
    Add(UB_LETTER, L"(don't change)"); Add(UB_LETTER, L"None");
    for (wchar_t c = L'D'; c <= L'Z'; c++) { wchar_t t[4] = { c, L':', 0, 0 }; Add(UB_LETTER, t); }
    SendMessageW(C(UB_LETTER), CB_SETCURSEL, 0, 0);

    Lbl(L"New partition size", LM, Y_SZ_L, 224);
    Mk(L"EDIT", L"8", WS_TABSTOP | ES_AUTOHSCROLL, LM, Y_SZ, 90, 22, UB_SIZE, WS_EX_CLIENTEDGE);
    Combo(LM + 96, Y_SZ, 64, UB_UNIT);
    Add(UB_UNIT, L"MB"); Add(UB_UNIT, L"GB");
    SendMessageW(C(UB_UNIT), CB_SETCURSEL, 1, 0);
    Mk(L"BUTTON", L"Use all free space", WS_TABSTOP | BS_AUTOCHECKBOX, LM + 170, Y_SZ + 2, 150, 18, UB_ALL);
    SendMessageW(C(UB_ALL), BM_SETCHECK, BST_CHECKED, 0);
    Mk(L"BUTTON", L"Quick format", WS_TABSTOP | BS_AUTOCHECKBOX, LM + 340, Y_SZ + 2, 128, 18, UB_QUICK);
    SendMessageW(C(UB_QUICK), BM_SETCHECK, BST_CHECKED, 0);

    Btn(L"Create partition", LM, Y_CBTN, 224, UB_CREATE, 28);
    Btn(L"Format selected...", LM + 244, Y_CBTN, 224, UB_FORMAT, 28);

    Mk(L"UsBeeStatus", L"", 0, LM, Y_STAT, LW, 26, UB_STATUS);

    Btn(L"Refresh", LM, Y_BOT, 80, UB_REFRESH, 28);
    Btn(L"About", LM + 86, Y_BOT, 70, UB_ABOUT, 28);
    Btn(L"CLOSE", LM + LW - 110, Y_BOT, 110, UB_CLOSE, 28);

    g_sb = CreateWindowExW(0, STATUSCLASSNAMEW, L"", WS_CHILD | WS_VISIBLE | CCS_BOTTOM, 0, 0, 0, 0, g_hwnd, (HMENU)UB_SB, g_inst, NULL);
    SendMessageW(g_sb, WM_SETFONT, (WPARAM)g_font, TRUE);
}

static void PaintHeader(HDC dc, const wchar_t* t, int y) {
    SelectObject(dc, g_fontH);
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, RGB(0, 0, 0));
    RECT r = { S(LM), S(y), S(LM + LW), S(y + 28) };
    DrawTextW(dc, t, -1, &r, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
    SIZE sz; GetTextExtentPoint32W(dc, t, (int)wcslen(t), &sz);
    HPEN pen = CreatePen(PS_SOLID, std::max(1, S(2)), RGB(0, 0, 0));
    HGDIOBJ old = SelectObject(dc, pen);
    int ly = S(y + 14);
    MoveToEx(dc, S(LM) + sz.cx + S(12), ly, NULL);
    LineTo(dc, S(LM + LW), ly);
    SelectObject(dc, old); DeleteObject(pen);
}

static LRESULT CALLBACK WndProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    switch (m) {
    case WM_CREATE: {
        g_hwnd = h;
        HDC dc = GetDC(h); int dpi = GetDeviceCaps(dc, LOGPIXELSY); ReleaseDC(h, dc);
        g_s = dpi / 96.f; if (g_s < 1.f) g_s = 1.f;
        g_font = CreateFontW(-MulDiv(9, dpi, 72), 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI");
        g_fontH = CreateFontW(-MulDiv(14, dpi, 72), 0, 0, 0, FW_SEMIBOLD, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI Semibold");
        CreateControls();
        return 0; }
    case WM_ERASEBKGND: {
        RECT rc; GetClientRect(h, &rc);
        FillRect((HDC)w, &rc, GetSysColorBrush(COLOR_WINDOW));
        return 1; }
    case WM_PAINT: {
        PAINTSTRUCT ps; HDC dc = BeginPaint(h, &ps);
        PaintHeader(dc, L"Drive Properties", Y_H1);
        PaintHeader(dc, L"Format Options", Y_H2);
        PaintHeader(dc, L"Status", Y_H3);
        EndPaint(h, &ps);
        return 0; }
    case WM_CTLCOLORSTATIC: case WM_CTLCOLORBTN: {
        HDC dc = (HDC)w;
        SetBkColor(dc, GetSysColor(COLOR_WINDOW));
        SetTextColor(dc, GetSysColor(COLOR_WINDOWTEXT));
        return (LRESULT)GetSysColorBrush(COLOR_WINDOW); }
    case WM_COMMAND: {
        int id = LOWORD(w), code = HIWORD(w);
        if (g_busy && id != UB_CLOSE) return 0;
        switch (id) {
        case UB_DEVICE:
            if (code == CBN_SELCHANGE) { g_sel = (int)SendMessageW(C(UB_DEVICE), CB_GETCURSEL, 0, 0); OnDiskChanged(); }
            break;
        case UB_FS: if (code == CBN_SELCHANGE) ApplyLabelLimit(); break;
        case UB_ALL: if (code == BN_CLICKED) UpdateUi(); break;
        case UB_DELETE: DoDelete(); break;
        case UB_ACTIVE: DoActive(); break;
        case UB_APPLY: DoApply(); break;
        case UB_CONVERT: DoConvert(); break;
        case UB_CLEAN: DoClean(false); break;
        case UB_WIPE: DoClean(true); break;
        case UB_RO: DoReadOnly(); break;
        case UB_CREATE: DoCreate(); break;
        case UB_FORMAT: DoFormat(); break;
        case UB_REFRESH: RefreshDisks(); break;
        case UB_ABOUT:
            Info(std::wstring(L"us-bee ") + APP_VERSION + L"\nUSB partition and format tool for Windows.\n\nMIT License\nhttps://github.com/dim-gray/us-bee");
            break;
        case UB_CLOSE: SendMessageW(h, WM_CLOSE, 0, 0); break;
        }
        return 0; }
    case WM_NOTIFY: {
        NMHDR* nh = (NMHDR*)l;
        if (nh->idFrom == UB_LIST && nh->code == LVN_ITEMCHANGED && !g_fill) {
            NMLISTVIEW* nl = (NMLISTVIEW*)l;
            if (nl->uChanged & LVIF_STATE) {
                int s = ListView_GetNextItem(C(UB_LIST), -1, LVNI_SELECTED);
                if (s != g_part) { g_part = s; OnPartChanged(); }
            }
        }
        return 0; }
    case WM_DEVICECHANGE:
        if (w == 0x0007 || w == 0x8000 || w == 0x8004) SetTimer(h, 2, 900, NULL);
        return TRUE;
    case WM_TIMER:
        if (w == 1) {
            g_anim++;
            if (g_busy) {
                LONG pr = g_progress;
                std::wstring base = g_stText;
                size_t dots = base.find(L"...");
                if (dots != std::wstring::npos) base = base.substr(0, dots);
                g_stPct = (pr >= 0) ? (int)pr : -1;
                g_stText = base + L"..." + (pr >= 0 ? L" " + Num((int)pr) + L"%" : L"");
            }
            InvalidateRect(C(UB_STATUS), NULL, FALSE);
        } else if (w == 2) { KillTimer(h, 2); if (!g_busy) RefreshDisks(); }
        else if (w == 3) { KillTimer(h, 3); if (!g_busy) SetStatus(L"READY", 0); }
        return 0;
    case WM_APP + 1: {
        Job* j = (Job*)l;
        g_busy = false;
        KillTimer(h, 1);
        RefreshDisks();
        if (j->ok) { SetStatus(j->okMsg, 100); SetTimer(h, 3, 4000, NULL); }
        else {
            SetStatus(L"FAILED", 0);
            MessageBoxW(h, (j->title + L" failed.\n\n" + j->err).c_str(), L"us-bee", MB_OK | MB_ICONERROR);
        }
        delete j;
        return 0; }
    case WM_CLOSE:
        if (g_busy) {
            MessageBoxW(h, L"An operation is still running. Please wait until it finishes - closing now could damage the data on the drive.", L"us-bee", MB_OK | MB_ICONWARNING);
            return 0;
        }
        DestroyWindow(h);
        return 0;
    case WM_DESTROY: PostQuitMessage(0); return 0;
    }
    return DefWindowProcW(h, m, w, l);
}

int WINAPI WinMain(HINSTANCE inst, HINSTANCE, LPSTR, int show) {
    g_inst = inst;
    CoInitialize(NULL);
    INITCOMMONCONTROLSEX ic = { sizeof ic, ICC_LISTVIEW_CLASSES | ICC_BAR_CLASSES | ICC_STANDARD_CLASSES };
    InitCommonControlsEx(&ic);

    WNDCLASSEXW sc; ZeroMemory(&sc, sizeof sc);
    sc.cbSize = sizeof sc; sc.lpfnWndProc = StatusProc; sc.hInstance = inst; sc.lpszClassName = L"UsBeeStatus";
    sc.hCursor = LoadCursor(NULL, IDC_ARROW);
    RegisterClassExW(&sc);

    WNDCLASSEXW wc; ZeroMemory(&wc, sizeof wc);
    wc.cbSize = sizeof wc; wc.lpfnWndProc = WndProc; wc.hInstance = inst;
    wc.hCursor = LoadCursor(NULL, IDC_ARROW);
    wc.hbrBackground = GetSysColorBrush(COLOR_WINDOW);
    wc.hIcon = LoadIcon(NULL, IDI_APPLICATION); wc.hIconSm = wc.hIcon;
    wc.lpszClassName = L"UsBeeWnd";
    RegisterClassExW(&wc);

    HDC sdc = GetDC(NULL); float s = GetDeviceCaps(sdc, LOGPIXELSY) / 96.f; ReleaseDC(NULL, sdc);
    if (s < 1.f) s = 1.f;
    DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX | WS_CLIPCHILDREN;
    RECT r = { 0, 0, (LONG)(500 * s + 0.5f), (LONG)((CLIENT_H + 24) * s + 0.5f) };
    AdjustWindowRect(&r, style, FALSE);
    int ww = r.right - r.left, wh = r.bottom - r.top;
    int sx = (GetSystemMetrics(SM_CXSCREEN) - ww) / 2, sy = (GetSystemMetrics(SM_CYSCREEN) - wh) / 2;
    if (sx < 0) sx = 0;
    if (sy < 0) sy = 0;
    std::wstring title = std::wstring(L"us-bee ") + APP_VERSION + L" (Portable)";
    HWND h = CreateWindowExW(0, L"UsBeeWnd", title.c_str(), style, sx, sy, ww, wh, NULL, NULL, inst, NULL);
    ShowWindow(h, show);
    UpdateWindow(h);
    RefreshDisks();

    MSG msg;
    while (GetMessageW(&msg, NULL, 0, 0)) {
        if (!IsDialogMessageW(g_hwnd, &msg)) { TranslateMessage(&msg); DispatchMessageW(&msg); }
    }
    CoUninitialize();
    return (int)msg.wParam;
}
