# Open-Source Buildroot BMC Firmware for Supermicro X9SCM-F (Nuvoton WPCM450R)

An open-source, clean-room replacement BMC firmware for the **Supermicro X9SCM-F** (LGA1155 / C204 PCH + **Nuvoton WPCM450R** ARM926EJ-S BMC) built as a **Buildroot 2026.11 (`BR2_EXTERNAL`)** tree with **Linux 6.9.0-rc1**.

This replaces the proprietary ATEN `SMT_X9_352.bin` stack with auditable mainline Linux drivers, C11 system daemons, IPMI-over-LAN + KCS, Web HTML5 VNC KVM + USB HID/CDROM, Web Serial-over-LAN (`ttyS1`), NVRAM persistence (`/dev/mtd4`), and hardware telemetry—all fitting inside the BMC's `16 MiB` SPI NOR flash (`W25Q128BV`).

---

## ⚠️ Hardware Damage & No-Warranty Disclaimer

**READ CAREFULLY BEFORE BUILDING OR FLASHING:**
- This firmware writes to and manages low-level SPI NOR flash, hardware watchdogs, fan PWM controllers, power sequencing GPIOs (`PWR_BTN#`, `RST_BTN#`), host KCS/LPC interfaces, and virtual USB devices on live server hardware.
- **No Warranty / No Liability:** Provided **"AS IS"** under GPL-2.0-only without warranty of any kind. The author(s) and contributors are **not responsible for bricked BMCs, corrupted SPI flash, non-booting motherboards, thermal damage, or any other hardware/data damage**.
- **Always maintain an external SPI recovery path** (e.g., an external SPI programmer such as a CH341A with a SOIC-16 clip, or U-Boot UART RAM-boot before flashing) before modifying `/dev/mtd*`.
- **Default credentials:** Set your own root SSH key (`board/supermicro/x9scm-f/rootfs_overlay/root/.ssh/authorized_keys`), root password (`configs/x9scm_f_defconfig` `BR2_TARGET_GENERIC_ROOT_PASSWD`), and IPMI password (`/etc/new-bmc/ipmi.conf`) before deploying on any untrusted network.

## 🤖 LLM-Assisted Development Disclosure

Large Language Models (LLMs) were used during the development of this repository to assist with:
- Clean-room register & reverse-engineering documentation of stock firmware behaviors (`docs/`)
- Drafting and refactoring kernel patches, C daemons (`bmc-kvmd`, `bmc-ipmid`, `bmc-sold`, `bmc-http-nbd`), shell tooling, and the static Web UI
- Documentation and test scripts

All code and hardware assumptions were reviewed and iteratively validated against real Supermicro X9SCM-F hardware (UART0 boot logs, U-Boot RAM-boot, `ipmitool`, `ws://` KVM/HID, Web SOL, and Coreboot/TrueNAS host telemetry). Still, review every script and patch yourself before flashing production hardware.

---

## Feature Parity vs. Stock ATEN (`SMT_X9_352.bin`)

| Subsystem | Stock ATEN BMC | Open Buildroot BMC (`supermicro-x9scm-f-buildroot-bmc`) | Status |
| :--- | :--- | :--- | :--- |
| **Kernel / SoC** | Linux 2.6.x vendor fork | **Linux 6.9.0-rc1** (`wpcm450` DT + 12 clean patches) | Parity + Modernized |
| **KVM Video Capture** | Proprietary VCD (`ikvmserver`) | `wpcm450-vcd` MMIO DMA (`0xb0018014`/`0xb001801c`) + **3-thread `bmc-kvmd`** HTML5 WebSocket VNC (`ws://:5901`), ~26 FPS interactive, `Resize H×V` + zoom | Parity + Open HTML5 |
| **Virtual Keyboard / Mouse** | Proprietary USB gadget | Linux `configfs` USB composite HID + `hid_tx_thread` (64-slot FIFO, 4 ms poll, coalesced mouse, `0xffffff` release-all) | Parity (no key hang) |
| **Virtual Media (ISO)** | Proprietary virtual CD-ROM | Linux `usb_mass_storage` CD-ROM backed by HTTP range NBD (`bmc-http-nbd`), NFS, or CIFS (`bmc-iso`) | Parity |
| **Serial-over-LAN (SOL)** | Proprietary SOL | `ttyS1` (`HUART` @ 115200 8N1) <-> `ser2net :2200` <-> **`bmc-sold :2201`** WebSocket + Web UI SOL tab | Parity + Web Terminal |
| **IPMI LAN & KCS** | Proprietary IPMI stack | **`bmc-ipmid`** (RMCP/IPMI v1.5 UDP `:623` + `/dev/ipmi-kcs3`): **18 SDRs** (System/Peripheral/CPU Temps, FAN1–4/A, 9 calibrated Voltages, Chassis Intru), FRU `Cmd 0x10/0x11`, Power Restore Policy `Cmd 0x06`, Power/Reset/SEL | Parity (18 SDRs) |
| **Hardware Sensors / Fans** | Proprietary HWM | `lm-sensors` + `nct6775-i2c` (PATCHED for PECI Agent0 & `fan_mask`) + `wpcm450` PECI + WPCM450 ADC (`sysfs` + `sensors.d/x9scm-f.conf`) | Parity |
| **NIC / Network Failover** | EMC0 / EMC1 + RMII NCSI | Dual Nuvoton EMC Ethernet with dedicated/shared failover (`S39net-failover`, `bmc-net`, Web `BMC Settings`) | Parity |
| **Config Persistence** | Proprietary NVRAM | JFFS2 `/mnt/nvram` on `/dev/mtd4` (`S10nvram` + `bmc-config` backup/restore tarball) | Parity |
| **BIOS SPI Mux & POST** | Proprietary `spiflash_bios` + POST | `bmc-bios-mux` (`gpio4.0` stock ATEN SPI mux control), `wpcm-fiu` SHM unstall patch (`0011`), `bmc-postcode` daemon (`/dev/mtd3`/LPC 80h) | Parity + Audited |
| **Host Agent Telemetry** | Proprietary / none | Optional `host-agent/bmc-host-agent.py` (TrueNAS/Linux SATA/PCIe/NIC/DIMM/CPU live dashboard feed) | Beyond Stock |
| **Web UI** | Java/HTML4 | Single-file static responsive Web UI (`var/www/index.html` + `kvm.html` + POSIX `sh` `cgi-bin/api`) | Modernized |

