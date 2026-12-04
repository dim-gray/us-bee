# us-bee

**us-bee** is a USB partition and format tool for Windows with a clean, Rufus-style single-window UI. It does the everyday
things `diskpart` does, without typing commands.

## Features

- Lists **USB disks only** - your system disk is never shown, so it can't be touched by mistake
- Partition list with label, file system, drive letter, size and free space
- **Create** partitions with a custom size, label and file system (FAT32 / exFAT / NTFS / unformatted)
- **Delete** partitions
- **Format** (quick or full) with a custom label
- Change **drive letter** / **label**, mark a partition **active** (MBR)
- **Clean**, **Wipe** (zero every sector), **Initialize** and **Convert** between **MBR** and **GPT**
- Set / clear the disk **read-only** attribute
- Every destructive action shows a warning first, with Cancel as the default button

## Download

Grab `us-bee.exe` from the [Releases](../../releases) page. It is a single 32-bit executable (Windows 7 or newer,
runs on 32 and 64-bit Windows). It asks for administrator rights because it writes to disks directly.

## Build

Needs a 32-bit MinGW toolchain.

```
# Linux (cross compile)
sudo apt install g++-mingw-w64-i686 make
make

# Windows (32-bit MinGW / TDM-GCC)
mingw32-make
```

Pushing a tag such as `v1.0.0` builds the exe on GitHub Actions and attaches it to the release:

```
git tag v1.0.0
git push origin v1.0.0
```

## Notes

- Windows' own formatter refuses FAT32 above 32 GB, so us-bee ships **its own FAT32 formatter** for partitions of 33 GB and up (verified against `fsck.fat`, up to about 2 TB).
- MBR disks hold 4 primary partitions and up to 2 TB; use GPT beyond that.
- Everything here **permanently destroys data**. Double-check the drive before you confirm.
- Not implemented (yet): extend / shrink partitions, logical partitions in an extended partition.

## License

[MIT](LICENSE)
