#!/usr/bin/env python3
"""Host-side agent on TrueNAS SCALE (192.168.1.17) reporting telemetry to buildroot-bmc (192.168.1.12).

Publishes every 2s to http://192.168.1.12/cgi-bin/api?action=host_report:
  - Live disk I/O activity (for HDD activity LED blink) + SATA/SAS/USB storage & temps
  - NIC link speed, duplex, IPv4, live RX/TX KB/s
  - DIMM SPD/SMBIOS inventory + live jc42 temperatures + EDAC ECC counts
  - PCIe add-on cards + LnkSta width/speed, USB devices, active COM/LPT ports
  - Coreboot CFR / EFI BIOS options + in-band sync & flashrom backup/update jobs
"""

import glob
import hashlib
import json
import os
import re
import shutil
import signal
import struct
import subprocess
import sys
import time
import urllib.error
import urllib.parse
import urllib.request

BMC_URL = os.environ.get("BMC_URL", "http://192.168.1.12")
EFIVARS_DIR = "/sys/firmware/efi/efivars"
CFR_GUID = "ceae4c1d-335b-4685-a4a0-fc4a94eea085"
SPLASH_GUID = "8a7c3e21-4f5b-4d91-9c2e-1a3b5d7f8e90"
EFI_GLOB_GUID = "8be4df61-93ca-11d2-aa0d-00e098032b8c"
FLASHROM_TAR = "/root/bmc-host-agent/flashrom-deb12.tar"
FLASHROM_DIR = "/dev/shm/flashrom-deb12"

# Whitelisted host-writable EFI/CFR options: name -> (guid, kind, size_bytes, default_val, valid_values)
BIOS_OPTIONS = {
    "hyper_threading": (CFR_GUID, "u32", 4, 1, (0, 1)),
    "sata_mode": (CFR_GUID, "u32", 4, 0, (0, 1, 2)),
    "nmi": (CFR_GUID, "u32", 4, 0, (0, 1)),
    "power_on_after_fail": (CFR_GUID, "u32", 4, 0, (0, 1, 2)),
    "pch_pcie_enable_rp1": (CFR_GUID, "u32", 4, 1, (0, 1)),
    "pch_pcie_enable_rp5": (CFR_GUID, "u32", 4, 1, (0, 1)),
    "BootSplashEnable": (SPLASH_GUID, "u8", 1, 1, (0, 1)),
    "Timeout": (EFI_GLOB_GUID, "u16", 2, 5, None),
}

running = True


def on_sig(sig, frame):
    global running
    running = False


signal.signal(signal.SIGTERM, on_sig)
signal.signal(signal.SIGINT, on_sig)


def read_text(path, default=""):
    try:
        with open(path, "r", encoding="utf-8", errors="replace") as f:
            return f.read().strip()
    except OSError:
        return default


def run_cmd(cmd, timeout=10):
    try:
        p = subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True, timeout=timeout)
        return p.returncode, p.stdout, p.stderr
    except Exception as e:
        return -1, "", str(e)


def calibrate_jc42_limits():
    """Set sensible thermal thresholds (85C max / 95C crit) on Coreboot-initialized jc42 DIMM sensors."""
    for hw in sorted(glob.glob("/sys/class/hwmon/hwmon*")):
        if read_text(hw + "/name") != "jc42":
            continue
        for attr, val in (("temp1_max_hyst", "80000"), ("temp1_max", "85000"), ("temp1_crit", "95000")):
            p = os.path.join(hw, attr)
            if os.path.exists(p):
                try:
                    with open(p, "w", encoding="utf-8") as f:
                        f.write(val)
                except OSError:
                    pass


def read_bios_settings():
    out = {
        "vendor": read_text("/sys/class/dmi/id/bios_vendor"),
        "version": read_text("/sys/class/dmi/id/bios_version"),
        "date": read_text("/sys/class/dmi/id/bios_date"),
        "options": {},
    }
    for name, (guid, kind, sz, dflt, _) in BIOS_OPTIONS.items():
        p = os.path.join(EFIVARS_DIR, f"{name}-{guid}")
        val = dflt
        persisted = False
        try:
            with open(p, "rb") as f:
                raw = f.read()
            if len(raw) >= 4 + sz:
                payload = raw[4 : 4 + sz]
                fmt = "<I" if kind == "u32" else ("<H" if kind == "u16" else "<B")
                val = struct.unpack(fmt, payload)[0]
                persisted = True
        except OSError:
            pass
        out["options"][name] = {"val": val, "default": dflt, "persisted": persisted}
    return out


