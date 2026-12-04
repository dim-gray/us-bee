// us-bee - disk backend
#define UNICODE
#define _UNICODE
#ifndef WINVER
#define WINVER 0x0601
#endif
#define _WIN32_WINNT 0x0601
#include "disk.h"
#include "fat32.h"
#include <winioctl.h>
#include <objbase.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>
#include <algorithm>

volatile LONG g_progress = -1;

static const ULONGLONG MB = 1024ULL * 1024ULL;

// ---- fallbacks for older headers -------------------------------------------------------------
#ifndef IOCTL_DISK_SET_DISK_ATTRIBUTES
#define IOCTL_DISK_SET_DISK_ATTRIBUTES CTL_CODE(IOCTL_DISK_BASE, 0x003d, METHOD_BUFFERED, FILE_READ_ACCESS | FILE_WRITE_ACCESS)
#define IOCTL_DISK_GET_DISK_ATTRIBUTES CTL_CODE(IOCTL_DISK_BASE, 0x003c, METHOD_BUFFERED, FILE_READ_ACCESS)
typedef struct _SET_DISK_ATTRIBUTES {
    DWORD Version; BOOLEAN Persist; BYTE Reserved1[3];
    DWORDLONG Attributes; DWORDLONG AttributesMask; DWORD Reserved2[4];
} SET_DISK_ATTRIBUTES;
typedef struct _GET_DISK_ATTRIBUTES { DWORD Version; DWORD Reserved1; DWORDLONG Attributes; } GET_DISK_ATTRIBUTES;
#endif
#ifndef DISK_ATTRIBUTE_READ_ONLY
#define DISK_ATTRIBUTE_READ_ONLY 0x0000000000000002ULL
#endif

static const GUID GUID_BASIC = { 0xEBD0A0A2, 0xB9E5, 0x4433, { 0x87, 0xC0, 0x68, 0xB6, 0xB7, 0x26, 0x99, 0xC7 } };
static const GUID GUID_EFI   = { 0xC12A7328, 0xF81F, 0x11D2, { 0xBA, 0x4B, 0x00, 0xA0, 0xC9, 0x3E, 0xC9, 0x3B } };
static const GUID GUID_MSR   = { 0xE3C9E316, 0x0B5C, 0x4DB8, { 0x81, 0x7D, 0xF9, 0x2D, 0xF0, 0x02, 0x15, 0xAE } };

// ---- helpers ---------------------------------------------------------------------------------
std::wstring ErrText(DWORD e) {
    wchar_t buf[512] = L"";
    DWORD n = FormatMessageW(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, NULL, e, 0, buf, 511, NULL);
    while (n && (buf[n - 1] == L'\r' || buf[n - 1] == L'\n' || buf[n - 1] == L' ' || buf[n - 1] == L'.')) buf[--n] = 0;
    wchar_t out[640];
    _snwprintf(out, 639, L"%s (error %lu)", n ? buf : L"Unknown error", (unsigned long)e);
    out[639] = 0;
    return out;
}

std::wstring FormatSize(ULONGLONG b) {
    wchar_t t[64];
    double d = (double)b;
    if (b < 1024ULL * 1024) _snwprintf(t, 63, L"%.0f KB", d / 1024.0);
    else if (b < 1024ULL * 1024 * 1024) _snwprintf(t, 63, L"%.0f MB", d / (1024.0 * 1024.0));
    else if (b < 1024ULL * 1024 * 1024 * 1024) _snwprintf(t, 63, L"%.1f GB", d / (1024.0 * 1024.0 * 1024.0));
    else _snwprintf(t, 63, L"%.2f TB", d / (1024.0 * 1024.0 * 1024.0 * 1024.0));
    t[63] = 0;
    return t;
}

