#!/usr/bin/env python3
"""Build a FAT32 SD card image for QEMU tests (no mtools needed).

Usage: python3 make_sdimg.py OUTFILE file1 [file2 ...]
File names must be 8.3 (e.g. HELLO.TXT). Creates a 32MB image with
one FAT32 partition, matching what a PC formatter would produce.
"""
import struct
import sys

SECTOR = 512
TOTAL_SECTORS = 65536            # 32 MB
PART_LBA = 2048
PART_SECTORS = TOTAL_SECTORS - PART_LBA
RESERVED = 32
NFATS = 1
SPC = 1                          # sectors per cluster
FATSZ = 496                      # sectors per FAT
DATA_START = PART_LBA + RESERVED + NFATS * FATSZ
ROOT_CLUSTER = 2


def to83(name):
    if "." in name:
        base, ext = name.split(".", 1)
    else:
        base, ext = name, ""
    return (base.upper().ljust(8) + ext.upper().ljust(3)).encode()


def main():
    out = sys.argv[1]
    files = []
    for path in sys.argv[2:]:
        name = path.split("/")[-1]
        with open(path, "rb") as f:
            files.append((name, f.read()))

    img = bytearray(TOTAL_SECTORS * SECTOR)

    # --- MBR ---
    img[0x1FE] = 0x55
    img[0x1FF] = 0xAA
    pe = 0x1BE
    img[pe + 4] = 0x0C                                  # FAT32 LBA
    struct.pack_into("<I", img, pe + 8, PART_LBA)
    struct.pack_into("<I", img, pe + 12, PART_SECTORS)

    # --- BPB (boot sector of the partition) ---
    b = PART_LBA * SECTOR
    img[b:b + 3] = b"\xEB\x58\x90"
    img[b + 3:b + 11] = b"MSWIN4.1"
    struct.pack_into("<H", img, b + 11, SECTOR)         # bytes/sector
    img[b + 13] = SPC
    struct.pack_into("<H", img, b + 14, RESERVED)
    img[b + 16] = NFATS
    img[b + 21] = 0xF8                                  # media
    struct.pack_into("<I", img, b + 32, PART_SECTORS)   # total sectors 32
    struct.pack_into("<I", img, b + 36, FATSZ)
    struct.pack_into("<I", img, b + 44, ROOT_CLUSTER)
    img[b + 510] = 0x55
    img[b + 511] = 0xAA

    # --- FAT ---
    fat_off = (PART_LBA + RESERVED) * SECTOR
    n_clusters = PART_SECTORS - RESERVED - NFATS * FATSZ
    fat = [0] * (FATSZ * SECTOR // 4)
    fat[0] = 0x0FFFFFF8
    fat[1] = 0xFFFFFFFF

    def cluster_off(cl):
        return (DATA_START + (cl - 2) * SPC) * SECTOR

    # root directory occupies cluster 2
    fat[ROOT_CLUSTER] = 0x0FFFFFFF
    next_cl = 3

    for i, (name, data) in enumerate(files):
        ncl = max(1, (len(data) + SECTOR - 1) // SECTOR)
        first = next_cl
        for k in range(ncl):
            fat[next_cl] = 0x0FFFFFFF if k == ncl - 1 else next_cl + 1
            off = cluster_off(next_cl)
            chunk = data[k * SECTOR:(k + 1) * SECTOR]
            img[off:off + len(chunk)] = chunk
            next_cl += 1
        # directory entry in the root cluster
        de = cluster_off(ROOT_CLUSTER) + i * 32
        img[de:de + 11] = to83(name)
        img[de + 11] = 0x20                             # archive
        struct.pack_into("<H", img, de + 20, (first >> 16) & 0xFFFF)
        struct.pack_into("<H", img, de + 26, first & 0xFFFF)
        struct.pack_into("<I", img, de + 28, len(data))

    for i, v in enumerate(fat):
        struct.pack_into("<I", img, fat_off + i * 4, v)
    assert next_cl < n_clusters, "image full"

    with open(out, "wb") as f:
        f.write(img)
    print(f"wrote {out}: {len(files)} files")


if __name__ == "__main__":
    main()