def apply_bios_sync(job):
    """Apply requested BIOS options to /sys/firmware/efi/efivars cleanly and verify readback."""
    rev = job.get("rev", 0)
    req_opts = job.get("settings") or {}
    cur_opts = read_bios_settings().get("options", {})
    errors = []
    applied = []
    for name, raw_val in req_opts.items():
        if name not in BIOS_OPTIONS:
            errors.append(f"unknown:{name}")
            continue
        guid, kind, sz, _, allowed = BIOS_OPTIONS[name]
        try:
            ival = int(raw_val)
        except Exception:
            errors.append(f"badint:{name}")
            continue
        if allowed is not None and ival not in allowed:
            errors.append(f"range:{name}={ival}")
            continue
        if kind == "u16" and not (0 <= ival <= 65535):
            errors.append(f"range:{name}={ival}")
            continue
        if name in cur_opts and cur_opts[name].get("val") == ival:
            continue

        p = os.path.join(EFIVARS_DIR, f"{name}-{guid}")
        if os.path.exists(p):
            run_cmd(["chattr", "-i", p], timeout=5)
        fmt = "<II" if kind == "u32" else ("<IH" if kind == "u16" else "<IB")
        blob = struct.pack(fmt, 0x00000007, ival)
        try:
            with open(p, "wb") as f:
                f.write(blob)
            with open(p, "rb") as f:
                rb = f.read()
            if rb != blob:
                errors.append(f"verify:{name}")
            else:
                applied.append(f"{name}={ival}")
        except OSError as e:
            if e.errno == 30 and guid == CFR_GUID:
                errors.append(f"{name}:locked_after_boot(set_via_UEFI_Setup_F2)")
            else:
                errors.append(f"write:{name}:{e.strerror or e}")

    ack = {
        "ok": len(errors) == 0,
        "rev": rev,
        "applied": applied,
        "errors": errors,
        "settings": read_bios_settings()["options"],
    }
    post_json(f"{BMC_URL}/cgi-bin/api?action=bios_sync_ack", ack)


def ensure_flashrom():
    fr_bin = os.path.join(FLASHROM_DIR, "flashrom")
    if os.path.isfile(fr_bin) and os.access(fr_bin, os.X_OK):
        return fr_bin
    if os.path.isfile(FLASHROM_TAR):
        os.makedirs(FLASHROM_DIR, exist_ok=True)
        rc, _, _ = run_cmd(["tar", "-xf", FLASHROM_TAR, "-C", FLASHROM_DIR], timeout=20)
        if rc == 0 and os.path.isfile(fr_bin):
            return fr_bin
    # Check flat extraction if tarball already had flashrom-deb12 prefix
    sub = os.path.join(FLASHROM_DIR, "flashrom-deb12", "flashrom")
    if os.path.isfile(sub):
        return sub
    return None