static HANDLE OpenDisk(int n, DWORD access) {
    wchar_t p[64];
    _snwprintf(p, 63, L"\\\\.\\PhysicalDrive%d", n);
    p[63] = 0;
    return CreateFileW(p, access, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
}

static std::wstring Trim(const std::string& s) {
    size_t a = 0, b = s.size();
    while (a < b && (s[a] == ' ' || s[a] == 0)) a++;
    while (b > a && (s[b - 1] == ' ' || s[b - 1] == 0)) b--;
    std::wstring r;
    for (size_t i = a; i < b; i++) r += (wchar_t)(unsigned char)s[i];
    return r;
}

static bool QueryUsb(int n, std::wstring& name) {
    HANDLE h = OpenDisk(n, 0);
    if (h == INVALID_HANDLE_VALUE) return false;
    STORAGE_PROPERTY_QUERY q;
    ZeroMemory(&q, sizeof q);
    q.PropertyId = StorageDeviceProperty;
    q.QueryType = PropertyStandardQuery;
    BYTE buf[1024];
    DWORD ret = 0;
    bool ok = false;
    if (DeviceIoControl(h, IOCTL_STORAGE_QUERY_PROPERTY, &q, sizeof q, buf, sizeof buf, &ret, NULL)) {
        STORAGE_DEVICE_DESCRIPTOR* d = (STORAGE_DEVICE_DESCRIPTOR*)buf;
        if (d->BusType == BusTypeUsb) {
            ok = true;
            std::string v, p;
            if (d->VendorIdOffset && d->VendorIdOffset < sizeof buf) v = (const char*)buf + d->VendorIdOffset;
            if (d->ProductIdOffset && d->ProductIdOffset < sizeof buf) p = (const char*)buf + d->ProductIdOffset;
            std::wstring wv = Trim(v), wp = Trim(p);
            name = wv;
            if (!wv.empty() && !wp.empty()) name += L" ";
            name += wp;
            if (name.empty()) name = L"USB Drive";
        }
    }
    CloseHandle(h);
    return ok;
}

// ---- volumes ---------------------------------------------------------------------------------
struct VolRec { std::wstring guid; int disk; ULONGLONG offset, length; };

static std::vector<VolRec> EnumVolumes() {
    std::vector<VolRec> out;
    wchar_t name[MAX_PATH];
    HANDLE f = FindFirstVolumeW(name, MAX_PATH);
    if (f == INVALID_HANDLE_VALUE) return out;
    do {
        std::wstring g = name;                      // volume GUID path
        std::wstring p = g;
        if (!p.empty() && p[p.size() - 1] == L'\\') p.erase(p.size() - 1);
        HANDLE h = CreateFileW(p.c_str(), 0, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
        if (h == INVALID_HANDLE_VALUE) continue;
        BYTE buf[1024];
        DWORD ret = 0;
        if (DeviceIoControl(h, IOCTL_VOLUME_GET_VOLUME_DISK_EXTENTS, NULL, 0, buf, sizeof buf, &ret, NULL)) {
            VOLUME_DISK_EXTENTS* e = (VOLUME_DISK_EXTENTS*)buf;
            if (e->NumberOfDiskExtents == 1) {
                VolRec r;
                r.guid = g;
                r.disk = (int)e->Extents[0].DiskNumber;
                r.offset = (ULONGLONG)e->Extents[0].StartingOffset.QuadPart;
                r.length = (ULONGLONG)e->Extents[0].ExtentLength.QuadPart;
                out.push_back(r);
            }
        }
        CloseHandle(h);
    } while (FindNextVolumeW(f, name, MAX_PATH));
    FindVolumeClose(f);
    return out;
}

static std::vector<std::wstring> VolumeLetters(const std::wstring& guid) {
    std::vector<std::wstring> out;
    wchar_t buf[512];
    DWORD len = 0;
    if (GetVolumePathNamesForVolumeNameW(guid.c_str(), buf, 512, &len)) {
        for (wchar_t* p = buf; *p; p += wcslen(p) + 1)
            if (wcslen(p) == 3 && p[1] == L':') out.push_back(p);
    }
    return out;
}

static wchar_t VolumeLetter(const std::wstring& guid) {
    std::vector<std::wstring> l = VolumeLetters(guid);
    return l.empty() ? 0 : (wchar_t)towupper(l[0][0]);
}

static bool FindVol(const std::vector<VolRec>& v, int disk, ULONGLONG off, std::wstring& guid) {
    for (size_t i = 0; i < v.size(); i++)
        if (v[i].disk == disk && v[i].offset == off) { guid = v[i].guid; return true; }
    return false;
}

static bool WaitVolume(int disk, ULONGLONG off, std::wstring& guid, int ms) {
    for (int t = 0; t <= ms; t += 250) {
        if (FindVol(EnumVolumes(), disk, off, guid)) return true;
        Sleep(250);
    }
    return false;
}

// Locks and dismounts volumes so the partition table can be changed.
struct VolLock {
    std::vector<HANDLE> hs;
    ~VolLock() { for (size_t i = 0; i < hs.size(); i++) CloseHandle(hs[i]); }
    bool Add(const std::wstring& guid, std::wstring& err) {
        std::wstring p = guid;
        if (!p.empty() && p[p.size() - 1] == L'\\') p.erase(p.size() - 1);
        HANDLE h = CreateFileW(p.c_str(), GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
        if (h == INVALID_HANDLE_VALUE) { err = L"Cannot open the volume: " + ErrText(GetLastError()); return false; }
        DWORD r = 0;
        bool locked = false;
        for (int i = 0; i < 10 && !locked; i++) {
            if (DeviceIoControl(h, FSCTL_LOCK_VOLUME, NULL, 0, NULL, 0, &r, NULL)) locked = true;
            else Sleep(300);
        }
        if (!locked) {
            CloseHandle(h);
            wchar_t L = VolumeLetter(guid);
            err = L"The volume";
            if (L) { err += L" "; err += L; err += L":"; }
            err += L" is in use by another program. Close any windows or programs using it and try again.";
            return false;
        }
        DeviceIoControl(h, FSCTL_DISMOUNT_VOLUME, NULL, 0, NULL, 0, &r, NULL);
        hs.push_back(h);
        return true;
    }
};

static bool LockDiskVolumes(int disk, VolLock& lk, std::wstring& err, ULONGLONG onlyOffset = (ULONGLONG)-1) {
    std::vector<VolRec> v = EnumVolumes();
    for (size_t i = 0; i < v.size(); i++) {
        if (v[i].disk != disk) continue;
        if (onlyOffset != (ULONGLONG)-1 && v[i].offset != onlyOffset) continue;
        if (!lk.Add(v[i].guid, err)) return false;
    }
    return true;
}

// ---- layout ----------------------------------------------------------------------------------
static bool ReadLayout(HANDLE h, std::vector<BYTE>& buf) {
    DWORD sz = 4096, ret = 0;
    for (int i = 0; i < 10; i++) {
        buf.assign(sz, 0);
        if (DeviceIoControl(h, IOCTL_DISK_GET_DRIVE_LAYOUT_EX, NULL, 0, buf.data(), sz, &ret, NULL)) return true;
        if (GetLastError() != ERROR_INSUFFICIENT_BUFFER) return false;
        sz *= 2;
    }
    return false;
}

static bool GuidEq(const GUID& a, const GUID& b) { return memcmp(&a, &b, sizeof(GUID)) == 0; }

static bool IsEmptyEntry(const PARTITION_INFORMATION_EX& e) {
    return e.PartitionLength.QuadPart == 0;
}

static std::wstring MbrTypeName(BYTE t) {
    switch (t) {
    case 0x01: return L"FAT12";
    case 0x04: case 0x06: case 0x0E: return L"FAT16";
    case 0x05: case 0x0F: case 0x85: return L"Extended";
    case 0x07: return L"NTFS / exFAT";
    case 0x0B: case 0x0C: return L"FAT32";
    case 0x82: return L"Linux swap";
    case 0x83: return L"Linux";
    case 0xEE: return L"GPT protective";
    case 0xEF: return L"EFI system";
    default: { wchar_t b[32]; _snwprintf(b, 31, L"Type 0x%02X", t); b[31] = 0; return b; }
    }
}

static ULONGLONG AlignUp(ULONGLONG v) { return (v + MB - 1) / MB * MB; }
static ULONGLONG AlignDown(ULONGLONG v) { return v / MB * MB; }

static void BuildGaps(DiskInfo& d) {
    d.gaps.clear();
    if (d.style == 0) return;
    ULONGLONG cur = AlignUp(d.usableStart);
    ULONGLONG end = AlignDown(d.usableEnd);
    for (size_t i = 0; i < d.parts.size(); i++) {
        if (d.parts[i].offset > cur && d.parts[i].offset - cur >= MB) {
            GapInfo g; g.offset = cur; g.length = AlignDown(d.parts[i].offset - cur);
            if (g.length >= MB) d.gaps.push_back(g);
        }
        ULONGLONG e = AlignUp(d.parts[i].offset + d.parts[i].length);
        if (e > cur) cur = e;
    }
    if (end > cur && end - cur >= MB) { GapInfo g; g.offset = cur; g.length = end - cur; d.gaps.push_back(g); }
}

static bool LoadDisk(int n, DiskInfo& d, const std::vector<VolRec>& vols) {
    std::wstring name;
    if (!QueryUsb(n, name)) return false;
    HANDLE h = OpenDisk(n, GENERIC_READ);
    if (h == INVALID_HANDLE_VALUE) h = OpenDisk(n, 0);
    if (h == INVALID_HANDLE_VALUE) return false;
    DWORD ret = 0;
    GET_LENGTH_INFORMATION li;
    ZeroMemory(&li, sizeof li);
    if (!DeviceIoControl(h, IOCTL_DISK_GET_LENGTH_INFO, NULL, 0, &li, sizeof li, &ret, NULL) || li.Length.QuadPart <= 0) {
        CloseHandle(h);
        return false;                                  // reader without a card
    }
    d.number = n;
    d.name = name;
    d.size = (ULONGLONG)li.Length.QuadPart;
    d.style = 0;
    d.readOnly = false;
    d.usableStart = d.usableEnd = 0;
    d.parts.clear();

    GET_DISK_ATTRIBUTES ga;
    ZeroMemory(&ga, sizeof ga);
    if (DeviceIoControl(h, IOCTL_DISK_GET_DISK_ATTRIBUTES, NULL, 0, &ga, sizeof ga, &ret, NULL))
        d.readOnly = (ga.Attributes & DISK_ATTRIBUTE_READ_ONLY) != 0;

    std::vector<BYTE> buf;
    if (ReadLayout(h, buf)) {
        DRIVE_LAYOUT_INFORMATION_EX* L = (DRIVE_LAYOUT_INFORMATION_EX*)buf.data();
        if (L->PartitionStyle == PARTITION_STYLE_MBR) {
            d.style = 1;
            d.usableStart = MB;
            d.usableEnd = d.size;
        } else if (L->PartitionStyle == PARTITION_STYLE_GPT) {
            d.style = 2;
            d.usableStart = (ULONGLONG)L->Gpt.StartingUsableOffset.QuadPart;
            d.usableEnd = d.usableStart + (ULONGLONG)L->Gpt.UsableLength.QuadPart;
        }
        if (d.style != 0) {
            for (DWORD i = 0; i < L->PartitionCount; i++) {
                const PARTITION_INFORMATION_EX& e = L->PartitionEntry[i];
                if (IsEmptyEntry(e)) continue;
                PartInfo p;
                p.index = (int)i;
                p.offset = (ULONGLONG)e.StartingOffset.QuadPart;
                p.length = (ULONGLONG)e.PartitionLength.QuadPart;
                p.gpt = (d.style == 2);
                p.extended = false; p.active = false; p.hasFs = false;
                p.mbrType = 0; p.letter = 0; p.freeBytes = 0;
                if (!p.gpt) {
                    p.mbrType = e.Mbr.PartitionType;
                    p.extended = (p.mbrType == 0x05 || p.mbrType == 0x0F || p.mbrType == 0x85);
                    p.active = e.Mbr.BootIndicator != 0;
                    p.typeName = MbrTypeName(p.mbrType);
                } else {
                    if (GuidEq(e.Gpt.PartitionType, GUID_BASIC)) p.typeName = L"Basic data";
                    else if (GuidEq(e.Gpt.PartitionType, GUID_EFI)) p.typeName = L"EFI system";
                    else if (GuidEq(e.Gpt.PartitionType, GUID_MSR)) p.typeName = L"Microsoft reserved";
                    else p.typeName = L"Other";
                    wchar_t nm[37]; memcpy(nm, e.Gpt.Name, 36 * sizeof(wchar_t)); nm[36] = 0;
                    p.label = nm;   // GPT partition name, replaced by volume label below if mounted
                }
                std::wstring guid;
                if (!p.extended && FindVol(vols, n, p.offset, guid)) {
                    p.volume = guid;
                    p.letter = VolumeLetter(guid);
                    wchar_t vl[MAX_PATH + 1] = L"", fs[64] = L"";
                    if (GetVolumeInformationW(guid.c_str(), vl, MAX_PATH, NULL, NULL, NULL, fs, 63)) {
                        p.label = vl; p.fs = fs; p.hasFs = true;
                    } else {
                        p.fs = L"RAW"; p.label = L"";
                    }
                    ULARGE_INTEGER fr, tot, tf;
                    if (p.hasFs && GetDiskFreeSpaceExW(guid.c_str(), &fr, &tot, &tf)) p.freeBytes = fr.QuadPart;
                } else if (!p.extended && p.gpt) {
                    p.fs = L"";
                }
                d.parts.push_back(p);
            }
        }
    }
    CloseHandle(h);
    std::sort(d.parts.begin(), d.parts.end(), [](const PartInfo& a, const PartInfo& b) { return a.offset < b.offset; });
    BuildGaps(d);
    return true;
}

std::vector<DiskInfo> ListUsbDisks() {
    std::vector<DiskInfo> out;
    std::vector<VolRec> vols = EnumVolumes();
    for (int n = 0; n < 64; n++) {
        DiskInfo d;
        if (LoadDisk(n, d, vols)) out.push_back(d);
    }
    return out;
}

static bool GetDisk(int n, DiskInfo& d) { return LoadDisk(n, d, EnumVolumes()); }

static bool WriteLayout(HANDLE h, const DRIVE_LAYOUT_INFORMATION_EX* src, std::vector<PARTITION_INFORMATION_EX> ents, std::wstring& err) {
    bool mbr = (src->PartitionStyle == PARTITION_STYLE_MBR);
    std::sort(ents.begin(), ents.end(), [](const PARTITION_INFORMATION_EX& a, const PARTITION_INFORMATION_EX& b) {
        return a.StartingOffset.QuadPart < b.StartingOffset.QuadPart; });
    DWORD cnt = (DWORD)ents.size();
    if (mbr) cnt = std::max<DWORD>(4, (cnt + 3) / 4 * 4);
    size_t sz = offsetof(DRIVE_LAYOUT_INFORMATION_EX, PartitionEntry) + (size_t)cnt * sizeof(PARTITION_INFORMATION_EX);
    std::vector<BYTE> b(sz, 0);
    DRIVE_LAYOUT_INFORMATION_EX* L = (DRIVE_LAYOUT_INFORMATION_EX*)b.data();
    L->PartitionStyle = src->PartitionStyle;
    L->PartitionCount = cnt;
    if (mbr) L->Mbr.Signature = src->Mbr.Signature;
    else L->Gpt = src->Gpt;
    for (size_t i = 0; i < ents.size(); i++) {
        L->PartitionEntry[i] = ents[i];
        L->PartitionEntry[i].PartitionNumber = (DWORD)(i + 1);
        L->PartitionEntry[i].RewritePartition = TRUE;
    }
    for (DWORD i = (DWORD)ents.size(); i < cnt; i++) {
        L->PartitionEntry[i].PartitionStyle = PARTITION_STYLE_MBR;
        L->PartitionEntry[i].RewritePartition = TRUE;
    }
    DWORD r = 0;
    if (!DeviceIoControl(h, IOCTL_DISK_SET_DRIVE_LAYOUT_EX, b.data(), (DWORD)sz, NULL, 0, &r, NULL)) {
        err = L"Could not write the partition table: " + ErrText(GetLastError());
        return false;
    }
    DeviceIoControl(h, IOCTL_DISK_UPDATE_PROPERTIES, NULL, 0, NULL, 0, &r, NULL);
    return true;
}

static void LayoutEntries(const DRIVE_LAYOUT_INFORMATION_EX* L, std::vector<PARTITION_INFORMATION_EX>& ents) {
    ents.clear();
    for (DWORD i = 0; i < L->PartitionCount; i++)
        if (!IsEmptyEntry(L->PartitionEntry[i])) ents.push_back(L->PartitionEntry[i]);
}

// ---- drive letters / formatting --------------------------------------------------------------
static wchar_t FirstFreeLetter() {
    DWORD m = GetLogicalDrives();
    for (int i = 3; i < 26; i++) if (!(m & (1u << i))) return (wchar_t)(L'A' + i);
    return 0;
}

static bool AssignLetter(const std::wstring& guid, wchar_t letter, std::wstring& err) {
    std::vector<std::wstring> cur = VolumeLetters(guid);
    if (letter && cur.size() == 1 && towupper(cur[0][0]) == letter) return true;
    for (size_t i = 0; i < cur.size(); i++) DeleteVolumeMountPointW(cur[i].c_str());
    if (!letter) return true;
    wchar_t mp[4] = { letter, L':', L'\\', 0 };
    if (!SetVolumeMountPointW(mp, guid.c_str())) {
        err = L"Could not assign the drive letter: " + ErrText(GetLastError());
        return false;
    }
    return true;
}

static wchar_t EnsureLetter(const std::wstring& guid, std::wstring& err) {
    wchar_t l = VolumeLetter(guid);
    if (l) return l;
    wchar_t f = FirstFreeLetter();
    if (!f) { err = L"No free drive letter is available."; return 0; }
    if (!AssignLetter(guid, f, err)) return 0;
    return f;
}

typedef BOOLEAN (WINAPI *FMIFS_CALLBACK)(ULONG Command, ULONG SubAction, PVOID ActionInfo);
typedef VOID (WINAPI *FORMATEX_FN)(PWCHAR DriveRoot, ULONG MediaType, PWCHAR FileSystemName, PWCHAR Label,
                                   BOOLEAN QuickFormat, ULONG ClusterSize, FMIFS_CALLBACK Callback);

static volatile LONG g_fmtDone = 0, g_fmtOk = 0, g_fmtCode = -1;

static bool FormatFat32Own(const std::wstring& guid, const std::wstring& label, bool quick, std::wstring& err);

static ULONGLONG VolumeLength(const std::wstring& guid) {
    std::wstring p = guid;
    if (!p.empty() && p[p.size() - 1] == L'\\') p.erase(p.size() - 1);
    HANDLE h = CreateFileW(p.c_str(), 0, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
    if (h == INVALID_HANDLE_VALUE) return 0;
    GET_LENGTH_INFORMATION li; ZeroMemory(&li, sizeof li);
    DWORD r = 0;
    DeviceIoControl(h, IOCTL_DISK_GET_LENGTH_INFO, NULL, 0, &li, sizeof li, &r, NULL);
    CloseHandle(h);
    return (ULONGLONG)li.Length.QuadPart;
}

static BOOLEAN WINAPI FormatCb(ULONG cmd, ULONG, PVOID info) {
    switch (cmd) {
    case 0:  // PROGRESS
        if (info) InterlockedExchange(&g_progress, (LONG)*(DWORD*)info);
        break;
    case 11: // DONE
        InterlockedExchange(&g_fmtOk, (info && *(BOOLEAN*)info) ? 1 : 0);
        InterlockedExchange(&g_fmtDone, 1);
        break;
    case 6: case 7: case 8: case 16:
        InterlockedExchange(&g_fmtCode, (LONG)cmd);
        break;
    }
    return TRUE;
}

static bool DoFormat(const std::wstring& guid, const std::wstring& fs, const std::wstring& label, bool quick, std::wstring& err) {
    wchar_t l = EnsureLetter(guid, err);
    if (!l) return false;
    // Windows refuses to format FAT32 above 32 GB, so us-bee uses its own formatter there.
    if (fs == L"FAT32" && VolumeLength(guid) > 32ULL * 1024 * 1024 * 1024)
        return FormatFat32Own(guid, label, quick, err);
    HMODULE m = LoadLibraryW(L"fmifs.dll");
    FORMATEX_FN fx = m ? (FORMATEX_FN)(void*)GetProcAddress(m, "FormatEx") : NULL;
    if (!fx) { err = L"fmifs.dll / FormatEx is not available on this system."; return false; }
    wchar_t root[4] = { l, L':', L'\\', 0 };
    std::wstring fsn = fs, lab = label;
    g_fmtDone = 0; g_fmtOk = 0; g_fmtCode = -1;
    InterlockedExchange(&g_progress, quick ? -1 : 0);
    fx(root, 0xC, (PWCHAR)fsn.c_str(), (PWCHAR)lab.c_str(), quick ? TRUE : FALSE, 0, FormatCb);
    if (!g_fmtDone || !g_fmtOk) {
        switch (g_fmtCode) {
        case 6:  err = L"Windows reported insufficient rights to format this volume."; break;
        case 7:  err = L"Windows does not support this file system on this volume."; break;
        case 8:  err = L"The volume is in use by another program."; break;
        case 16: err = L"The cluster size is too small for this volume."; break;
        default:
            err = L"Windows could not format the volume.";
        }
        return false;
    }
    return true;
}

// ---- disk level operations -------------------------------------------------------------------
static bool WriteZeros(HANDLE h, ULONGLONG pos, ULONGLONG len, void* zero, ULONGLONG chunk, bool progress, ULONGLONG total) {
    ULONGLONG done = 0;
    while (done < len) {
        DWORD n = (DWORD)std::min<ULONGLONG>(chunk, len - done), w = 0;
        LARGE_INTEGER p; p.QuadPart = (LONGLONG)(pos + done);
        if (!SetFilePointerEx(h, p, NULL, FILE_BEGIN)) return false;
        if (!WriteFile(h, zero, n, &w, NULL) || w != n) return false;
        done += n;
        if (progress && total) InterlockedExchange(&g_progress, (LONG)((done * 100) / total));
    }
    return true;
}

// ---- own FAT32 formatter (volumes above 32 GB) ------------------------------------------------
struct VolWriter {
    HANDLE h;
    void* zbuf;
    ULONGLONG done, total;
    bool progress;
    bool put(uint64_t off, const uint8_t* d, size_t n) {
        LARGE_INTEGER p; p.QuadPart = (LONGLONG)off;
        DWORD w = 0;
        return SetFilePointerEx(h, p, NULL, FILE_BEGIN) && WriteFile(h, d, (DWORD)n, &w, NULL) && w == n;
    }
    bool zero(uint64_t off, uint64_t len) {
        const ULONGLONG chunk = 1 * MB;
        while (len) {
            DWORD n = (DWORD)std::min<ULONGLONG>(chunk, len), w = 0;
            LARGE_INTEGER p; p.QuadPart = (LONGLONG)off;
            if (!SetFilePointerEx(h, p, NULL, FILE_BEGIN)) return false;
            if (!WriteFile(h, zbuf, n, &w, NULL) || w != n) return false;
            off += n; len -= n; done += n;
            if (progress && total) InterlockedExchange(&g_progress, (LONG)std::min<ULONGLONG>(100, done * 100 / total));
        }
        return true;
    }
};

static bool FormatFat32Own(const std::wstring& guid, const std::wstring& label, bool quick, std::wstring& err) {
    {
        VolLock lk;
        if (!lk.Add(guid, err)) return false;
        HANDLE h = lk.hs[0];
        DWORD r = 0;
        GET_LENGTH_INFORMATION li; ZeroMemory(&li, sizeof li);
        DISK_GEOMETRY geo; ZeroMemory(&geo, sizeof geo);
        BYTE eb[1024];
        if (!DeviceIoControl(h, IOCTL_DISK_GET_LENGTH_INFO, NULL, 0, &li, sizeof li, &r, NULL) ||
            !DeviceIoControl(h, IOCTL_DISK_GET_DRIVE_GEOMETRY, NULL, 0, &geo, sizeof geo, &r, NULL) ||
            !DeviceIoControl(h, IOCTL_VOLUME_GET_VOLUME_DISK_EXTENTS, NULL, 0, eb, sizeof eb, &r, NULL)) {
            err = L"Could not read the volume geometry: " + ErrText(GetLastError());
            return false;
        }
        VOLUME_DISK_EXTENTS* ve = (VOLUME_DISK_EXTENTS*)eb;
        Fat32Params P;
        P.bps = geo.BytesPerSector ? geo.BytesPerSector : 512;
        P.totalBytes = (ULONGLONG)li.Length.QuadPart / P.bps * P.bps;
        P.hiddenSectors = (ULONGLONG)ve->Extents[0].StartingOffset.QuadPart / P.bps;
        P.volId = (GetTickCount() * 2654435761u) ^ GetCurrentProcessId();
        P.full = !quick;
        for (size_t i = 0; i < label.size(); i++) P.label += (label[i] < 128 ? (char)label[i] : '_');

        VolWriter w;
        w.h = h; w.done = 0; w.total = P.totalBytes; w.progress = !quick;
        w.zbuf = VirtualAlloc(NULL, (SIZE_T)MB, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
        if (!w.zbuf) { err = L"Out of memory."; return false; }
        InterlockedExchange(&g_progress, quick ? -1 : 0);
        std::string serr;
        bool ok = Fat32Format(P, w, serr);
        DWORD werr = GetLastError();
        VirtualFree(w.zbuf, 0, MEM_RELEASE);
        if (!ok) {
            if (serr.empty()) err = L"Writing to the volume failed: " + ErrText(werr);
            else err = std::wstring(serr.begin(), serr.end());
            return false;
        }
        FlushFileBuffers(h);
        DeviceIoControl(h, FSCTL_DISMOUNT_VOLUME, NULL, 0, NULL, 0, &r, NULL);
    }   // lock released, handle closed - Windows remounts the new file system on next access
    for (int i = 0; i < 20; i++) {
        wchar_t fsn[64] = L"";
        if (GetVolumeInformationW(guid.c_str(), NULL, 0, NULL, NULL, NULL, fsn, 63) && wcscmp(fsn, L"FAT32") == 0) return true;
        Sleep(300);
    }
    err = L"The FAT32 file system was written, but Windows did not mount it. Unplug and replug the drive.";
    return false;
}

bool CleanDisk(int disk, bool zeroAll, std::wstring& err) {
    HANDLE h = OpenDisk(disk, GENERIC_READ | GENERIC_WRITE);
    if (h == INVALID_HANDLE_VALUE) { err = L"Cannot open the disk (run as administrator): " + ErrText(GetLastError()); return false; }
    VolLock lk;
    if (!LockDiskVolumes(disk, lk, err)) { CloseHandle(h); return false; }
    DWORD r = 0;
    DeviceIoControl(h, IOCTL_DISK_DELETE_DRIVE_LAYOUT, NULL, 0, NULL, 0, &r, NULL);
    GET_LENGTH_INFORMATION li; ZeroMemory(&li, sizeof li);
    DeviceIoControl(h, IOCTL_DISK_GET_LENGTH_INFO, NULL, 0, &li, sizeof li, &r, NULL);
    ULONGLONG size = (ULONGLONG)li.Length.QuadPart;
    const ULONGLONG chunk = 1 * MB;
    void* zero = VirtualAlloc(NULL, (SIZE_T)chunk, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    if (!zero) { CloseHandle(h); err = L"Out of memory."; return false; }
    bool ok;
    InterlockedExchange(&g_progress, zeroAll ? 0 : -1);
    if (zeroAll) ok = WriteZeros(h, 0, AlignDown(size), zero, chunk, true, AlignDown(size));
    else {
        ok = WriteZeros(h, 0, std::min<ULONGLONG>(chunk, size), zero, chunk, false, 0);
        if (ok && size > 2 * chunk) ok = WriteZeros(h, AlignDown(size) - chunk, chunk, zero, chunk, false, 0);
    }
    DWORD werr = GetLastError();
    VirtualFree(zero, 0, MEM_RELEASE);
    if (!ok) { CloseHandle(h); err = L"Writing to the disk failed: " + ErrText(werr); return false; }
    FlushFileBuffers(h);
    DeviceIoControl(h, IOCTL_DISK_UPDATE_PROPERTIES, NULL, 0, NULL, 0, &r, NULL);
    CloseHandle(h);
    return true;
}

bool InitDisk(int disk, int style, std::wstring& err) {
    HANDLE h = OpenDisk(disk, GENERIC_READ | GENERIC_WRITE);
    if (h == INVALID_HANDLE_VALUE) { err = L"Cannot open the disk (run as administrator): " + ErrText(GetLastError()); return false; }
    CREATE_DISK cd;
    ZeroMemory(&cd, sizeof cd);
    if (style == 2) {
        cd.PartitionStyle = PARTITION_STYLE_GPT;
        CoCreateGuid(&cd.Gpt.DiskId);
        cd.Gpt.MaxPartitionCount = 128;
    } else {
        cd.PartitionStyle = PARTITION_STYLE_MBR;
        cd.Mbr.Signature = (GetTickCount() * 2654435761u) | 1u;
    }
    DWORD r = 0;
    bool ok = DeviceIoControl(h, IOCTL_DISK_CREATE_DISK, &cd, sizeof cd, NULL, 0, &r, NULL) != 0;
    if (!ok) err = L"Could not initialize the disk: " + ErrText(GetLastError());
    else DeviceIoControl(h, IOCTL_DISK_UPDATE_PROPERTIES, NULL, 0, NULL, 0, &r, NULL);
    CloseHandle(h);
    return ok;
}

bool ConvertDisk(int disk, int style, std::wstring& err) {
    if (!CleanDisk(disk, false, err)) return false;
    Sleep(500);
    return InitDisk(disk, style, err);
}

bool SetDiskReadOnly(int disk, bool ro, std::wstring& err) {
    HANDLE h = OpenDisk(disk, GENERIC_READ | GENERIC_WRITE);
    if (h == INVALID_HANDLE_VALUE) { err = L"Cannot open the disk: " + ErrText(GetLastError()); return false; }
    SET_DISK_ATTRIBUTES a;
    ZeroMemory(&a, sizeof a);
    a.Version = sizeof a;
    a.Persist = TRUE;
    a.Attributes = ro ? DISK_ATTRIBUTE_READ_ONLY : 0;
    a.AttributesMask = DISK_ATTRIBUTE_READ_ONLY;
    DWORD r = 0;
    bool ok = DeviceIoControl(h, IOCTL_DISK_SET_DISK_ATTRIBUTES, &a, sizeof a, NULL, 0, &r, NULL) != 0;
    if (!ok) err = L"Could not change the read-only attribute: " + ErrText(GetLastError());
    CloseHandle(h);
    return ok;
}

// ---- partition operations --------------------------------------------------------------------
bool CreatePart(int disk, ULONGLONG sizeBytes, const std::wstring& fs, const std::wstring& label, bool active, std::wstring& err) {
    DiskInfo d;
    if (!GetDisk(disk, d)) { err = L"The drive is no longer available."; return false; }
    if (d.style == 0) { err = L"The disk is not initialized. Initialize it as MBR or GPT first."; return false; }
    if (d.readOnly) { err = L"The disk is read-only. Clear the read-only attribute first."; return false; }
    if (d.gaps.empty()) { err = L"There is no free space left on this disk."; return false; }

    ULONGLONG start = 0, len = 0;
    if (sizeBytes == 0) {
        size_t best = 0;
        for (size_t i = 1; i < d.gaps.size(); i++) if (d.gaps[i].length > d.gaps[best].length) best = i;
        start = d.gaps[best].offset; len = d.gaps[best].length;
    } else {
        len = AlignDown(sizeBytes);
        bool found = false;
        for (size_t i = 0; i < d.gaps.size() && !found; i++)
            if (d.gaps[i].length >= len) { start = d.gaps[i].offset; found = true; }
        if (!found) { err = L"There is no free area big enough for that size."; return false; }
    }
    if (len < 8 * MB) { err = L"The partition must be at least 8 MB."; return false; }

    int used = 0;
    for (size_t i = 0; i < d.parts.size(); i++) used++;
    if (d.style == 1) {
        if (used >= 4) { err = L"An MBR disk can only hold 4 primary partitions."; return false; }
        if (start + len > 4294967295ULL * 512ULL) { err = L"MBR cannot address space beyond 2 TB. Convert the disk to GPT."; return false; }
    }

    HANDLE h = OpenDisk(disk, GENERIC_READ | GENERIC_WRITE);
    if (h == INVALID_HANDLE_VALUE) { err = L"Cannot open the disk (run as administrator): " + ErrText(GetLastError()); return false; }
    std::vector<BYTE> buf;
    if (!ReadLayout(h, buf)) { err = L"Cannot read the partition table: " + ErrText(GetLastError()); CloseHandle(h); return false; }
    DRIVE_LAYOUT_INFORMATION_EX* L = (DRIVE_LAYOUT_INFORMATION_EX*)buf.data();
    std::vector<PARTITION_INFORMATION_EX> ents;
    LayoutEntries(L, ents);

    PARTITION_INFORMATION_EX ne;
    ZeroMemory(&ne, sizeof ne);
    ne.StartingOffset.QuadPart = (LONGLONG)start;
    ne.PartitionLength.QuadPart = (LONGLONG)len;
    ne.RewritePartition = TRUE;
    if (d.style == 2) {
        ne.PartitionStyle = PARTITION_STYLE_GPT;
        ne.Gpt.PartitionType = GUID_BASIC;
        CoCreateGuid(&ne.Gpt.PartitionId);
        wcsncpy(ne.Gpt.Name, label.c_str(), 35);
        ne.Gpt.Name[35] = 0;
    } else {
        ne.PartitionStyle = PARTITION_STYLE_MBR;
        ne.Mbr.PartitionType = (fs == L"FAT32") ? 0x0C : 0x07;
        ne.Mbr.RecognizedPartition = TRUE;
        ne.Mbr.BootIndicator = active ? TRUE : FALSE;
        if (active) for (size_t i = 0; i < ents.size(); i++) ents[i].Mbr.BootIndicator = FALSE;
    }
    ents.push_back(ne);
    bool ok = WriteLayout(h, L, ents, err);
    CloseHandle(h);
    if (!ok) return false;

    if (fs.empty()) return true;
    std::wstring guid;
    if (!WaitVolume(disk, start, guid, 15000)) {
        err = L"The partition was created but Windows did not mount it in time. Use Format on it.";
        return false;
    }
    Sleep(500);
    return DoFormat(guid, fs, label, true, err);
}

bool DeletePart(int disk, ULONGLONG offset, std::wstring& err) {
    DiskInfo d;
    if (!GetDisk(disk, d)) { err = L"The drive is no longer available."; return false; }
    if (d.readOnly) { err = L"The disk is read-only."; return false; }
    HANDLE h = OpenDisk(disk, GENERIC_READ | GENERIC_WRITE);
    if (h == INVALID_HANDLE_VALUE) { err = L"Cannot open the disk (run as administrator): " + ErrText(GetLastError()); return false; }
    VolLock lk;
    if (!LockDiskVolumes(disk, lk, err, offset)) { CloseHandle(h); return false; }
    std::vector<BYTE> buf;
    if (!ReadLayout(h, buf)) { err = L"Cannot read the partition table: " + ErrText(GetLastError()); CloseHandle(h); return false; }
    DRIVE_LAYOUT_INFORMATION_EX* L = (DRIVE_LAYOUT_INFORMATION_EX*)buf.data();
    std::vector<PARTITION_INFORMATION_EX> all, keep;
    LayoutEntries(L, all);
    bool found = false;
    for (size_t i = 0; i < all.size(); i++) {
        if ((ULONGLONG)all[i].StartingOffset.QuadPart == offset) found = true;
        else keep.push_back(all[i]);
    }
    if (!found) { err = L"The partition no longer exists."; CloseHandle(h); return false; }
    bool ok = WriteLayout(h, L, keep, err);
    CloseHandle(h);
    return ok;
}

static bool VolumeOf(int disk, ULONGLONG offset, std::wstring& guid, std::wstring& err) {
    if (!WaitVolume(disk, offset, guid, 3000)) {
        err = L"This partition has no mounted volume.";
        return false;
    }
    return true;
}

bool FormatPart(int disk, ULONGLONG offset, const std::wstring& fs, const std::wstring& label, bool quick, std::wstring& err) {
    DiskInfo d;
    if (GetDisk(disk, d) && d.readOnly) { err = L"The disk is read-only. Clear the read-only attribute first."; return false; }
    std::wstring guid;
    if (!VolumeOf(disk, offset, guid, err)) return false;
    return DoFormat(guid, fs, label, quick, err);
}

bool SetLetterPart(int disk, ULONGLONG offset, wchar_t letter, std::wstring& err) {
    std::wstring guid;
    if (!VolumeOf(disk, offset, guid, err)) return false;
    return AssignLetter(guid, letter, err);
}

bool SetLabelPart(int disk, ULONGLONG offset, const std::wstring& label, std::wstring& err) {
    std::wstring guid;
    if (!VolumeOf(disk, offset, guid, err)) return false;
    wchar_t l = EnsureLetter(guid, err);
    if (!l) return false;
    wchar_t root[4] = { l, L':', L'\\', 0 };
    if (!SetVolumeLabelW(root, label.c_str())) { err = L"Could not set the label: " + ErrText(GetLastError()); return false; }
    return true;
}

bool SetActivePart(int disk, ULONGLONG offset, std::wstring& err) {
    HANDLE h = OpenDisk(disk, GENERIC_READ | GENERIC_WRITE);
    if (h == INVALID_HANDLE_VALUE) { err = L"Cannot open the disk (run as administrator): " + ErrText(GetLastError()); return false; }
    std::vector<BYTE> buf;
    if (!ReadLayout(h, buf)) { err = L"Cannot read the partition table: " + ErrText(GetLastError()); CloseHandle(h); return false; }
    DRIVE_LAYOUT_INFORMATION_EX* L = (DRIVE_LAYOUT_INFORMATION_EX*)buf.data();
    if (L->PartitionStyle != PARTITION_STYLE_MBR) { err = L"Only MBR partitions can be marked active."; CloseHandle(h); return false; }
    std::vector<PARTITION_INFORMATION_EX> ents;
    LayoutEntries(L, ents);
    for (size_t i = 0; i < ents.size(); i++)
        ents[i].Mbr.BootIndicator = ((ULONGLONG)ents[i].StartingOffset.QuadPart == offset) ? TRUE : FALSE;
    bool ok = WriteLayout(h, L, ents, err);
    CloseHandle(h);
    return ok;
}
