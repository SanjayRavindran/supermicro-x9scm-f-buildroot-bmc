#!/usr/bin/env python3
import os
import re
import socket
import struct
import sys
import time

ZIMAGE = sys.argv[1] if len(sys.argv) > 1 else os.path.expanduser("~/x9scm-f/build-buildroot-bmc/images/zImage-dtb")
MT_BIN = os.path.expanduser("~/x9scm-f/tools/bl_helpers/mt_ram.bin")
GO_BIN = os.path.expanduser("~/x9scm-f/tools/bl_helpers/go_linux.bin")

s = socket.create_connection(("127.0.0.1", 4500), timeout=5)
s.settimeout(0.5)


def drain(w=0.15):
    end = time.time() + w
    while time.time() < end:
        try:
            if not s.recv(4096):
                break
        except socket.timeout:
            pass


def send_wait_regex(data, pat, timeout=5.0):
    drain(0.03)
    s.sendall(data)
    acc = b""
    end = time.time() + timeout
    rx = re.compile(pat)
    while time.time() < end:
        try:
            d = s.recv(4096)
            if d:
                acc += d
                if rx.search(acc):
                    return acc
        except socket.timeout:
            pass
    raise TimeoutError(f"Expected {pat!r}, got tail {acc[-200:]!r}")


drain(0.2)
send_wait_regex(b"\r", rb"bootloader > ", timeout=4.0)
print("Verified bootloader > prompt OK")

EW_PAT = rb"\[[0-9A-Fa-f]+\]\s+[0-9A-Fa-f]{8}$"


def write_words(addr, words):
    send_wait_regex(f"E -w 0x{addr:08x}\r".encode(), EW_PAT, timeout=3.0)
    for w in words:
        send_wait_regex((b"\x08" * 8) + f"{w:08x}\r".encode(), EW_PAT, timeout=3.0)
    send_wait_regex(b"\x1b", rb"bootloader > ", timeout=3.0)


def to_words(b):
    while len(b) % 4:
        b += b"\x00"
    return [int.from_bytes(b[i : i + 4], "little") for i in range(0, len(b), 4)]


def verify_words(addr, expected_words, label):
    resp = send_wait_regex(
        f"D -w 0x{addr:08x}\r".encode(), rb"bootloader > ", timeout=5.0
    ).decode("latin1", "replace")
    parsed = {}
    for line in resp.splitlines():
        m = re.match(
            r"^\[([0-9A-Fa-f]+)\]\s+([0-9A-Fa-f]{8})\s+([0-9A-Fa-f]{8})\s+-\s+([0-9A-Fa-f]{8})\s+([0-9A-Fa-f]{8})",
            line.strip(),
        )
        if m:
            base = int(m.group(1), 16)
            for i in range(4):
                parsed[base + i * 4] = int(m.group(2 + i), 16)
    for i, exp in enumerate(expected_words):
        a = addr + i * 4
        got = parsed.get(a)
        if got != exp:
            raise RuntimeError(
                f"Mismatch at {label} 0x{a:08x}: expected {exp:08X}, got {got!r}"
            )
    print(f"Verified {label} ({len(expected_words)} words) OK")


mt_words = to_words(open(MT_BIN, "rb").read())
go_words = to_words(open(GO_BIN, "rb").read())
write_words(0x01420000, mt_words)
write_words(0x01420080, go_words)
write_words(0x0140de5c, [0x01420000])
write_words(0x0140de38, [0x01420080])
verify_words(0x01420000, mt_words, "mt_ram")
verify_words(0x01420080, go_words, "go_linux")
verify_words(0x0140de5c, [0x01420000], "hook MT")
verify_words(0x0140de38, [0x01420080], "hook G")


def tftp_send(host, port, filename_bytes, data):
    sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    sock.settimeout(3.0)
    wrq = struct.pack("!H", 2) + filename_bytes + b"\x00octet\x00"
    sock.sendto(wrq, (host, port))
    pkt, peer = sock.recvfrom(1024)
    op, blk = struct.unpack("!HH", pkt[:4])
    if op != 4 or blk != 0:
        raise RuntimeError(f"Unexpected TFTP WRQ response op={op} blk={blk}")
    offset = 0
    block_num = 1
    while True:
        chunk = data[offset : offset + 512]
        dpkt = struct.pack("!HH", 3, block_num & 0xFFFF) + chunk
        for attempt in range(5):
            sock.sendto(dpkt, peer)
            try:
                ack, _ = sock.recvfrom(1024)
                aop, ablk = struct.unpack("!HH", ack[:4])
                if aop == 4 and ablk == (block_num & 0xFFFF):
                    break
            except socket.timeout:
                if attempt == 4:
                    raise RuntimeError(f"TFTP timeout at block {block_num}")
        offset += len(chunk)
        if len(chunk) < 512:
            break
        block_num += 1
    sock.close()


zdata = open(ZIMAGE, "rb").read()
dtb_off = zdata.rfind(b"\xd0\x0d\xfe\xed")
print(f"Uploading zImage-dtb ({len(zdata)} B, dtb_off=0x{dtb_off:x}) via TFTP...")
drain(0.05)
s.sendall(b"MT\r")
time.sleep(0.5)
tftp_send("192.168.1.12", 69, b"zImage-dtb", zdata)

acc_mt = b""
end_mt = time.time() + 10.0
while time.time() < end_mt:
    try:
        d = s.recv(4096)
        if d:
            acc_mt += d
            if b"bootloader >" in acc_mt:
                break
    except socket.timeout:
        pass
print(
    "MT done:",
    [
        l
        for l in acc_mt.decode("latin1", "replace").splitlines()
        if "Download" in l or "size" in l
    ],
)
assert f"size:{len(zdata)}".encode() in acc_mt

verify_words(0x04000000, to_words(zdata[:0x30]), "zImage@0x04000000")
resp_dtb = send_wait_regex(
    f"D -w 0x{(0x04000000 + dtb_off) & ~0xf:08x}\r".encode(),
    rb"bootloader > ",
    timeout=5.0,
).decode("latin1", "replace")
assert "EDFE0DD0" in resp_dtb
print("DTB EDFE0DD0 verified OK!")

print("Booting Phase 2 new-bmc via G...")
drain(0.05)
s.sendall(b"G\r")
boot_acc = b""
s.settimeout(1.0)
end_b = time.time() + 30.0
got_login = False
while time.time() < end_b:
    try:
        d = s.recv(4096)
        if d:
            boot_acc += d
            if b"buildroot-bmc login:" in boot_acc:
                got_login = True
                break
    except socket.timeout:
        pass
s.close()
print("--- PHASE 2 BOOT TAIL ---")
print(boot_acc.decode("latin1", "replace")[-3500:])
if not got_login:
    raise SystemExit("DID NOT REACH buildroot-bmc login: within 30s")
print("PHASE2_RAMBOOT_LOGIN_OK")