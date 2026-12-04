// us-bee - disk backend (partitioning / formatting through the Windows disk APIs)
#ifndef USBEE_DISK_H
#define USBEE_DISK_H

#include <windows.h>
#include <string>
#include <vector>

struct PartInfo {
    int       index;          // index in the drive layout
    ULONGLONG offset, length;
    bool      gpt, extended, active, hasFs;
    BYTE      mbrType;
    std::wstring typeName, label, fs, volume;   // volume = \\?\Volume{GUID}\ (empty if not mounted)
    wchar_t   letter;         // 0 = no drive letter
    ULONGLONG freeBytes;
};

struct GapInfo { ULONGLONG offset, length; };

struct DiskInfo {
    int       number;
    std::wstring name;
    ULONGLONG size;
    int       style;          // 0 = RAW (not initialized), 1 = MBR, 2 = GPT
    bool      readOnly;
    ULONGLONG usableStart, usableEnd;
    std::vector<PartInfo> parts;
    std::vector<GapInfo>  gaps;
};

// progress of the running job: 0..100, or -1 when unknown
extern volatile LONG g_progress;

std::wstring FormatSize(ULONGLONG bytes);
std::wstring ErrText(DWORD e);

// Only USB-attached disks are ever listed. System disks can never be touched.
std::vector<DiskInfo> ListUsbDisks();

bool CleanDisk(int disk, bool zeroAll, std::wstring& err);
bool InitDisk(int disk, int style /*1 MBR, 2 GPT*/, std::wstring& err);
bool ConvertDisk(int disk, int style, std::wstring& err);          // clean + initialize
bool SetDiskReadOnly(int disk, bool ro, std::wstring& err);

// sizeBytes == 0 -> use the largest free area. fs: FAT32 / exFAT / NTFS / "" (leave unformatted)
bool CreatePart(int disk, ULONGLONG sizeBytes, const std::wstring& fs, const std::wstring& label,
                bool active, std::wstring& err);
bool DeletePart(int disk, ULONGLONG offset, std::wstring& err);
bool FormatPart(int disk, ULONGLONG offset, const std::wstring& fs, const std::wstring& label,
                bool quick, std::wstring& err);
bool SetLetterPart(int disk, ULONGLONG offset, wchar_t letter /*0 = remove letter*/, std::wstring& err);
bool SetLabelPart(int disk, ULONGLONG offset, const std::wstring& label, std::wstring& err);
bool SetActivePart(int disk, ULONGLONG offset, std::wstring& err);

#endif
