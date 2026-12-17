#!/usr/bin/env python3
"""
mk_wpcm_flash.py - Package clean buildroot-bmc cold-bootable 16 MiB SPI image
and 0x180000 MTD firmware payload for Supermicro X9SCM-F (Nuvoton WPCM450).

Preserves factory bootloader + BOOT INFO (0x000000..0x03ffff) and live factory
NVRAM (0x040000..0x17ffff) from the verified 16 MiB flash backup while placing
a clean 64-byte ARMv5TE trampoline + zImage-dtb + Winbond WPCM450 Boot Loader
v1.0.14 tfooter at 0x180000.
"""
import argparse
import hashlib
import os
import struct

FLASH_SIZE = 16 * 1024 * 1024
BOOTLOADER_END = 0x040000
NVRAM_START = 0x040000
NVRAM_END = 0x180000
FW_START = 0x180000
FW_MAX_SIZE = 0xA80000  # 10.5 MiB (0x180000..0xbfffff)
ERASE_BLK = 0x10000
WPCM_FLASH_BASE = 0x40000000
SDRAM_LOAD_ADDR = 0x04000000
FOOTER_SIG = 0xA0FFFF9F

# Image flags from WPCM450 Boot Loader v1.0.14:
#   bit 0 (0x01): Active (-a)
#   bit 1 (0x02): Copy to RAM (-c)
#   bit 2 (0x04): Executable (-x)
#   bit 3 (0x08): Filesystem (-f)
#   bit 4 (0x10): Compressed zip (-z)
IMG_TYPE_ACX = 0x07

# Exact 64-byte position-independent ARMv5TE pre-Linux trampoline:
# 1) Disable IRQ/FIQ (CPSR |= 0xc0)
# 2) Stop EMC0 & EMC1 DMA (0xb0002090 = 0, 0xb0003090 = 0)
# 3) Disable MMU & D-cache (CP15 c1 &= ~5)
# 4) Set r0=0, r1=0xffffffff, r2=0 and fall through into zImage-dtb at +0x40
GO_LINUX_64B = struct.pack(
    "<16I",
    0xE10F0000,  # mrs r0, cpsr
    0xE38000C0,  # orr r0, r0, #0xc0
    0xE121F000,  # msr cpsr_c, r0
    0xE3A01000,  # mov r1, #0
    0xE3A0020B,  # mov r0, #0xb0000000
    0xE2800A02,  # add r0, r0, #0x2000
    0xE5801090,  # str r1, [r0, #0x90] (EMC0 DMAC)
    0xE2800A01,  # add r0, r0, #0x1000
    0xE5801090,  # str r1, [r0, #0x90] (EMC1 DMAC)
    0xEE110F10,  # mrc p15, 0, r0, cr1, cr0, {0}
    0xE3C00005,  # bic r0, r0, #5
    0xEE010F10,  # mcr p15, 0, r0, cr1, cr0, {0}
    0xE3A00000,  # mov r0, #0
    0xE3E01000,  # mvn r1, #0
    0xE3A02000,  # mov r2, #0
    0xE1A00000,  # nop (falls through to zImage-dtb at +0x40)
)


def wpcm_csum(data: bytes) -> int:
    s = 0
    for i in range(0, len(data), 4):
        chunk = data[i : i + 4]
        if len(chunk) < 4:
            chunk = chunk + b"\x00" * (4 - len(chunk))
        w = struct.unpack("<I", chunk)[0]
        s += w
        while s > 0xFFFFFFFF:
            s = (s & 0xFFFFFFFF) + (s >> 32)
    return (~s) & 0xFFFFFFFF


def verify_stock_footers(stock: bytes) -> None:
    for off in (0x01FFC0, 0xA9FFC0, 0xDCFFC0):
        base, length = struct.unpack("<2I", stock[off + 0x10 : off + 0x18])
        ick, sig, _, fck = struct.unpack("<4I", stock[off + 0x30 : off + 0x40])
        if sig != FOOTER_SIG:
            raise ValueError(f"Stock footer @ 0x{off:06x} bad sig 0x{sig:08x}")
        if wpcm_csum(stock[off + 0x0C : off + 0x3C]) != fck:
            raise ValueError(f"Stock footer @ 0x{off:06x} footer checksum mismatch")
        f_off = base - WPCM_FLASH_BASE
        if wpcm_csum(stock[f_off : f_off + length]) != ick:
            raise ValueError(f"Stock footer @ 0x{off:06x} image checksum mismatch")


