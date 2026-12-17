# Supermicro X9SCM-F: Full Hardware & Software Architecture, Live KVM Status, and Gap Analysis

This document maps the verified end-to-end hardware and software connections across **buildroot-bmc (`WPCM450R`)**, the **Supermicro X9SCM-F motherboard**, **Coreboot (`supermicro/x9scm_f`) + EDK2 UEFI**, and **TrueNAS SCALE `25.10.8`**, along with the remaining open gaps.

- Live KVM Verification Capture: [kvm_truenas_verified_final.png](file:///c:/Users/Sanjay/Documents/AI%20Projects/x9scm-f/live-dumps/kvm_truenas_verified_final.png)
- Reserved Headers, `U142` & Stock `GPIO4` Audit: [docs/reserved_headers_and_ab_bios_guide.md](file:///c:/Users/Sanjay/Documents/AI%20Projects/x9scm-f/docs/reserved_headers_and_ab_bios_guide.md)

> [!NOTE]
> Unattended SPI cold boot (`Linux buildroot-bmc 6.9.0-rc1 #2`, `mtd3` `d7149b30...`) plus live-tested BMC RAM userspace and host S0 are verified end-to-end: direct BMC CPU `PECI` (`0012` + `x9scm-f.conf`), `1024x768` WebGL2 + RLE555 Web KVM with 3-thread non-blocking HID (`26.18 FPS` concurrent typing-while-streaming in RAM; HW VCD DIFF `0008` staged in `zImage-dtb` `b1b3686d...`), H×V resizable video + accurate poll/draw FPS counter, WebSocket SOL (`bmc-sold :2201` ↔ `ser2net :2200`), USB HID (`0557:2221`), HTTP Range `/dev/nbd0` live Web ISO streaming + RO NFS/SMB shares, auto-started `bmc-host-agent.service`, full 18-SDR + FRU + Power Restore Policy `bmc-ipmid` (`-12V` `-12.10 V`, zero alarms), Web `BMC Settings` (`bmc-net`/`bmc-intrusion`/`bmc-fru`/`bmc-config`), and staged Coreboot WoL + Perf + minimal ME ROM (`2a2a1fc1...`).

---

## 1. System-Wide Control, BMC, Firmware, and Motherboard Mapping

```mermaid
flowchart TB
    subgraph BMC ["Nuvoton WPCM450R BMC (192.168.1.12) - ARM926EJ-S 180MHz / 128MiB DDR2"]
        direction TB
        BOOT["16MiB SPI CS0 MX25L12805D: mtd1 bootloader, mtd2 /nv, mtd3 buildroot-bmc (0x180000), mtd4 /var/lib/new-bmc (JFFS2 RW)"]
        KERNEL["Linux 6.9.0-rc1 #5: 8MiB CMA 0x06800000, 4MiB VCD FB 0x06900000, NFS/CIFS RO /mnt/iso"]
        DAEMONS["Daemons: httpd :80, cgi-bin/api, bmc-kvmd :5901, ser2net :2200, bmc-ipmid (:623 + /dev/ipmi-kcs1)"]
        GPIOS["GPIO Controller: gpio0.1/7/11/12/13/14, gpio1.4/6/7, gpio4.0, gpio5.1/3"]
        I2CBUSES["I2C Masters: i2c-2 (NCT6776F), i2c-4 (b8006400), i2c-5 (b8006500)"]
        ADCBLOCK["npcm_adc: ch0..ch7 raw rail/board ADCs"]
        FIUMUX["FIU CS3 + MFSEL1 bit5 SCS3SEL + GPIO4.0 bios-spi-mux-bmc-en-n"]
        KCSBPC["LPC KCS kcs1 (hwirq 9) + polling-only BPC Port 0x80 (0x46=0x00)"]
        USBGAD["USB 2.0 Device Gadget: 0557:2221 (hidg0 KBD, hidg1 Mouse, sr0 RO NFS/SMB ISO)"]
        VCDHW["VCD / GFXI Engine: /dev/vcd0 + /dev/gfx0"]
        UARTS["BMC UARTs: ttyS0 / COM1 Debug + SOL bridge (ser2net :2200)"]
    end

    subgraph MB ["Supermicro X9SCM-F Board Glue & Shared Buses"]
        direction TB
        SPIMUX["Host SPI Mux Path (Not Wired to FIU CS3 on X9SCM-F PCB)"]
        BIOSSPI["Host BIOS SPI Flash: Winbond W25Q64BV/CV/FV (8MiB: IFD + ME + GbE + Coreboot + EDK2)"]
        SIOHWM["Nuvoton NCT6776F Super I/O + HWM (I2C 0x2d / LPC 0x2e, HWM 0x0a30, GPIO 0x0a80)"]
        PWRCTL["Power & Panel Signals: PWRBTN gpio0.12, PWRGD gpio0.11, RSTBTN gpio0.1, RSTIN gpio0.13, NMI gpio1.6, OVT gpio0.7, UID/HB/OVT LEDs"]
        VGABUS["Internal Matrox MGA Video Path -> WPCM450 VCD + Rear DB15 VGA"]
    end

    subgraph HOST ["Host Domain: Xeon E3-1200 v2 + C204 PCH (Coreboot supermicro/x9scm_f + TrueNAS 25.10.8)"]
        direction TB
        CB["Coreboot Phase B + EDK2 UEFI: GEN1..4 LPC, KCS 0xca2 (IPI0001:00), BIOS_CNTL=0x09, COM1+COM3 SOL, iPXE"]
        TN["TrueNAS SCALE 25.10.8 (192.168.1.17): /dev/ipmi0, mgag200.ko, e1000e, i2c_i801, coretemp, ahci, usbhid"]
    end

    BOOT --> KERNEL --> DAEMONS
    DAEMONS --> GPIOS
    DAEMONS --> I2CBUSES
    DAEMONS --> ADCBLOCK
    DAEMONS --> FIUMUX
    DAEMONS --> KCSBPC
    DAEMONS --> USBGAD
    DAEMONS --> VCDHW
    DAEMONS --> UARTS

    GPIOS <--> PWRCTL <--> CB
    I2CBUSES -->|"i2c-2 @ 0x2d (when gpio5.1=1)"| SIOHWM
    I2CBUSES -->|"i2c-5 @ 0x16 (unpopulated on X9SCM-F)"| CB
    KCSBPC <-->|"LPC GEN3 0x0ca2/0x0ca3 (/dev/ipmi-kcs1 <-> /dev/ipmi0)"| TN
    FIUMUX -.->|"FIU CS3 / GPIO4.0 not wired on X9SCM-F PCB (cs3=00 00 00)"| SPIMUX <--> BIOSSPI <-->|"BIOS_CNTL=0x09 internal flashrom"| CB
    USBGAD <-->|"USB Port 2-1.1 via EHCI #2 (00:1a.0)"| TN
    VGABUS <--> VCDHW
    CB --> VGABUS
    CB --> TN
    SIOHWM <-->|"LPC 0x2e / GEN1 0x0a00"| CB
    UARTS <-->|"LPC GEN2 0x164e / GEN4 0x03e8 COM3 SOL + NCT6776 COM1 0x3f8"| CB
```

---

## 2. Host CPU, C204 PCH, PCIe Slots, Storage, USB, LPC, and Sensors

```mermaid
flowchart LR
    CPU["Xeon E3-1200 v2 (00:00.0) - coretemp-isa-0000 (+33..+37 C)"]
    DRAM["32 GiB ECC DDR3 (ie31200_edac) + 4x SPD (0x50..0x53) + 4x jc42 (0x18..0x1b)"]

    subgraph CPUPCIE ["CPU Root Ports"]
        PEG10["00:01.0 PEG10 - Slot 7 PCIe 3.0 x8 (Empty)"]
        PEG11["00:01.1 PEG11 - Slot 6 PCIe 3.0 x8 (Empty)"]
        PEG60["00:06.0 PEG60 - Slot 5 PCIe 2.0 x4 in x8 (Empty)"]
        IGD["00:02.0 IGD (Disabled in devicetree.cb)"]
    end

    subgraph PCH ["Intel C204 PCH (Cougar Point)"]
        GBE0["00:19.0 Intel 82579LM GbE (8086:1502) -> eno0 (IFD GbE)"]
        EHCI2["00:1a.0 EHCI #2 -> Hub 2-1 -> Port 2-1.1 USB 0557:2221"]
        RP1["C204 RP1 - Slot 4 x4 in x8 (Empty)"]
        RP5["00:1c.0 C204 RP5 -> 04:00.0 Intel 82574L (8086:10d3) -> eno1"]
        EHCI1["00:1d.0 EHCI #1 -> Hub 1-1"]
        PCI32["00:1e.0 82801 PCI32 Bridge (SERR+) -> 05:03.0 Matrox G200eW (102b:0532)"]
        LPC["00:1f.0 C204 LPC Bridge (8086:1c54)"]
        AHCI["00:1f.2 6-Port SATA AHCI (8086:1c02) -> sda Samsung 870 EVO 250GB (drivetemp)"]
        SMBUS["00:1f.3 C204 SMBus I/O 0x0400 (i2c_i801)"]
    end

    subgraph LPCEPS ["LPC Decodes & Devices"]
        NCT["NCT6776F @ 0x2e (GEN1 0x0a00): COM1 0x3f8, COM2 0x2f8, PS/2 0x60/0x64, HWM 0x0a30, GPIO 0x0a80"]
        WSIO["WPCM450 SIO @ 0x164e (GEN2 0x1600): COM3 SOL 0x03e8 IRQ10 -> ttyS2 (GEN4 0x03e0)"]
        KCS["KCS 0x0ca2/0x0ca3 (GEN3 / ca2.0 on) -> IPI0001:00 /dev/ipmi0"]
        WSPI["Winbond W25Q64 8MiB SPI (BIOS_CNTL=0x09 Unlocked)"]
    end

    CPU --- DRAM
    CPU --> PEG10
    CPU --> PEG11
    CPU --> PEG60
    CPU --- IGD
    CPU ===|"DMI"| PCH

    SMBUS --> DRAM
    LPC --> NCT
    LPC --> WSIO
    LPC --- KCS
    LPC --> WSPI
    PCI32 -->|"ef000000 16M VRAM + ee800000 MMIO + 000c0000 VBIOS"| MGAOUT["mgag200 fb0 -> DB15 VGA + BMC VCD"]
    EHCI2 -->|"If0 usb-storage sr0, If1 event0 KBD, If2 event1 Mouse"| BMCUSB["BMC USB Gadget (WPCM450)"]
```

---

## 3. End-to-End KVM Video, USB HID, Virtual Media, SOL & IPMI Dataflow

```mermaid
flowchart LR
    USER["Operator Browser: var/www/index.html + kvm.html"]
    WSUI["JS RFB 3.8 Client: Map(activeKeys) keyed by e.code, e.repeat filtered, canvas click focus"]
    HTTPD["BMC httpd :80 + cgi-bin/api (power, mux, sensors, NFS/SMB iso_share)"]
    KVMD["bmc-kvmd :5901 (RFB 3.8 + WebSocket): RGB555->RGB565 neutral (0xacaeac), hid_write_retry() + ENODEV reopen"]
    SER2NET["ser2net :2200 + BMC UART SOL"]
    IPMID["bmc-ipmid (:623 UDP RMCP + /dev/ipmi-kcs1)"]

    VCDDRV["wpcm450-vcd.c: /dev/vcd0 (VCD+0x14 = 0x00000403, VCD_MODE_COLOR_NORM=0x0)"]
    GADGET["USB Gadget 0557:2221: /dev/hidg0 (8B KBD) + /dev/hidg1 (4B Mouse) + sr0 (RO /mnt/iso NFS/SMB)"]
    HOSTVGA["Host mgag200 (05:03.0): framebuffer_driver_init blacklisted so VRAM BAR succeeds"]
    HOSTHID["Host EHCI #2 (2-1.1) -> usbhid -> /dev/input/event0 (KBD) + event1 (Mouse) -> tty1"]
    HOSTSOL["Host ttyS0 (COM1 0x3f8) / ttyS2 (COM3 0x03e8 IRQ10)"]
    HOSTIPMI["Host ipmi_si (IPI0001:00 0x0ca2) -> /dev/ipmi0"]

    USER <-->|"HTTP JSON / Static HTML"| HTTPD
    USER <--> WSUI
    WSUI <-->|"ws://192.168.1.12:5901 RFB Raw + KeyEvent/PointerEvent"| KVMD

    HOSTVGA -->|"1024x768 VRAM scanout"| VCDDRV -->|"DMA 4MiB FB 0x06900000"| KVMD -->|"Raw framebuffer updates"| WSUI
    KVMD -->|"8B HID reports + disconnect release"| GADGET -->|"USB Interrupt IN/OUT"| HOSTHID
    HTTPD -->|"bmc-iso RO NFS/CIFS mount"| GADGET
    HOSTSOL <-->|"LPC -> WPCM450 UART"| SER2NET
    IPMID <-->|"LPC KCS 0x0ca2/0x0ca3"| HOSTIPMI
```

---

## 4. Verified Hardware Reference Tables

### 4.1 WPCM450R BMC GPIO Mapping

| GPIO Pin | Logical Name | Direction | Observed Behavior / Purpose |
| :--- | :--- | :--- | :--- |
| `gpio0.1` | `host-reset-control-n` | Out (active-low) | Drives host system reset (active-low pulse for force reset) |
| `gpio0.7` | `OVT` | In | Over-temperature alert input |
| `gpio0.11` | `power-chassis-good` | In | `1` when host S0 power rails are good; `0` in S5 (`power: off`) |
| `gpio0.12` | `power-chassis-control-n` | Out (active-low) | Asserts motherboard `PWRBTN#` (pulse for soft power, hold for force-off) |
| `gpio0.13` | `host-reset-in` | In | Reset status sense (`1` in S5 off) |
| `gpio0.14` | `uid-button` | In | Chassis UID front-panel button input |
| `gpio1.4` | `led-heartbeat` | Out | BMC heartbeat LED |
| `gpio1.6` | `host-nmi-n` | Out (active-low) | Triggers host NMI |
| `gpio1.7` | `led-uid` | Out | Chassis UID LED (`0` = off) |
| `gpio4.0` | `stock-aten-spi-mux` | Out | Used exclusively by stock `libupdate.so` / `spiflash_bios.ko` (`0x40800000` LOW / `0x40c00000` HIGH) as the BIOS SPI mux pin; unused anywhere else in the stock ROM. Toggles electrically in `DIN`, while `U142 nOE#` PCB trace connection remains unverified (`FIU CS3` is not wired). |
| `gpio5.1` | `hwm-i2c-ready` | In | `1` when host rails power `NCT6776F` I2C bus; `0` in S5 (`power: off`) |
| `gpio5.3` | `led-overheat` | Out | Overheat LED (`0` = normal) |

### 4.2 Verified Sensor Inventory (BMC + Host)

| Domain | Driver / Device | Interface / Address | Telemetry Exposed (Verified Live Values) |
| :--- | :--- | :--- | :--- |
| **BMC** | `nct6776` | `i2c-2` @ `0x2d` (`gpio5.1=1` only) | `Vcore` (`0.80–1.19 V`), `+12V` (`12.19–12.24 V`), `AVCC` (`3.38–3.39 V`), `+3.3VCC` (`3.38 V`), `VDIMM` (`1.52–1.53 V`), `+5VCC` (`5.06–5.09 V`), `-12V` (`-12.10 V`), `3VSB` (`3.36 V`), `VBAT` (`3.14 V`), `System Temp` (`+35.5..+36.0 C`, `temp2_type=4`), `Peripheral Temp` (`+34.0..+35.0 C`), `FAN A` (`1530–1569 RPM`), `FAN 1` (`1442–1485 RPM`), `FAN 2/3/4` (`0 RPM`) |
| **BMC** | `npcm_adc` | On-die SoC ADC | `ch0..ch7` raw counts (`553 376 373 375 1023 372 376 63`) |
| **BMC / Host** | `bmc-ipmid` | `UDP :623` + `LPC KCS /dev/ipmi-kcs1` <-> `/dev/ipmi0` | `18` SDRs (`System Temp`, `Peripheral Temp`, `CPU Temp`, `FAN 1/2/3/4/A`, `Vcore`, `+12V`, `+3.3VCC`, `VDIMM`, `+5VCC`, `-12V`, `AVCC`, `3VSB`, `VBAT`, `Chassis Intru`), IPMI FRU Inventory (`Supermicro X9SCM-F`), `mc info`, `mc selftest`, `chassis power/policy`, zero alarms |
| **Host** | `coretemp-isa-0000` | CPU MSR (`S0`) | Package `+37.0 C`, Core 0..3 `+33.0..+37.0 C` |
| **Host** | `jc42` | `i2c_i801` `0x0400` @ `0x18..0x1b` | 4x ECC DDR3 DIMM temperatures (`+33.5..+34.5 C`), SPDs @ `0x50..0x53` |
| **Host** | `drivetemp-scsi-0-0` | `ahci` `sda` | Samsung SSD 870 EVO 250GB SMART temperature |

### 4.3 Host PCIe / LPC / USB / Flash Summary

| Component | Identifier / Address | Binding in TrueNAS `25.10.8` | Notes |
| :--- | :--- | :--- | :--- |
| CPU / DRAM | `00:00.0` (`8086:0158`) | `ie31200_edac` | `32 GiB` ECC DDR3 |
| GbE #1 | `00:19.0` (`8086:1502`) | `e1000e` -> `eno0` (`0c:c4:7a:47:4c:55`) | Backed by IFD `GbE` region |
| GbE #2 | `00:1c.0` (`8086:1c18`) -> `04:00.0` (`8086:10d3`) | `e1000e` -> `eno1` (`0c:c4:7a:47:4c:54`) | C204 RP5 |
| USB EHCI #2 | `00:1a.0` (`8086:1c2d`) | Hub `2-1` -> `2-1.1` (`0557:2221`) | `sr0` + `usbhid` If1 (`event0`, EP `0x82/0x02`) + If2 (`event1`, EP `0x83`) |
| PCI32 & VGA | `00:1e.0` (`8086:244e` `SERR+`) -> `05:03.0` (`102b:0532` rev `0a`) | `mgag200` -> `fb0` / `card0` / `vtcon1` | VRAM `ef000000` (16M), MMIO `ee800000` (16K), VBIOS `000c0000` |
| LPC & SIO | `00:1f.0` (`8086:1c54`) | `lpc_ich`, `ipmi_si` (`/dev/ipmi0`) | `GEN1=0x0a00/0x100`, `GEN2=0x1600/0x100` (`WPCM450` `0x164e`), `GEN3=0x0ca0` (`0x0ca2/0x0ca3` `IPI0001:00`), `GEN4=0x03e0/0x20` (`COM3` `0x03e8` IRQ `10` -> `ttyS2`); `NCT6776F` `0x2e` (`COM1`/`COM2`/PS2/HWM/GPIO); `W25Q64` `BIOS_CNTL=0x09` |
| SATA AHCI | `00:1f.2` (`8086:1c02`) | `ahci` -> `sda` | `Samsung SSD 870 EVO 250GB` |
| SMBus | `00:1f.3` (`8086:1c22`) | `i2c_i801` (I/O `0x0400`) | 4x SPDs + 4x `jc42` |

### 4.4 Verified `buildroot-bmc` & Coreboot Phase B Release Hashes (`.15` & Local Mirror)

| Image File | Size (Bytes) | Verified SHA-256 |
| :--- | :--- | :--- |
| `zImage-dtb` (Staged on `.15`: HW VCD DIFF `0008`, 3-thread `bmc-kvmd`, 18-SDR/FRU `bmc-ipmid`, `bmc-sold`, updated Web UI) | `9,684,081` | `b1b3686d29673cdf2c548f4492d35f7d335be70214861480aca62374f34ef47e` |
| `buildroot-bmc-payload-0x180000.bin` (Flashed & Verified on BMC `mtd3` SPI) | `9,699,328` | `d7149b3013e501a0d6623e7f07428b592ff7bb07a9f49bebc8c278636963913a` |
| `coreboot_wol_me_minimal_8m.rom` (Staged WoL + Perf + `me_cleaner -S`, not yet flashed) | `8,388,608` | `2a2a1fc191813f31b6b754a66215d65634a6fcc9671dc62a2aa7c4c75f166ef9` |
| `coreboot.rom` (Flashed Phase B `ca2.0 on`, `SI_BIOS` `3de15baf...`) | `8,388,608` (`SI_BIOS` `3de15baf...`) | `bbe232d365da9ca60eee099d5c07650e878c03bb5dc1668033eee512cc30de27` |
| `live_host_coreboot_bios_backup_8m.bin` | `8,388,608` | `b3d9eb725a853a6a89dc5ce238f82993cc304a07692bfe80552df72950e7cb86` |

---

## 5. Open Gaps

| # | Area | Status | Exact Open Gap | Current Mitigation |
| :--- | :--- | :--- | :--- | :--- |
| 1 | **BMC-Side Host BIOS SPI Flash (`FIU CS3`) Not Populated on PCB** | **Hardware Design Limit** | Analyzed strictly from `SMT_X9_352.bin` (`live_bmc_mx25l12805d_16m.bin`): although `/nv/bios_license` was active on this board (`SFT-OOB-LIC`), `libutility.so` `PlatformInit()` sets `PlatformCapability = 0x00080701` (bit 19 `0x80000` set) for `X9SCM` (`0x0624`) so `topmenu.www` hides the UI BIOS Update menu. Replicating stock `kernel.bin` + `gpiodrv.ko` + `spiflash_bios.ko` bit-for-bit in S5 (`0011` FIU init, `MFSEL1` bit 5 = `0`, `MFSEL2=0`, `GPIO4.0` LOW/HIGH/Hi-Z + `0xAB` wakeup + AC-cycled `JPME1` Recovery Mode) still returns `00 00 00` on `CS1..CS3` (while `CS0` = `C2 20 18`) and empty `i2c-5` — proving `FIU CS3` is not wired to `W25Q64` on X9SCM-F. See [stock_bios_update_flow_and_root_cause.md](file:///c:/Users/Sanjay/Documents/AI%20Projects/x9scm-f/docs/stock_bios_update_flow_and_root_cause.md). | Host BIOS (`FREG1` `0x400000..0x7fffff`) read, write, erase, and byte-identical restore work zero-clip and jumper-free in-band on TrueNAS via `/dev/shm/flashrom-deb12` (`--ifd -i bios --noverify-all`, `BIOS_CNTL=0x09`), or via iPXE/NFS/SMB live rescue. CH341A SOIC-8 clip is required only for unbootable dead-POST recovery. |
| 2 | **BMC CPU `PECI` Temperature (`CPU Temp` SDR)** | **Fixed via `0012` Patch (Direct PECI Enabled)** | `0012-hwmon-nct6776-enable-peci-agent0.patch` enables `NCT6776F` Bank 7 PECI Agent 0 directly (`0x09=0x69`, `0x03=0x10`, `0x01=0x95`, `0x624=0x0c` with `0x720`/`0x721` fallback) and `x9scm-f.conf` removes unconnected thermistors. Live-verified under Coreboot S0 (`+26.5..+29.0 C`, zero alarms, `ipmitool` `CPU Temp \| 27 degrees C \| ok`). |
| 3 | **Live Web ISO Streaming (`bmc-http-nbd` + `/dev/nbd0`)** | **Verified Live with Debian Netinst ISO** | Verified `mount-url` on `debian-13.8.0-amd64-netinst.iso` (`794,820,608` B) -> `/dev/nbd0` -> TrueNAS `/dev/sr0` RO mount + `vmlinuz` read; fixed subshell pipe-FD hang in `bmc-http-nbd.c` and LUN clear (`printf '\n'`) in `bmc-iso`. *(RO NFS/SMB shares remain implemented in `bmc-iso`.)* |
| 4 | **Coreboot Runtime EFI Sync vs `ceae4c1d` CFR Vars** | **EDK2 Post-Boot Lock** | `Timeout` and `BootSplashEnable` sync in-band via `/sys/firmware/efi/efivars` (`ok: true`, verified live), while Coreboot EDK2 locks `ceae4c1d-335b-4685-a4a0-fc4a94eea085` silicon variables Read-Only after `ReadyToBoot` (`-EROFS`; change those via `F2` EDK2 Setup over KVM). |