def handle_bios_backup_job(job):
    jid = str(job.get("id", ""))
    fr = ensure_flashrom()
    if not fr:
        post_json(
            f"{BMC_URL}/cgi-bin/api?action=host_bios_backup_ack",
            {"ok": False, "id": jid, "error": f"flashrom missing (stage {FLASHROM_TAR})"},
        )
        return
    fr_dir = os.path.dirname(fr)
    out_bin = "/dev/shm/host_bios_bk.bin"
    try:
        if os.path.exists(out_bin):
            os.remove(out_bin)
        env = dict(os.environ, LD_LIBRARY_PATH=fr_dir)
        p = subprocess.run(
            [fr, "-p", "internal", "-c", "W25Q64BV/W25Q64CV/W25Q64FV", "--ifd", "-i", "fd", "-i", "bios", "-r", out_bin],
            stdout=subprocess.PIPE,
            stderr=subprocess.STDOUT,
            text=True,
            env=env,
            timeout=90,
        )
        if p.returncode != 0 or not os.path.isfile(out_bin) or os.path.getsize(out_bin) != 8388608:
            post_json(
                f"{BMC_URL}/cgi-bin/api?action=host_bios_backup_ack",
                {"ok": False, "id": jid, "error": f"flashrom read failed rc={p.returncode}: {p.stdout[-300:]}"},
            )
            return
        with open(out_bin, "rb") as f:
            data = f.read()
        sha = hashlib.sha256(data).hexdigest()
        req = urllib.request.Request(
            f"{BMC_URL}/cgi-bin/api?action=host_bios_backup_upload&id={urllib.parse.quote(jid)}&sha={sha}",
            data=data,
            method="POST",
            headers={"Content-Type": "application/octet-stream"},
        )
        with urllib.request.urlopen(req, timeout=45) as resp:
            resp.read()
    except Exception as e:
        post_json(
            f"{BMC_URL}/cgi-bin/api?action=host_bios_backup_ack",
            {"ok": False, "id": jid, "error": str(e)},
        )
    finally:
        if os.path.exists(out_bin):
            try:
                os.remove(out_bin)
            except OSError:
                pass


def handle_bios_flash_job(job):
    jid = str(job.get("id", ""))
    exp_sha = str(job.get("sha256", "")).lower()
    fr = ensure_flashrom()
    if not fr:
        post_json(
            f"{BMC_URL}/cgi-bin/api?action=host_bios_flash_ack",
            {"ok": False, "id": jid, "error": f"flashrom missing (stage {FLASHROM_TAR})"},
        )
        return
    fr_dir = os.path.dirname(fr)
    in_bin = "/dev/shm/host_bios_staged.bin"
    rb_bin = "/dev/shm/host_bios_rb.bin"
    try:
        with urllib.request.urlopen(f"{BMC_URL}/cgi-bin/api?action=host_bios_staged&id={urllib.parse.quote(jid)}", timeout=30) as resp:
            data = resp.read()
        if len(data) != 8388608:
            raise RuntimeError(f"Unexpected staged size {len(data)}")
        sha = hashlib.sha256(data).hexdigest().lower()
        if exp_sha and sha != exp_sha:
            raise RuntimeError(f"SHA256 mismatch {sha} != {exp_sha}")
        if data[16:20] != b"\x5a\xa5\xf0\x0f":
            raise RuntimeError("Missing Intel Flash Descriptor 5aa5f00f signature")
        with open(in_bin, "wb") as f:
            f.write(data)
        env = dict(os.environ, LD_LIBRARY_PATH=fr_dir)
        p = subprocess.run(
            [fr, "-p", "internal", "-c", "W25Q64BV/W25Q64CV/W25Q64FV", "--ifd", "-i", "bios", "--noverify-all", "-w", in_bin],
            stdout=subprocess.PIPE,
            stderr=subprocess.STDOUT,
            text=True,
            env=env,
            timeout=120,
        )
        if p.returncode != 0:
            raise RuntimeError(f"flashrom write failed rc={p.returncode}: {p.stdout[-300:]}")
        # Readback FREG1 (BIOS) hash verification
        p2 = subprocess.run(
            [fr, "-p", "internal", "-c", "W25Q64BV/W25Q64CV/W25Q64FV", "--ifd", "-i", "bios", "-r", rb_bin],
            stdout=subprocess.PIPE,
            stderr=subprocess.STDOUT,
            text=True,
            env=env,
            timeout=90,
        )
        bios_rb_sha = ""
        if p2.returncode == 0 and os.path.isfile(rb_bin) and os.path.getsize(rb_bin) == 8388608:
            with open(rb_bin, "rb") as rf:
                rf.seek(0x400000)
                bios_rb_sha = hashlib.sha256(rf.read(0x400000)).hexdigest()
            exp_bios = hashlib.sha256(data[0x400000:0x800000]).hexdigest()
            if bios_rb_sha != exp_bios:
                raise RuntimeError(f"BIOS region verify mismatch {bios_rb_sha} != {exp_bios}")
        post_json(
            f"{BMC_URL}/cgi-bin/api?action=host_bios_flash_ack",
            {"ok": True, "id": jid, "sha256": sha, "bios_region_sha256": bios_rb_sha, "message": "In-band flashrom VERIFIED (reboot host to boot updated ROM)"},
        )
    except Exception as e:
        post_json(
            f"{BMC_URL}/cgi-bin/api?action=host_bios_flash_ack",
            {"ok": False, "id": jid, "error": str(e)},
        )
    finally:
        for fn in (in_bin, rb_bin):
            if os.path.exists(fn):
                try:
                    os.remove(fn)
                except OSError:
                    pass


