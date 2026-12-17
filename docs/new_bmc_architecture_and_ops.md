# `buildroot-bmc` Firmware Architecture & Operations — Supermicro X9SCM-F

Custom open-source **Buildroot `2026.11` + Linux `6.9.0-rc1` (ARM926EJ-S / WPCM450R)** BMC firmware replacing the proprietary ATEN `SMT_X9_352.bin` image on the **Supermicro X9SCM-F** motherboard.

## 1. Repository & Build Layout

* **Windows Workspace:** [`c:\Users\Sanjay\Documents\AI Projects\x9scm-f`](file:///c:/Users/Sanjay/Documents/AI%20Projects/x9scm-f/)
  * Buildroot External Tree: [`new-bmc/`](file:///c:/Users/Sanjay/Documents/AI%20Projects/x9scm-f/new-bmc/)
  * Defconfig: [`x9scm_f_defconfig`](file:///c:/Users/Sanjay/Documents/AI%20Projects/x9scm-f/new-bmc/configs/x9scm_f_defconfig) (`BR2_TARGET_GENERIC_HOSTNAME="buildroot-bmc"`)
  * Device Tree: [`nuvoton-wpcm450-supermicro-x9scm-f.dts`](file:///c:/Users/Sanjay/Documents/AI%20Projects/x9scm-f/new-bmc/board/supermicro/x9scm-f/dts/nuvoton-wpcm450-supermicro-x9scm-f.dts)
  * Kernel Config: [`linux.config`](file:///c:/Users/Sanjay/Documents/AI%20Projects/x9scm-f/new-bmc/board/supermicro/x9scm-f/linux.config)
  * BusyBox Fragment: [`busybox.fragment`](file:///c:/Users/Sanjay/Documents/AI%20Projects/x9scm-f/new-bmc/board/supermicro/x9scm-f/busybox.fragment)
  * Post-build Cross-Compiler Hook: [`post-build.sh`](file:///c:/Users/Sanjay/Documents/AI%20Projects/x9scm-f/new-bmc/board/supermicro/x9scm-f/post-build.sh)
  * Flash Image Packager: [`mk_wpcm_flash.py`](file:///c:/Users/Sanjay/Documents/AI%20Projects/x9scm-f/new-bmc/tools/mk_wpcm_flash.py)
  * Release Images: [`new-bmc/images/`](file:///c:/Users/Sanjay/Documents/AI%20Projects/x9scm-f/new-bmc/images/) (`zImage-dtb`, `buildroot-bmc-payload-0x180000.bin`, `buildroot-bmc-16m-full.bin`)
  * C11 Daemons: [`bmc-kvmd.c`](file:///c:/Users/Sanjay/Documents/AI%20Projects/x9scm-f/new-bmc/board/supermicro/x9scm-f/src/bmc-kvmd.c), [`bmc-ipmid.c`](file:///c:/Users/Sanjay/Documents/AI%20Projects/x9scm-f/new-bmc/board/supermicro/x9scm-f/src/bmc-ipmid.c)
  * Hardware Map, Flow Diagrams & Flash Plan: [`x9scm_f_architecture_and_gaps.md`](file:///c:/Users/Sanjay/Documents/AI%20Projects/x9scm-f/docs/x9scm_f_architecture_and_gaps.md), [`phase0_hardware_map.md`](file:///c:/Users/Sanjay/Documents/AI%20Projects/x9scm-f/docs/phase0_hardware_map.md), [`spi_flash_layout_and_plan.md`](file:///c:/Users/Sanjay/Documents/AI%20Projects/x9scm-f/docs/spi_flash_layout_and_plan.md), [`live-dumps/`](file:///c:/Users/Sanjay/Documents/AI%20Projects/x9scm-f/live-dumps/)
* **Build & UART Host (`zero@192.168.1.15`):**
  * Buildroot Tree: `~/x9scm-f/buildroot` (`2026.11`, `libgpiod` stays `1.6.5`)
  * Output Tree: `~/x9scm-f/build-buildroot-bmc/` (`zImage.nuvoton-wpcm450-supermicro-x9scm-f` / `zImage-dtb`: `9,621,425` B, `sha256: 6b1bf6ca8c0f5cb5783c1dc9e766363a06a022982cb9e2573c65ebced8edb0bd`)
  * UART Bridge: `~/x9scm-f/tools/uart_bridge.py` (`115200 8N1`, `/dev/ttyUSB0` -> `127.0.0.1:4500`, auto-reconnect, `uart_auto_esc`)
  * RAM-Boot Loader: `~/x9scm-f/tools/ramboot_phase2.py` + `~/x9scm-f/tools/bl_helpers/{mt_ram.bin,go_linux.bin}`

---

## 2. Linux `6.9.0-rc1` Kernel Patch Series (`0001`–`0011`)

| Patch | File | Purpose & Silicon Status |
| :--- | :--- | :--- |
| [`0001-peci-npcm-add-wpcm450-support.patch`](file:///c:/Users/Sanjay/Documents/AI%20Projects/x9scm-f/new-bmc/board/supermicro/x9scm-f/patches/linux/0001-peci-npcm-add-wpcm450-support.patch) | `drivers/peci/controller/peci-npcm.c` | WPCM450 PECI controller (`0xb8000200 0x100`, IRQ `6`) -> verified `peci-0` |
| [`0002-i2c-add-nuvoton-wpcm450-smbus-driver.patch`](file:///c:/Users/Sanjay/Documents/AI%20Projects/x9scm-f/new-bmc/board/supermicro/x9scm-f/patches/linux/0002-i2c-add-nuvoton-wpcm450-smbus-driver.patch) | `drivers/i2c/busses/i2c-wpcm450.c` | WPCM450 SMBus masters (`0xb8006200` `i2c-2` + DTS-enabled `0xb8006500` `i2c-5` IRQ `29` `100 kHz` for Intel ME `0x16`, 9-clock recovery) -> verified `/dev/i2c-2` & `/dev/i2c-5` |
| [`0003-hwmon-nct6775-i2c-dt-fan-mask-and-write.patch`](file:///c:/Users/Sanjay/Documents/AI%20Projects/x9scm-f/new-bmc/board/supermicro/x9scm-f/patches/linux/0003-hwmon-nct6775-i2c-dt-fan-mask-and-write.patch) | `drivers/hwmon/nct6775-i2c.c` | DT `nuvoton,fan-mask`, `pwm-mask`, `allow-write` + real `nct6775_i2c_write()` byte/word I2C writes & error bank invalidation (`0xff`) |
| [`0004-irqchip-wpcm450-aic-enable-i2c-group.patch`](file:///c:/Users/Sanjay/Documents/AI%20Projects/x9scm-f/new-bmc/board/supermicro/x9scm-f/patches/linux/0004-irqchip-wpcm450-aic-enable-i2c-group.patch) | `drivers/irqchip/irq-wpcm450-aic.c` | Sets `AIC_GEN` (`0xb8002084 |= 0x4c000000`) when AIC `hwirq 26` unmasked |
| [`0005-usb-chipidea-npcm-add-wpcm450-udc-support.patch`](file:///c:/Users/Sanjay/Documents/AI%20Projects/x9scm-f/new-bmc/board/supermicro/x9scm-f/patches/linux/0005-usb-chipidea-npcm-add-wpcm450-udc-support.patch) | `drivers/usb/chipidea/ci_hdrc_npcm.c` | `udc0` (`0xb0005000`) & `udc1` (`0xb0006000`), sets `GCR+0x0c/0x3c` & `CI_HDRC_OVERRIDE_PHY_CONTROL` |
| [`0006-net-nuvoton-emc-disable-bh-in-rx-threaded-isr.patch`](file:///c:/Users/Sanjay/Documents/AI%20Projects/x9scm-f/new-bmc/board/supermicro/x9scm-f/patches/linux/0006-net-nuvoton-emc-disable-bh-in-rx-threaded-isr.patch) | `drivers/net/ethernet/nuvoton/nuvoton-emc.c` | Wraps `emc_netdev_rx()` in `local_bh_disable()`/`enable()` for `PREEMPT=y` |
| [`0007-watchdog-npcm-calibrate-wpcm450-wtis-and-ack-wtif.patch`](file:///c:/Users/Sanjay/Documents/AI%20Projects/x9scm-f/new-bmc/board/supermicro/x9scm-f/patches/linux/0007-watchdog-npcm-calibrate-wpcm450-wtis-and-ack-wtif.patch) | `drivers/watchdog/npcm_wdt.c` | `WTCLK=01` (`<=11 s`), preserves `WTCR` upper bits + sets `0x400U` in `npcm_wdt_restart()` matching stock `reboot.patch` -> zero-AC host POST verified |
| [`0008-misc-add-wpcm450-vcd-kvm-driver.patch`](file:///c:/Users/Sanjay/Documents/AI%20Projects/x9scm-f/new-bmc/board/supermicro/x9scm-f/patches/linux/0008-misc-add-wpcm450-vcd-kvm-driver.patch) | `drivers/misc/wpcm450-vcd.c` | `/dev/vcd0` capture (`MGAMODE=0/1`, `VCD_MODE_COLOR_NORM = 0x0`, `VCD+0x14 = 0x00000403`), `4 MiB` CMA DMA (`0x06900000`), `INTCR GFXIFDIS=0` preserving rear VGA output |
| [`0009-iio-adc-npcm-add-wpcm450-support.patch`](file:///c:/Users/Sanjay/Documents/AI%20Projects/x9scm-f/new-bmc/board/supermicro/x9scm-f/patches/linux/0009-iio-adc-npcm-add-wpcm450-support.patch) | `drivers/iio/adc/npcm_adc.c` | WPCM450 8-channel IIO ADC (`b8009000.adc`) + `clk_prepare_enable` fix -> verified live |
| [`0010-clk-wpcm450-keep-huart-critical.patch`](file:///c:/Users/Sanjay/Documents/AI%20Projects/x9scm-f/new-bmc/board/supermicro/x9scm-f/patches/linux/0010-clk-wpcm450-keep-huart-critical.patch) | `drivers/clk/nuvoton/clk-wpcm450.c` | Marks `huart`, `xbus`, `kcs`, and `shm` `CLK_IS_CRITICAL` (`CLKEN=0x0C1BBB5F`) -> zero-AC host POST + KCS + SOL verified |
| [`0011-spi-wpcm-fiu-fix-shm-unstall-and-stock-timing.patch`](file:///c:/Users/Sanjay/Documents/AI%20Projects/x9scm-f/new-bmc/board/supermicro/x9scm-f/patches/linux/0011-spi-wpcm-fiu-fix-shm-unstall-and-stock-timing.patch) | `drivers/spi/spi-wpcm-fiu.c` | Unstalls `SHM_FLASH_SIZE_STALL_HOST` (`SHM2=0x20`) after every SPI op, clears `EXEC_DONE` before write, applies stock FIU init (`0x80/0x22/0x20/0x0b`) |

---

## 3. Userland Daemons, Interfaces & CLI Tools

| Component | Endpoint / Binary | Function |
| :--- | :--- | :--- |
| **Unified Web UI & CGI** | `http://<bmc>:80/`, `/cgi-bin/api`, `/cgi-bin/bios-backup`, `/cgi-bin/bios-upload`, `/cgi-bin/bmc-fw-upload` | Single-screen BusyBox `httpd` portal (KVM + controls top, sensors/ADC/HW/SEL bottom), on-the-fly NFS/SMB share configuration & ISO mounting, active PECI + `bmc-fan check`, Host BIOS `FIU CS3` backup & upload, and online BMC `mtd3` updater |
| **HTML5 & VNC KVM** | `/usr/local/bin/bmc-kvmd` (`S62kvmd`, TCP `:5901`) | Multi-client (`fork()`, max 3) C11 RFB `3.8` + WebSocket server with `rgb555_to_565()` neutral grayscale (`0xacaeac`), `DesktopSize`, `32x32` diff, `hid_write_retry()`, Numpad keysyms, and disconnect release |
| **IPMI-over-LAN & KCS** | `/usr/local/bin/bmc-ipmid` (`S56ipmid`, UDP `:623` + `/dev/ipmi-kcs1`) | Dual-transport C11 IPMI v1.5 daemon (`poll()` on UDP `:623` RMCP + `/dev/ipmi-kcs1` `kcs1` @ `0x0ca2/0x0ca3` `hwirq 9`: `mc info`, `mc selftest`, `Global Enables`, `chassis status/control/identify`, `sdr list`, `BMC ADC0` + `NCT6776F`/PECI; creds in `/etc/new-bmc/ipmi.conf`) |
| **Serial-over-LAN** | `ser2net` (`S50sol`, TCP `:2200` -> `/dev/ttyS1`) | Bridges WPCM450 UART1 / host COM3 (`0x3e8`, IRQ `10`) |
| **USB Gadgets & RO Virtual Media** | `S60usb-gadget`, `bmc-iso`, `bmc-hid` | Composite `newbmc_vmass` (`0557:2221`, CD-ROM + `/dev/hidg0` + `/dev/hidg1`, `480M`); `bmc-iso` mounts NFSv3/v4 or SMBv2/3 (`CONFIG_NFS_FS`/`CONFIG_CIFS`) RO at `/mnt/iso` (`chmod 600` `/var/lib/new-bmc/config/iso-share.conf`) with zero flash/RAM staging |
| **Host Controls & OOB** | `bmc-power`, `bmc-fan`, `bmc-postcode`, `bmc-bios-mux`, `bmc-bios-flash` | GPIO chassis power/reset/NMI/UID, `NCT6776F` (`2-002c`/`2-002d`, `sensors -s`), polling-only Port `0x80` BPC (`0xb8008046=0x00` avoiding `hwirq 9` contention with `kcs1`), `FIU CS3` mux hook |
| **Network, WDT, NVRAM & Flash** | `bmc-net`, `bmc-wdt`, `bmc-fw-update`, `S10nvram`, `dropbear` (`:22`) | NIC failover (`eth0`/`eth1`), WDT CLI (`<=11 s`), non-destructive `mtd3` updater, `mtd2` RO `/nv` + `mtd4` RW JFFS2 `/var/lib/new-bmc` (auto-formats if needed), persistent Dropbear key |

---

## 4. Zero-Flash-Write RAM-Boot Procedure

1. Never write to `/dev/mtd*` while iterating.
2. Arm ESC catcher on `.15`: `ssh zero@192.168.1.15 "touch ~/x9scm-f/uart_auto_esc"`.
3. Reboot BMC (soft `reboot` or AC power-cycle) so `uart_bridge.py` (`127.0.0.1:4500`) stops at `bootloader >`.
4. Run `ssh zero@192.168.1.15 "rm -f ~/x9scm-f/uart_auto_esc && python3 ~/x9scm-f/tools/ramboot_phase2.py"` to install RAM helpers (`0x01420000`/`0x01420080`), push `zImage-dtb` over TFTP to SDRAM `0x04000000`, quiesce EMC DMA, and jump to Linux.

---

## 5. Cold-Booted 16 MiB SPI Flash Layout (`MX25L12805D`)

Canonical 16 MiB `MX25L12805D` backup is archived at [`live_bmc_mx25l12805d_16m.bin`](file:///c:/Users/Sanjay/Documents/AI%20Projects/x9scm-f/live-dumps/live_bmc_mx25l12805d_16m.bin) (`SHA-256: 9c3dd3828ff285be64967509ff04b15f6629f36c4367f506bcdbee8ff0ebdf5b`).

| MTD | Partition | Flash Offset | Size | Purpose in `buildroot-bmc` |
| :--- | :--- | :--- | :--- | :--- |
| `mtd0` (`ro`) | `spi0.0` | `0x000000`–`0xffffff` | `16 MiB` | Whole SPI chip (`CONFIG_MTD_PARTITIONED_MASTER=y`) |
| `mtd1` (`ro`) | `bootloader` | `0x000000`–`0x03ffff` | `256 KiB` | Stock Winbond WPCM450 Boot Loader `1.0.14` (`BOOT INFO` Image 0 @ `0x01ffc0`) |
| `mtd2` | `nvram` | `0x040000`–`0x17ffff` | `1280 KiB` | Preserved factory JFFS2 `/nv` config/FRU/MAC store (`43` files) |
| `mtd3` | `firmware` | `0x180000`–`0xbfffff` | `10.5 MiB` | **LIVE COLD-BOOT VERIFIED (`#5`):** `buildroot-bmc` Image `4` (`64 B` trampoline + `zImage-dtb` + `0xFF` pad + `tfooter` @ `0xaaffc0`; `9,633,792` B, `sha256: 25a677c8fda9b5e1bcc7147a804e11e41732ce630dc802bd06c6d3b1c8de815e`, full 16 MiB SPI `4faeb037e63f9b6f5f3ca324d415b0633266912ce488fd314560b5fff40fe3a6`) |
| `mtd4` | `data` | `0xc00000`–`0xffffff` | `4 MiB` | Clean RW JFFS2 mounted at `/var/lib/new-bmc` (auto-formatted by `S10nvram`: persistent `config/`, `dropbear/`, `fan.mode`, `sel.log`) |

> [!WARNING]
> **Always power off the host before rebooting or flashing the BMC.** With patches `0007`/`0010`/`0011`, `bmc-power on` after a clean S5 BMC reboot POSTs cleanly with zero AC PSU cycle.

See [`spi_flash_layout_and_plan.md`](file:///c:/Users/Sanjay/Documents/AI%20Projects/x9scm-f/docs/spi_flash_layout_and_plan.md) for checksums, rollback instructions, and host Coreboot (`coreboot.rom`) flashing paths.
