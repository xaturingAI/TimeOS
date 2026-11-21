#!/usr/bin/env python3
# PROJECT:  TimeOS
# LICENSE:  GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
# PURPOSE:  Make the 16 MiB raw test disk for tests/disks/run.sh: an MBR
#           (layout from the MBR format: 4 entries of 16 bytes at 446,
#           0x55AA at 510) with two unformatted partitions, type 0x83:
#             sda1: sectors 2048..10239   (4 MiB)
#             sda2: sectors 10240..32767  (11 MiB), "TIMEOS-DISK-MARKER" at its start
# Usage: make_disk.py OUTPUT.img
import struct, sys

SECTORS = 32768
parts = [(2048, 8192), (10240, SECTORS - 10240)]
disk = bytearray(SECTORS * 512)
for i, (start, count) in enumerate(parts):
    # status, CHS first (unused: 0xFEFFFF), type, CHS last, LBA start, sectors
    entry = struct.pack('<B3sB3sII', 0, b'\xfe\xff\xff', 0x83, b'\xfe\xff\xff', start, count)
    disk[446 + 16 * i:462 + 16 * i] = entry
struct.pack_into('<I', disk, 440, 0x54494d45)     # disk signature
disk[510:512] = b'\x55\xaa'
marker = b'TIMEOS-DISK-MARKER'
disk[10240 * 512:10240 * 512 + len(marker)] = marker
disk[SECTORS * 512 - len(marker):] = marker        # the last bytes of the disk too
open(sys.argv[1], 'wb').write(disk)