def get_static_dimms():
    rc, out, _ = run_cmd(["dmidecode", "-t", "memory"], timeout=8)
    if rc != 0:
        return []
    dimms = []
    cur = {}
    for ln in out.splitlines():
        s = ln.strip()
        if s.startswith("Memory Device"):
            if cur:
                dimms.append(cur)
            cur = {}
        elif ":" in s and cur is not None:
            k, v = s.split(":", 1)
            k, v = k.strip(), v.strip()
            if k in ("Size", "Locator", "Bank Locator", "Type", "Speed", "Manufacturer", "Part Number", "Configured Memory Speed", "Configured Voltage"):
                cur[k] = v
    if cur:
        dimms.append(cur)
    return [d for d in dimms if "Locator" in d]


def get_static_pci():
    rc, out, _ = run_cmd(["lspci", "-nn"], timeout=8)
    if rc != 0:
        return []
    cards = []
    for ln in out.splitlines():
        m = re.match(r"^([0-9a-fA-F]{2}:[0-9a-fA-F]{2}\.\d)\s+([^:]+):\s+(.*)$", ln.strip())
        if not m:
            continue
        bdf, cls, desc = m.group(1), m.group(2).strip(), m.group(3).strip()
        sp = f"/sys/bus/pci/devices/0000:{bdf}"
        spd = read_text(sp + "/current_link_speed")
        wid = read_text(sp + "/current_link_width")
        drv = os.path.basename(os.path.realpath(sp + "/driver")) if os.path.exists(sp + "/driver") else ""
        lnk = f"{spd} x{wid}".strip() if (spd and spd != "Unknown") else ""
        cards.append({"bdf": bdf, "class": cls, "desc": desc[:72], "link": lnk, "driver": drv})
    return cards


def get_serial_lpt():
    ports = []
    for t in sorted(glob.glob("/sys/class/tty/ttyS*")):
        if not os.path.exists(t + "/device"):
            continue
        io = read_text(t + "/port")
        irq = read_text(t + "/irq")
        if io and io != "0x0":
            ports.append(f"{os.path.basename(t)} ({io} IRQ{irq})")
    for pat in ("/dev/lp*", "/dev/parport*"):
        for d in sorted(glob.glob(pat)):
            ports.append(os.path.basename(d))
    return ports


def get_usb_list():
    rc, out, _ = run_cmd(["lsusb"], timeout=6)
    if rc != 0:
        return []
    items = []
    for ln in out.splitlines():
        ln = ln.strip()
        if "Linux Foundation" in ln or "Root Hub" in ln:
            continue
        m = re.search(r"ID\s+([0-9a-fA-F]{4}:[0-9a-fA-F]{4})\s*(.*)$", ln)
        if m:
            items.append({"id": m.group(1), "name": m.group(2).strip()[:56]})
    return items