> **Important WPCM450 Hardware Constraint:** Stock Supermicro `2.3a` BIOS halts during early POST if Linux 6.x BMC firmware boots on the WPCM450 without matching legacy vendor handshakes; however, paired with **open-source Coreboot (`supermicro-x9scm-f-coreboot`)**, both host and BMC boot cleanly with full IPMI KCS (`IPI0001:00`) and SOL (`ttyS1`). See `docs/x9scm_f_architecture_and_gaps.md`.

---

## Repository Layout

```text
.
├── Config.in / external.desc / external.mk   # Buildroot BR2_EXTERNAL metadata
├── configs/x9scm_f_defconfig                 # Buildroot 2026.11 defconfig (set password!)
├── board/supermicro/x9scm-f/
│   ├── dts/nuvoton-wpcm450-supermicro-x9scm-f.dts
│   ├── linux.config                          # Linux 6.9.0-rc1 kernel config
│   ├── patches/linux/0001..0012-*.patch      # WPCM450 PECI, I2C, AIC, USB UDC, EMC, WDT, VCD, ADC, FIU, NCT6776
│   ├── post-build.sh                         # Cross-compiles src/ daemons & prepares rootfs
│   ├── src/                                  # bmc-kvmd.c, bmc-ipmid.c, bmc-sold.c, bmc-http-nbd.c
│   └── rootfs_overlay/                       # init.d, bmc-* CLI tools, ser2net.yaml, sensors.d, var/www UI
├── host-agent/bmc-host-agent.py              # Optional Linux/TrueNAS telemetry reporter
├── tools/                                    # mk_wpcm_flash.py, uart_bridge.py, ramboot_phase2.py
└── docs/                                     # Architecture, SPI flash map, GPIO4 audit, stock BIOS update root cause
```

---

## Quick Build (Buildroot 2026.11)

1. Provision credentials first:
   - Copy `board/supermicro/x9scm-f/rootfs_overlay/root/.ssh/authorized_keys.example` to `authorized_keys` and add your SSH public key.
   - Change `BR2_TARGET_GENERIC_ROOT_PASSWD` in `configs/x9scm_f_defconfig` from `"changeme"`.
2. Download Buildroot `2026.11` (or compatible LTS) into `../buildroot` and build out-of-tree:

```bash
make -C ../buildroot O=../build-buildroot-bmc BR2_EXTERNAL=$PWD x9scm_f_defconfig
make -C ../buildroot O=../build-buildroot-bmc BR2_EXTERNAL=$PWD -j$(nproc)
```

Outputs in `../build-buildroot-bmc/images/`:
- `zImage.nuvoton-wpcm450-supermicro-x9scm-f` (`zImage-dtb` with appended DTB & initramfs)
- Flash packing via `python3 tools/mk_wpcm_flash.py ...` (see `docs/spi_flash_layout_and_plan.md`)

---

---

## Serial Power-On Sequencing (BMC First → Host Second)

Init ordering enforces strict **BMC-first → Host-second** serial startup:
1. **`S16bios-mux`:** Selects host PCH ownership of the 8 MiB BIOS SPI flash (`bmc-bios-mux host`, `gpio4.0` HIGH) without powering on the host early.
2. **`S39`..`S70`:** Brings up network failover, `ser2net`, SOL (`ttyS1`), `kcs`, USB HID/CDROM gadget, `bmc-kvmd`, `bmc-sold`, `bmc-fan`, and `httpd`.
3. **`S80ipmid`:** Starts `bmc-ipmid` last among core daemons so `/dev/ipmi-kcs1` only opens and signals readiness (`Get Self Test` `0x55`) to Coreboot `wait_for_bmc` once the BMC stack is ready.
4. **`S90power-init`:** Waits for `bmc-ipmid` PID and then powers on the host (`bmc-power on`) only after full BMC startup (when `bmc-power policy` is `always-on` or `restore`). Note: pressing `JF1 PWR_BTN#` switches ATX rails on immediately in hardware, while Coreboot `wait_for_bmc = 1` serializes host POST behind `S80ipmid`.

## Upstream Credits & License

Licensed under **GNU General Public License v2.0 only (`GPL-2.0-only`)** — see `LICENSE`.

Built on upstream open-source work by:
- **Buildroot** maintainers & contributors
- **Linux Kernel** & **`linux-nuvoton`** maintainers (notably Jonathan Neuschäfer for upstream `wpcm450` SoC, AIC, clock, FIU, and DT support)
- **BusyBox**, **Dropbear**, **ser2net**, **lm-sensors**, **ipmitool**, and **U-Boot** contributors