def build_footer(num: int, flash_off: int, img_bytes: bytes, name: str) -> bytes:
    name_b = name.encode("ascii")[:15].ljust(16, b"\x00")
    ick = wpcm_csum(img_bytes)
    body = (
        struct.pack(
            "<5I",
            num,
            WPCM_FLASH_BASE + flash_off,
            len(img_bytes),
            SDRAM_LOAD_ADDR,
            SDRAM_LOAD_ADDR,
        )
        + name_b
        + struct.pack("<3I", ick, FOOTER_SIG, IMG_TYPE_ACX)
    )
    assert len(body) == 48
    fck = wpcm_csum(body)
    return (b"\xff" * 12) + body + struct.pack("<I", fck)


def main() -> None:
    ap = argparse.ArgumentParser(description="Package buildroot-bmc WPCM450 SPI flash image")
    ap.add_argument("--stock", required=True, help="16 MiB stock/live BMC backup binary")
    ap.add_argument("--zimage", required=True, help="buildroot-bmc zImage-dtb binary")
    ap.add_argument("--out-full", required=True, help="Output 16 MiB full SPI image")
    ap.add_argument("--out-fw", required=True, help="Output 0x180000 firmware partition image")
    ap.add_argument("--name", default="buildroot-bmc", help="Bootloader image name (max 15 chars)")
    args = ap.parse_args()

    stock = open(args.stock, "rb").read()
    if len(stock) != FLASH_SIZE:
        raise SystemExit(f"Expected 16 MiB stock dump, got {len(stock)} bytes")
    verify_stock_footers(stock)

    zimg = open(args.zimage, "rb").read()
    if b"\xd0\x0d\xfe\xed" not in zimg:
        raise SystemExit("zImage-dtb does not contain appended DTB magic (0xd00dfeed)")

    payload = GO_LINUX_64B + zimg
    # Reserve last 80 bytes of an erase block (16B slack incl. ATENs_FW @ -13 + 64B tfooter)
    aligned_total = ((len(payload) + 80 + ERASE_BLK - 1) // ERASE_BLK) * ERASE_BLK
    if aligned_total > FW_MAX_SIZE:
        raise SystemExit(f"Firmware size {aligned_total} exceeds 0x{FW_MAX_SIZE:x} bytes")

    footer = build_footer(3, FW_START, payload, args.name)
    fw_part = bytearray(b"\xff" * aligned_total)
    fw_part[0 : len(payload)] = payload
    # Supermicro WPCM450 Boot Loader v1.0.14 scans footer_struct - 25 (footer_off - 13) for "ATENs_FW"
    fw_part[aligned_total - 64 - 13 : aligned_total - 64 - 5] = b"ATENs_FW"
    fw_part[aligned_total - 64 : aligned_total] = footer

    full = bytearray(b"\xff" * FLASH_SIZE)
    full[0:BOOTLOADER_END] = stock[0:BOOTLOADER_END]
    full[NVRAM_START:NVRAM_END] = stock[NVRAM_START:NVRAM_END]
    full[FW_START : FW_START + aligned_total] = fw_part

    os.makedirs(os.path.dirname(os.path.abspath(args.out_full)), exist_ok=True)
    os.makedirs(os.path.dirname(os.path.abspath(args.out_fw)), exist_ok=True)
    open(args.out_full, "wb").write(full)
    open(args.out_fw, "wb").write(fw_part)

    print(f"Verified stock bootloader/BOOT INFO/kernel/2ndfs checksums OK")
    print(f"zImage-dtb:   {len(zimg):,} B")
    print(f"Payload+trmp: {len(payload):,} B (checksum=0x{wpcm_csum(payload):08x})")
    print(f"Firmware blk: {aligned_total:,} B @ 0x{FW_START:06x}..0x{FW_START + aligned_total - 1:06x} (footer @ 0x{FW_START + aligned_total - 64:06x})")
    print(f"Free data blk:{FLASH_SIZE - (FW_START + aligned_total):,} B cleanly 0xFF erased")
    print(f"OUT_FW:   {args.out_fw} sha256={hashlib.sha256(fw_part).hexdigest()}")
    print(f"OUT_FULL: {args.out_full} sha256={hashlib.sha256(full).hexdigest()}")


if __name__ == "__main__":
    main()