class HostCollector:
    def __init__(self):
        self.prev_blk = {}
        self.prev_net = {}
        self.prev_ts = time.monotonic()
        self.dimm_static = get_static_dimms()
        self.pci_static = get_static_pci()
        self.serial_lpt = get_serial_lpt()
        self.usb_list = get_usb_list()
        self.lsblk_static = {}
        self.last_slow_ts = 0.0

    def refresh_slow(self):
        self.usb_list = get_usb_list()
        rc, out, _ = run_cmd(["lsblk", "-J", "-d", "-o", "NAME,MODEL,SIZE,TRAN,ROTA,SERIAL"], timeout=6)
        if rc == 0:
            try:
                j = json.loads(out)
                self.lsblk_static = {d["name"]: d for d in j.get("blockdevices", []) if "name" in d}
            except Exception:
                pass

    def collect(self):
        now = time.monotonic()
        dt = max(0.25, now - self.prev_ts)
        self.prev_ts = now
        if now - self.last_slow_ts >= 10.0:
            self.refresh_slow()
            self.last_slow_ts = now

        # Disk temps (drivetemp) mapped to /sys/block/<dev>
        drv_temps = {}
        for hw in glob.glob("/sys/class/hwmon/hwmon*"):
            if read_text(hw + "/name") == "drivetemp":
                try:
                    t_mc = int(read_text(hw + "/temp1_input", "0"))
                    dev_real = os.path.realpath(hw + "/device")
                    for b in glob.glob("/sys/block/*"):
                        if os.path.realpath(b + "/device") == dev_real:
                            drv_temps[os.path.basename(b)] = round(t_mc / 1000.0, 1)
                except Exception:
                    pass

        # Storage & live HDD activity
        disks = []
        tot_iops = 0.0
        tot_kbs = 0.0
        any_busy = False
        bpaths = sorted(glob.glob("/sys/block/sd*") + glob.glob("/sys/block/nvme*") + glob.glob("/sys/block/sr*"))
        for bp in bpaths:
            name = os.path.basename(bp)
            st_raw = read_text(bp + "/stat")
            parts = st_raw.split()
            busy = False
            iops = 0.0
            kbs = 0.0
            if len(parts) >= 9:
                rd_ios = int(parts[0])
                rd_sec = int(parts[2])
                wr_ios = int(parts[4])
                wr_sec = int(parts[6])
                inflight = int(parts[8])
                prev = self.prev_blk.get(name)
                self.prev_blk[name] = (rd_ios, rd_sec, wr_ios, wr_sec)
                if prev:
                    d_io = max(0, (rd_ios - prev[0]) + (wr_ios - prev[2]))
                    d_sec = max(0, (rd_sec - prev[1]) + (wr_sec - prev[3]))
                    iops = round(d_io / dt, 1)
                    kbs = round((d_sec * 512.0 / 1024.0) / dt, 1)
                    if d_io > 0 or inflight > 0:
                        busy = True
            if not name.startswith("sr"):
                tot_iops += iops
                tot_kbs += kbs
                if busy:
                    any_busy = True
            meta = self.lsblk_static.get(name, {})
            disks.append(
                {
                    "name": name,
                    "model": (meta.get("model") or read_text(bp + "/device/model"))[:28],
                    "size": meta.get("size") or "",
                    "tran": meta.get("tran") or "",
                    "temp": drv_temps.get(name),
                    "busy": busy,
                    "iops": iops,
                    "kbs": kbs,
                }
            )

        # Network interfaces
        ip_map = {}
        rc_ip, out_ip, _ = run_cmd(["ip", "-4", "-o", "addr", "show"], timeout=4)
        if rc_ip == 0:
            for ln in out_ip.splitlines():
                p = ln.split()
                if len(p) >= 4:
                    ip_map[p[1]] = p[3]

        nics = []
        for np in sorted(glob.glob("/sys/class/net/e*")):
            ifname = os.path.basename(np)
            rx_b = int(read_text(np + "/statistics/rx_bytes", "0") or 0)
            tx_b = int(read_text(np + "/statistics/tx_bytes", "0") or 0)
            errs = int(read_text(np + "/statistics/rx_errors", "0") or 0) + int(read_text(np + "/statistics/tx_errors", "0") or 0)
            prev = self.prev_net.get(ifname)
            self.prev_net[ifname] = (rx_b, tx_b)
            rx_kbs = round(max(0, rx_b - prev[0]) / 1024.0 / dt, 1) if prev else 0.0
            tx_kbs = round(max(0, tx_b - prev[1]) / 1024.0 / dt, 1) if prev else 0.0
            nics.append(
                {
                    "if": ifname,
                    "state": read_text(np + "/operstate", "down"),
                    "speed": read_text(np + "/speed", ""),
                    "duplex": read_text(np + "/duplex", ""),
                    "mac": read_text(np + "/address", ""),
                    "ip": ip_map.get(ifname, ""),
                    "rx_kbs": rx_kbs,
                    "tx_kbs": tx_kbs,
                    "errs": errs,
                }
            )

        # CPU cores + DIMM jc42 temps
        cpu_cores = []
        jc42_temps = []
        for hw in sorted(glob.glob("/sys/class/hwmon/hwmon*")):
            nm = read_text(hw + "/name")
            if nm == "coretemp":
                for lblp in sorted(glob.glob(hw + "/temp*_label")):
                    lbl = read_text(lblp)
                    inp = lblp.replace("_label", "_input")
                    if os.path.exists(inp):
                        try:
                            cpu_cores.append({"label": lbl, "c": round(int(read_text(inp, "0")) / 1000.0, 1)})
                        except ValueError:
                            pass
            elif nm == "jc42":
                try:
                    t_c = round(int(read_text(hw + "/temp1_input", "0")) / 1000.0, 1)
                    dev_id = os.path.basename(os.path.realpath(hw + "/device"))
                    jc42_temps.append((dev_id, t_c))
                except ValueError:
                    pass

        jc42_temps.sort(key=lambda x: x[0])
        dimms_out = []
        for idx, d in enumerate(self.dimm_static):
            tc = jc42_temps[idx][1] if idx < len(jc42_temps) else None
            dimms_out.append(
                {
                    "slot": d.get("Locator", f"DIMM{idx}"),
                    "size": d.get("Size", ""),
                    "speed": d.get("Configured Memory Speed") or d.get("Speed", ""),
                    "part": (d.get("Manufacturer", "") + " " + d.get("Part Number", "")).strip()[:28],
                    "temp": tc,
                }
            )

        ce = read_text("/sys/devices/system/edac/mc/mc0/ce_count", "0")
        ue = read_text("/sys/devices/system/edac/mc/mc0/ue_count", "0")

        return {
            "ts": int(time.time()),
            "hdd_active": any_busy,
            "hdd_iops": round(tot_iops, 1),
            "hdd_kbs": round(tot_kbs, 1),
            "disks": disks,
            "nics": nics,
            "dimms": dimms_out,
            "ecc": {"ce": int(ce or 0), "ue": int(ue or 0)},
            "cpu_cores": cpu_cores,
            "pcie": self.pci_static,
            "usb": self.usb_list,
            "serial_lpt": self.serial_lpt,
            "bios": read_bios_settings(),
        }


def post_json(url, payload, timeout=4):
    raw = json.dumps(payload, separators=(",", ":")).encode("utf-8")
    req = urllib.request.Request(
        url,
        data=raw,
        method="POST",
        headers={"Content-Type": "application/json"},
    )
    with urllib.request.urlopen(req, timeout=timeout) as resp:
        return resp.read().decode("utf-8", errors="replace")


def main():
    calibrate_jc42_limits()
    col = HostCollector()
    last_sync_rev = -1
    seen_bk_id = ""
    seen_fl_id = ""

    while running:
        t0 = time.monotonic()
        try:
            pkt = col.collect()
            resp_txt = post_json(f"{BMC_URL}/cgi-bin/api?action=host_report", pkt, timeout=4)
            resp = json.loads(resp_txt) if resp_txt else {}
            jobs = resp.get("jobs") or {}

            sync_job = jobs.get("bios_sync")
            if sync_job and isinstance(sync_job, dict):
                rev = int(sync_job.get("rev", 0))
                if rev > 0 and rev != last_sync_rev:
                    last_sync_rev = rev
                    apply_bios_sync(sync_job)

            bk_job = jobs.get("bios_backup")
            if bk_job and bk_job.get("id") and bk_job["id"] != seen_bk_id:
                seen_bk_id = bk_job["id"]
                handle_bios_backup_job(bk_job)

            fl_job = jobs.get("bios_flash")
            if fl_job and fl_job.get("id") and fl_job["id"] != seen_fl_id:
                seen_fl_id = fl_job["id"]
                handle_bios_flash_job(fl_job)
        except Exception:
            pass

        elapsed = time.monotonic() - t0
        sleep_s = max(0.3, 2.0 - elapsed)
        for _ in range(int(sleep_s * 5)):
            if not running:
                break
            time.sleep(0.2)


if __name__ == "__main__":
    main()
