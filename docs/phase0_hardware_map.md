# Supermicro X9SCM-F BMC — Phase 0 Hardware & Firmware Reference

> Generated during Phase 0 static firmware extraction/RE (`BMC/SMT_X9_352.bin`) and live read-only BMC inspection (`192.168.1.12`). All register addresses, IRQs, GPIO pin encodings, and sensor tables below are derived directly from the shipped ATEN/Supermicro firmware binaries, motherboard manual (`MNL-1270.pdf`), and mainline Linux `nuvoton-wpcm450` sources.

---

## 1. Executive Hardware Summary & OpenBMC Feasibility

### 1.1 Confirmed Hardware Specifications
| Component | Specification | Evidence Source |
|---|---|---|
| **BMC SoC** | Nuvoton / Winbond **WPCM450R ("Hermon")** — ARM926EJ-S (`armv5te`, single-core, ~180–200 MHz, no hardware FPU) | `MNL-1270.pdf` p. 19/23; `kernel.bin` (`ARMv5`); `bootloader.bin` (`180/200/220/250 MHz`) |
| **BMC RAM** | **128 MiB DDR2** (16-bit interface up to 220 MHz); top **16 MiB** (`0x07000000–0x07ffffff`) reserved for integrated 2D/VGA core → **100–112 MiB usable by Linux** (stock kernel uses `mem=100M`) | `MNL-1270.pdf`; `kernel.bin` cmdline; mainline `nuvoton-wpcm450-supermicro-x9sci-ln4f.dts` |
| **BMC SPI Flash** | **16 MiB (128 Mbit) 3.3V SPI NOR** on WPCM450 FIU CS0 | `SMT_X9_352.bin` (`16,777,216` B); `bootloader.bin` JEDEC table (`0xf39d–0xf430`) |
| **BMC Dedicated NIC** | **Realtek RTL8201N** (10/100 Mbps RMII PHY) on WPCM450 **EMC0** (`0xb0002000`) | `MNL-1270.pdf` p. 19; `bootloader.bin` (`RTL8201N`); `eth_wpcm450mac.ko` (`PhyTbl`) |
| **BMC Shared NIC (NC-SI)** | WPCM450 **EMC1** (`0xb0003000`, `ChannelNum1=1`) connected via RMII/NC-SI to host GbE LAN | `platform_X9SCM.xml`; `eth_wpcm450mac.ko` (`DiscoveryNCSIChannel`) |
| **Super I/O / HWM** | **Nuvoton NCT6776F** (`0xc333` @ LPC `0x2e` / HWM `0x0a30`; `0x4f=0xa3`, `0x58=0xc1` @ I2C `0x2c`) | Live SuperIO/IPMI probe; `SDRBlock.NCT6776F.X9SCM`; `NCT6776F_ProbeTable` |
| **Host Platform** | Intel `Xeon E3-1280 V2` + **C204 PCH** (`8086:1c54`); **8 MiB** `Winbond W25Q64BV/CV/FV` SPI (`FLMSTR1=0x1a1b0000`: `fd` RO, `gbe` RW, `me` locked, `bios` RW; AMI `2.3a`) | Live `flashrom` + `lspci`; `X9SCM1.106` IFD header |
| **Video / VRAM BAR** | Matrox MGA G200eW WPCM450 (`102b:0532` rev `0a`, Subsystem `15d9:0624`) `BAR0=0xde000000` (**16 MiB** VRAM) | Live `lspci -vv`; Coreboot `pci102b,0532.rom` |
| **WPCM450 SuperIO** | `SID=0x1a`, `SRID=0x00` @ LPC `0x164e` (LDN2 COM3 `0x03e8` IRQ `10`; LDN11 KCS `0x0ca2`/`0x0ca3`) | Live `/dev/port` + `GEN_DEC` (`0x84..0x93`) probe |
| **Host BIOS Flash Mux** | Controlled by BMC **GPIO4.0 (`GPIO64`)**; BMC accesses host BIOS SPI via FIU CS3 (`SPISelect=3`, `MFSEL1[5]=0`; S5 reads `0x00`, S0 + `i2c-5` `0x16` test pending) | `spiflash_bios.ko` (`wpcm450_spiflash_read` / `GPIOSetup(0x40800000)`) |

### 1.2 OpenBMC Feasibility Verdict (Flash vs. RAM vs. CPU)
* **Flash (Solvable via chip swap):** Standard upstream OpenBMC targets (`npcm750`/`npcm845`, `ast2500`/`ast2600`) expect **32–64 MiB** SPI NOR flash. Swapping the stock 16 MiB chip to a **32 MiB** chip solves flash capacity.
* **RAM & CPU (The Primary Bottleneck):** **100–112 MiB usable RAM** and a **single-core ~200 MHz ARM926EJ-S (ARMv5TE, soft-float)** are tightly constrained for modern full OpenBMC (`systemd` + `dbus` + `bmcweb` C++/Boost + `phosphor-*` + `webui-vue` typically require **256–512 MiB RAM** and ARMv7 Cortex-A7/A9).
  * **Full OpenBMC with WebUI + Telemetry:** Not viable on 100–112 MiB RAM (will OOM or thrash severely).
  * **Heavily Stripped Headless OpenBMC:** *Borderline feasible* (~60–85 MiB RAM if `webui-vue`, `phosphor-debug-collector`, `telemetry`, `pldm`, `mctp`, `snmp`, and `ldap` are removed), must be measured over NFS root before committing.

### 1.3 OpenBMC vs. Alternative Firmware Stacks (All Share Phase 1–2 Linux 6.x Kernel)
| Option | Flash Needed | Est. RAM Usage | Stock 16 MiB Flash? | Pros | Cons |
|---|---|---|---|---|---|
| **1. Custom Buildroot Linux BMC (Recommended)** | ~6–10 MiB | ~15–25 MiB | **Yes** (no soldering) | Fast boot, full Linux 6.x + Dropbear SSH + `obmc-console`/SOL + `ipmitool`/custom C or Go power/sensor/fan daemon | Not standard D-Bus/Redfish OpenBMC out-of-the-box |
| **2. `u-bmc` (`u-root` + Go)** | ~8–12 MiB | ~25–40 MiB | **Yes** | Single static Go userspace (`GOARM=5`), fast boot, memory-safe, SSH/SOL/power/sensors | Fewer turnkey Redfish/WebUI features than OpenBMC |
| **3. Stripped Headless OpenBMC (Yocto `meta-wpcm450`)** | ~14–24 MiB | ~60–85 MiB | Tight (32 MiB swap recommended if keeping `bmcweb`) | Standard OpenBMC IPMI/Redfish/EntityManager/SOL ecosystem | Heavy Yocto build, tight RAM headroom, slow on ARM926EJ-S |

### 1.4 32 MiB (256 Mbit) SPI NOR Flash Upgrade Compatibility
* **Linux 6.x Driver Support:** Verified in mainline `drivers/spi/spi-wpcm-fiu.c`: although the WPCM450 FIU XIP memory window is 16 MiB per chip-select (`MAX_MEMORY_SIZE_PER_CS = 16 MiB`), mainline Linux **already implements 4-byte addressing (`wpcm_fiu_4ba_exec`) via UMA transfers**. Placing the bootloader and kernel in the lower 16 MiB (accessible in 3-byte mode at power-on) allows Linux to use the full 32 MiB for SquashFS/JFFS2 partitions.
* **Critical Bootloader Caveat:** Stock `WPCM450 Boot Loader v1.0.14` (`bootloader.bin` at `0xf39d–0xf430`) has a hardcoded JEDEC table supporting only up to 16 MiB (`0x18` capacity ID: `W25P80..W25Q128`, `SST25V`, `S25FL`, `MX25`, `EN25Q`). If you swap to a 32 MiB (`0x19`) chip, the stock bootloader will report `BL: FLASH NOT FOUND` unless we either:
  1. Patch one JEDEC capacity byte (`0x18` → `0x19`) in the stock bootloader image before flashing externally, **or**
  2. Replace the bootloader with a minimal XIP loader / `neuschaefer/wpcm450` monitor.
* **Compatible 3.3V 32 MiB (256 Mbit) SPI NOR ICs** *(must be **3.3V** — never 1.8V `W25Q256JW`; verify package footprint on your PCB near the WPCM450 before ordering)*:
  * **Winbond `W25Q256JV`** (3.3V, JEDEC `EF 40 19`, 3-byte default power-on + 4-byte opcodes):
    * **SOIC-16 (300-mil):** `W25Q256JVFIQ` (or `W25Q256JVFIM`)
    * **SOIC-8 (208-mil) / WSON-8:** `W25Q256JVIQ` (if SOIC-8) / `W25Q256JVEIQ` (WSON-8 8x6mm)
  * **Macronix `MX25L25645G`** (3.3V, JEDEC `C2 20 19`, 3-byte default power-on + 4-byte opcodes):
    * **SOIC-16 (300-mil):** `MX25L25645GMI-10G`
    * **SOIC-8 (208-mil):** `MX25L25645GM2I-10G`
* **Timing Recommendation:** Keep the stock 16 MiB SPI chip soldered until **Phase 1** (RAM-booting Linux 6.x via UART0/TFTP) succeeds.

---

## 2. Live BMC Snapshot (DHCP `192.168.1.12` / `192.168.1.25`) & Legacy Access

### 2.1 System & Network Identity (Read-Only HTTP + Host Probe)
* **BMC IP / MAC:** DHCP (`192.168.1.12` initially, `192.168.1.25` in live `ipmitool lan print 1`, then `192.168.1.12` on later lease) / `0c:c4:7a:47:49:d2`
* **Host MotherBoard MACs:** `0c:c4:7a:47:4c:54` (`eno1`, `04:00.0` discrete Intel 82574L, Subsystem `15d9:0000`), `0c:c4:7a:47:4c:55` (`enp0s25`, `00:19.0` PCH Intel 82579LM, Subsystem `15d9:1502`, backed by `gbe.bin`)
* **IPMI Firmware:** Version `0352` (`2016-11-10`), Tag `BL_SUPERMICRO_X7SB3_2016-11-10_B`, Web `1.1`
* **Stock Kernel:** `2.6.17.WB_WPCM450.1.3`
* **Host State / Hostname:** `POWER STATUS="ON"`, `HOSTNAME="x9scm"`
* **FRU Info (Device ID 0):** Board Manufacturer `Supermicro` (date/serial/part fields blank on live board)

### 2.2 Live Sensor Readings (`SENSOR_INFO.XML`)
| ID | Num | Name | Raw Hex | Decoded Live Reading |
|---|---|---|---|---|
| 001 | `0x11` | System Temp | `0x25` | **37 °C** |
| 002 | `0x10` | Peripheral Temp | `0x29` | **41 °C** |
| 003 | `0x12` | CPU Temp | `0x00` | *Discrete/PECI status (`STYPE=0xc0`, `ERTYPE=0x70`)* |
| 004 | `0x41` | FAN 1 | `0x14` | **1500 RPM** (`20 * 75`) |
| 005 | `0x42` | FAN 2 | `0x05` | **375 RPM** (`5 * 75`) |
| 006 | `0x43` | FAN 3 | `0x00` | Not present / 0 RPM (`OPTION=00`) |
| 007 | `0x44` | FAN 4 | `0x0f` | **1125 RPM** (`15 * 75`) |
| 008 | `0x45` | FAN A | `0x00` | Not present / 0 RPM (`OPTION=00`) |
| 009 | `0x21` | Vcore | `0x56` | **0.688 V** (`86 * 0.008`) |
| 00a | `0x23` | 3.3VCC | `0xd1` | **3.344 V** (`209 * 0.016`) |
| 00b | `0x22` | 12V | `0xe5` | **12.137 V** (`229 * 0.053`) |
| 00c | `0x24` | VDIMM | `0xbe` | **1.520 V** (`190 * 0.008`) |
| 00d | `0x25` | 5VCC | `0x9e` | **5.056 V** (`158 * 0.032`) |
| 00e | `0x26` | -12V | `0xb7` | **-12.148 V** (`((194 * 183) + (-476 * 100)) * 0.001`) |
| 00f | `0x50` | VBAT | `0xc4` | **3.136 V** (`196 * 0.016`) |
| 010 | `0x4f` | VSB | `0xd2` | **3.360 V** (`210 * 0.016`) |
| 011 | `0x27` | AVCC | `0xd2` | **3.360 V** (`210 * 0.016`) |
| 012 | `0x51` | Chassis Intru | `0x00` | OK / Clear |

### 2.3 Legacy SSH Connection Command
Port 22 runs `SSH-2.0-dropbear_2013.60`, which requires legacy KEX, host key, and HMAC options (note: ATEN SSH drops into the SMASH CLP shell, not Linux bash):
```bash
ssh -o KexAlgorithms=+diffie-hellman-group14-sha1 -o HostKeyAlgorithms=+ssh-rsa -o PubkeyAcceptedAlgorithms=+ssh-rsa -o MACs=+hmac-sha1 ADMIN@192.168.1.12
```

---

## 3. Stock Flash Layout & Decoded `SDRBlock.NCT6776F.X9SCM`

### 3.1 Stock 16 MiB SPI Flash Partition Map (`SMT_X9_352.bin`)
| Offset Range | Size | Stock MTD Name | Contents |
|---|---|---|---|
| `0x000000–0x03ffff` | 256 KB | `bootloader` | `WPCM450 Boot Loader [ Version:1.0.14 ]` (code `0x0–0xffff`) |
| `0x040000–0x17ffff` | 1280 KB | `nvram` | JFFS2 (`/nv`) |
| `0x180000–0x97ffff` | 8192 KB | `1stFS` | CRAMFS rootfs (`0x180000..0x91a000`, ATEN footer `0x91ffec`) |
| `0x980000–0xb7ffff` | 2048 KB | `kernel` | ZIP-compressed `kernel.bin` (`0x113394` B, load/exec `0x8000`, footer `0xa9ffec`) |
| `0xb80000–0xf7ffff` | 4096 KB | `2ndFS` | CRAMFS web UI (`/web`, `0xb80000..0xdc5000`, footer `0xdcffec`) |

*(Note: `platform_X9SCM.xml` and `platform_X9SCM_II.xml` are identical except `PdtID`: `0x0624` for X9SCM vs `0x0640` for X9SCM/L-II.)*

### 3.2 Complete Decoded SDR Table + NCT6776F Register Map
Derived from `SDRBlock.NCT6776F.X9SCM` (21 records) cross-referenced with `NCT6776F_ProbeTable` (`libutility.so` @ `0xabd94`):

| Sensor Num | Name | SDR Type / SensorType | I2C Bus | 7-bit Addr | NCT6776F Bank | NCT6776F Reg | Scale (`M, B, Rexp, Bexp`) | Thresholds (UNR/UC/UNC / LNR/LC/LNC raw) |
|---|---|---|---|---|---|---|---|---|
| `0x11` | System Temp | Full / `0x01` Temp | 2 | `0x2c` | 2 | `0x50` | `1, 0, 0, 0` | `90, 85, 80 / -9, -7, -5` °C |
| `0x10` | Peripheral Temp | Full / `0x01` Temp | 2 | `0x2c` | 0 | `0x27` | `1, 0, 0, 0` | `90, 85, 80 / -9, -7, -5` °C |
| `0x12` | CPU Temp | Full / `0xc0` OEM | 2 | `0x2c` | 7 | `0x17`/`0x18` | Discrete/PECI | `—` |
| `0x41` | FAN 1 | Full / `0x04` Fan | 2 | `0x2c` | 6 | `0x34`/`0x35` | `75, 0, 0, 0` | `255, 254, 253 / 4, 6, 8` |
| `0x42` | FAN 2 | Full / `0x04` Fan | 2 | `0x2c` | 6 | `0x36`/`0x37` | `75, 0, 0, 0` | `255, 254, 253 / 4, 6, 8` |
| `0x43` | FAN 3 | Full / `0x04` Fan | 2 | `0x2c` | 6 | `0x38`/`0x39` | `75, 0, 0, 0` | `255, 254, 253 / 4, 6, 8` |
| `0x44` | FAN 4 | Full / `0x04` Fan | 2 | `0x2c` | 6 | `0x32`/`0x33` | `75, 0, 0, 0` | `255, 254, 253 / 4, 6, 8` |
| `0x45` | FAN A | Full / `0x04` Fan | 2 | `0x2c` | 6 | `0x30`/`0x31` | `75, 0, 0, 0` | `255, 254, 253 / 4, 6, 8` |
| `0x21` | Vcore | Full / `0x02` Volt | 2 | `0x2c` | 0 | `0x20` | `8, 0, -3, 0` | `194, 190, 186 / 60, 64, 68` |
| `0x22` | 12V | Full / `0x02` Volt | 2 | `0x2c` | 0 | `0x21` | `53, 0, -3, 0` | `251, 249, 247 / 198, 200, 202` |
| `0x23` | 3.3VCC | Full / `0x02` Volt | 2 | `0x2c` | 0 | `0x23` | `16, 0, -3, 0` | `232, 228, 224 / 176, 180, 184` |
| `0x24` | VDIMM | Full / `0x02` Volt | 2 | `0x2c` | 0 | `0x24` | `8, 0, -3, 0` | `224, 222, 220 / 144, 152, 160` |
| `0x25` | 5VCC | Full / `0x02` Volt | 2 | `0x2c` | 0 | `0x25` | `32, 0, -3, 0` | `176, 175, 167 / 128, 135, 143` |
| `0x26` | -12V | Full / `0x02` Volt | 2 | `0x2c` | 0 | `0x26` | `194, -476, -3, 2` | `191, 190, 189 / 174, 175, 176` |
| `0x27` | AVCC | Full / `0x02` Volt | 2 | `0x2c` | 0 | `0x22` | `16, 0, -3, 0` | `232, 228, 224 / 176, 180, 184` |
| `0x4f` | VSB | Full / `0x02` Volt | 2 | `0x2c` | 5 | `0x50` | `16, 0, -3, 0` | `232, 228, 224 / 176, 180, 184` |
| `0x50` | VBAT | Full / `0x02` Volt | 2 | `0x2c` | 5 | `0x51` | `16, 0, -3, 0` | `232, 228, 224 / 176, 180, 184` |
| `0x51` | Chassis Intru | Full / `0x05` PhysSec | 2 | `0x2c` | 0 | `0x42` (bit 4) | Discrete | `—` |
| `0x55` | PS Status | Full / `0x08` Power | — | — | — | — | Discrete (stub/PSU) | `—` |
| — | `BMC FRU` | `0x11` FRU Locator | — | `0x20` | — | — | FRU ID 0 | `—` |
| — | `ATEN BMC` | `0x12` MC Locator | — | `0x20` | — | — | Slave `0x20` | `—` |

---

## 4. Reverse-Engineered Peripheral Register & IRQ Map

Verified via `kernel.bin` `map_desc` (`0xf0000000 -> 0xb8002000`, `0xf0010000 -> 0xb0000000`, `0xf0020000 -> 0xb0010000`, `0xf0030000 -> 0xb8000000`) and `@rea` Ghidra decompilation of the `.ko` drivers:

| Peripheral | Physical MMIO Base | Size | IRQ(s) | Source Module & Key Details |
|---|---|---|---|---|
| **GCR / CLK** | `0xb0000000` / `0xb0000200` | `0x1000` | — | `gpiodrv.ko` (`SGCRBA`), `i2c.ko`, `hermon_adc_drv.ko` |
| **EMC0 (Dedicated NIC)** | `0xb0002000` | `0x1000` | RX `15`, TX `16` | `eth_wpcm450mac.ko`; RMII PHY scan `0..31`, RTL8201N (`0x0000:0x8201`) / RTL8201FN (`0x001c:0xc816`) |
| **EMC1 (NC-SI Shared)** | `0xb0003000` | `0x1000` | RX `17`, TX `18` | `eth_wpcm450mac.ko`; `ChannelNum1=1` in `platform_X9SCM.xml` |
| **PECI** | `0xb8000200` | `0x1000` | `6` | `peci_drv.ko`; `PECIBA` |
| **AIC (IRQ Ctrl)** | `0xb8002000` | `0x1000` | — | `kernel.bin` `map_desc`; `eth_wpcm450mac.ko` |
| **GPIO / Pinctrl** | `0xb8003000` | `0x1000` | `2, 3, 4, 5` | `gpiodrv.ko` (`GPIOBA`); banks 0–7 |
| **MFT0 / MFT1 (Tach)** | `0xb8004000` / `0xb8005000` | `0x1000` ea | `24`, `25` | `techometer_drv.ko` (`MFT_IRQ = {24, 25}`) |
| **SMB / I2C 0..2** | `0xb8006000`, `0xb8006100`, `0xb8006200` | `0x100` ea | `26` (shared) | `i2c.ko` (`I2C_012 ISR`); `IPSRST` bits `6, 7, 8` |
| **SMB / I2C 3..5** | `0xb8006300`, `0xb8006400`, `0xb8006500` | `0x100` ea | `23, 27, 29` | `i2c.ko` (`I2C_3/4/5 ISR`); `IPSRST` bits `0, 1, 2` |
| **KCS / LPC / POST** | `0xb8008000` | `0x1000` | `9` | `kcs_drv.ko` (`lpcIrq = 9`); `platform_X9SCM.xml` KCS ports `0xCA2`/`0xCA3` |
| **ADC** | `0xb8009000` | `0x1000` | `31` | `hermon_adc_drv.ko`; clock reg `0xb0000208` |
| **FIU (SPI NOR)** | `0xc8000000` (ctrl) / `0xc0000000` (mem) | `0x1000` / `64M` | — | `spiflash_bios.ko` (`HW_FIU_BA`); `CS0`=BMC flash (`MX25L12805D`), **`CS3` (`SPISelect=3`, `SCS3#` pin 34, `MFSEL1` bit 5 = `0`)**=Host BIOS flash via `74CBTLV3125` |

---

## 5. Reverse-Engineered X9SCM-F GPIO & I2C Topology

From `gpiodrv.ko` (`GPIOSetup`), `libutility.so`, and `spiflash_bios.ko`, the ATEN 32-bit GPIO descriptor encodes:
`bank = (val >> 28)` (with `0xe0..0xef` → bank 0, `0x70..0x71` → bank 6 pin `16 + (val>>24 & 0xf)`), `pin = (val >> 24) & 0xf`, `dir_out = (val >> 23) & 1`, `val_init = (val >> 22) & 1`.

| WPCM450 GPIO | Raw Code(s) | Direction / Active | Function on X9SCM-F | Status |
|---|---|---|---|---|
| `gpio0` pin `1` (GPIO1) | `0xe1c00000` / `0xe1800000` | Output, Active-LOW | `host-reset-control-n` (50 ms low pulse for hard reset) | **RE-confirmed** (`PltCHASSIS_PowerInit`, `CHASSISControl`) |
| `gpio0` pin `7` (GPIO7) | `0x07900000` | Input | Overheat input checked on non-excluded X9 boards (`SMC_X9_GPIO7_OVT_Control`; X9SCM `0x0624` not in skip list) | **RE-confirmed** (`libutility.so`) |
| `gpio0` pin `11` (GPIO11) | `0xeb000000` (ISR `0xb`) | Input, Active-HIGH | `power-chassis-good` (reads `1` when host ON; `0` in S5; triggers `PowerGoodInt`) | **Live-verified** (`X7SB3_CHASSIS_PowerStatus` + `gpioget`) |
| `gpio0` pin `12` (GPIO12) | `0xecc00000` / `0xec800000` | Output, Active-LOW | `power-chassis-control-n` (`500 ms` low pulse = power on / ACPI soft-off; `<=5.5 s` held low = force-off) | **Live-verified** (`bmc-power` + `PltCHASSIS_PowerInit`) |
| `gpio0` pin `13` (GPIO13) | ISR `0xd` | Input | `host-reset-in` (`ResetInInt`) | **Live-verified** |
| `gpio0` pin `14` (GPIO14) | ISR `0xe` | Input | `uid-button` (`X9_UIDControl`, active-high button) | **Live-verified** (`gpio-keys`) |
| `gpio1` pin `4` (GPIO20) | `0x14c00000` | Output, Active-LOW | `led-heartbeat` | **Live-verified** |
| `gpio1` pin `6` (GPIO22) | `0x16800000` / `0x16c00000` | Output, Active-LOW | `host-nmi-n` (`X7SB3_CHASSIS_PulseDiagnosticInterrupt`, `20 ms`–`200 ms` pulse) | **RE-confirmed** (`libutility.so`) |
| `gpio1` pin `7` (GPIO23) | `0x17800000` / `0x17c00000` | Output, Active-HIGH | `led-uid` (`PltEnableUID` / `PltDisableUID` / `X9_UIDControl`) | **Live-verified** |
| `gpio4` pin `0` (GPIO64) | `0x40800000` / `0x40c00000` | Output, Active-LOW | `bios-spi-mux-bmc-en-n` (switches `74CBTLV3125` bus mux from Host PCH to **FIU `CS3`**, `MFSEL1` bit 5 = `0`, `MFSEL2` bit 0 = `0`) | **RE- & Register-verified** (`spiflash_bios.ko` + `libupdate.so` + `gpiodrv.ko`) |
| `gpio5` pin `1` (GPIO81) | `0x51000000` | Input, Active-HIGH | `hwm-i2c-ready` (reads `0` on `buildroot-bmc`; board gates NCT6776F HWM I2C power on `power-chassis-good` S0/S3) | **Live-verified** (`i2cdetect -y 2` empty when `power=off`, responds when `power=on`) |
| `gpio5` pin `3` (GPIO83) | `0x53800000` / `0x53c00000` | Output, Active-LOW | `led-overheat` (solid ON Overheat `>=80 °C`, `1 Hz` blink Fan Fail) | **Live-verified** (`FPSetLED` + `bmc-fan`) |
| **I2C Bus 2 (`smb2`, `0xb8006200`)** | `bus=0x02`, `0x58`/`0x5a` (`0x2c`/`0x2d`) | — | **Nuvoton NCT6776F** HWM/sensors (`0x2c` stock AMI; **`0x2d` under Coreboot**; `temp2_type=4` required for `System Temp` thermistor) | **Live-verified** (`0x4f=0xa3`, `0x58=0xc1`) |
| **Note (`0x7d800000`)** | `X7SB3_CHASSIS_PowerDown` | — | Used on `0x435..0x46e` / `0xbe11` / `0xce11` boards, **not** `X9SCM-F` (`0x0624`) | **RE-confirmed** (`libutility.so`) |
| **UART0 Debug Pads** | — | — | `115200 8N1` BMC console | **Needs hardware verification** (likely unpopulated resistors like R1247/R1162 on X9SCi-LN4F) |

---

## 6. Draft Device Tree Skeleton (`nuvoton-wpcm450-supermicro-x9scm-f.dts`)

Key deltas from mainline `arch/arm/boot/dts/nuvoton/nuvoton-wpcm450-supermicro-x9sci-ln4f.dts`:
```dts
/dts-v1/;

/* Last 16 MiB dedicated to integrated 2D/VGA core */
/memreserve/ 0x07000000 0x01000000;

#include "nuvoton-wpcm450.dtsi"
#include <dt-bindings/input/linux-event-codes.h>
#include <dt-bindings/gpio/gpio.h>

/ {
	model = "Supermicro X9SCM-F BMC";
	compatible = "supermicro,x9scm-f-bmc", "nuvoton,wpcm450";

	aliases {
		serial0 = &serial0;
		serial1 = &serial1;
	};

	chosen {
		stdout-path = "serial0:115200n8";
	};

	memory@0 {
		device_type = "memory";
		reg = <0 0x08000000>; /* 128 MiB */
	};

	gpio-keys {
		compatible = "gpio-keys";
		pinctrl-names = "default";
		pinctrl-0 = <&key_pins>;

		button-uid {
			label = "UID button";
			linux,code = <KEY_HOME>;
			gpios = <&gpio0 14 GPIO_ACTIVE_HIGH>;
		};
	};

	gpio-leds {
		compatible = "gpio-leds";
		pinctrl-names = "default";
		pinctrl-0 = <&led_pins>;

		led-uid {
			label = "UID";
			gpios = <&gpio1 7 GPIO_ACTIVE_HIGH>;
		};

		led-heartbeat {
			label = "heartbeat";
			gpios = <&gpio1 4 GPIO_ACTIVE_LOW>;
		};

		led-overheat {
			label = "overheat";
			gpios = <&gpio5 3 GPIO_ACTIVE_LOW>;
		};
	};
};

&fiu {
	status = "okay";

	flash@0 {
		reg = <0>;
		compatible = "jedec,spi-nor";
	};
	/* Optional Phase 2+: flash@1 (8 MiB host BIOS SPI, gated by gpio4.0) */
};

&gpio0 {
	gpio-line-names =
		/* 0 */ "", "host-reset-control-n", "", "", "", "", "", "",
		/* 8 */ "", "", "", "power-chassis-good", "power-chassis-control-n", "host-reset-in", "uid-button", "";
};

&gpio1 {
	gpio-line-names =
		/* 0 */ "", "", "", "", "led-heartbeat", "", "host-nmi-n", "led-uid",
		/* 8 */ "", "", "", "", "", "", "", "";
};

&gpio4 {
	gpio-line-names =
		/* 0 */ "bios-spi-mux-bmc-en-n", "", "", "", "", "", "", "",
		/* 8 */ "", "", "", "", "", "", "", "";
};

&gpio5 {
	gpio-line-names =
		/* 0 */ "", "hwm-i2c-ready", "", "led-overheat", "", "", "", "",
		/* 8 */ "", "", "", "", "", "", "", "";
};

/* Out-of-tree nodes from neuschaefer/linux (wpcm-eth, wpcm-i2c) + Phase 2 KCS/USB/VCD:
 * - &emc0 (0xb0002000, IRQ 15/16) -> RMII PHY RTL8201N
 * - &smb2 (0xb8006200, IRQ 26)    -> NCT6776F @ 0x2c
 * - &kcs  (0xb8008000, IRQ 9)     -> LPC KCS 0xca2/0xca3
 * - &udc0 (0xb0005000, IRQ 20)    -> ChipIdea UDC (Virtual Mass Storage / ISO)
 * - &udc1 (0xb0006000, IRQ 21)    -> ChipIdea UDC (USB HID Keyboard/Mouse)
 * - &vcd  (0xb0018000, IRQ 22) + GFXI (0xb8000300) + Bitmap (0xb0010000) -> HTML5 KVM
 */
&serial0 { status = "okay"; }; /* Debug UART */
&serial1 { status = "okay"; }; /* Host SOL -> ttyS2 */
```

---

## 7. Next-Step Hardware & Decision Checklist

Before moving to **Phase 1 (Linux 6.x RAM-boot)**:
1. **Inspect PCB around WPCM450:**
   * Read the exact part number and package of the **16 MiB BMC SPI NOR IC** (**SOIC-8 208-mil** vs **SOIC-16 300-mil**) and the **RTL8201** PHY suffix.
   * Locate **WPCM450 `UART0` TX/RX pads** (check unpopulated resistors near the BMC, similar to `R1247`/`R1162` on X9SCi-LN4F) and verify `115200 8N1` output from `WPCM450 Boot Loader [ Version:1.0.14 ]`.
2. **Take Full External SPI Backups:**
   * Dump the live **16 MiB BMC flash** (preserves `/nv` MAC addresses and factory config) and **8 MiB host BIOS flash** before modifying anything.
3. **Target BMC Userspace Stack (`new-bmc`):**
   * **Custom Buildroot Linux 6.x (`new-bmc/`)** chosen to fit `100–112 MiB` RAM and the `16 MiB` SPI NOR flash while supporting SOL, clean USB ConfigFS ISO mount/HID, sensors/IPMI, and Phase 2 VCD HTML5 KVM.

---

## 8. Step A RE Findings: Video Capture (VCD/GFXI) & USB 2.0 UDC (`@rea`)

Static reverse engineering of stock `1stfs` modules (`vcddev.ko`, `ikvm_vmass.ko`, `usb_hid.ko`) and userspace `ikvmserver` via `@rea` establishes the complete hardware map required for Linux 6.x **`new-bmc`** HTML5 KVM and USB ISO/HID gadgets:

### 8.1 USB 2.0 Device Controllers (`ikvm_vmass.ko`, `usb_hid.ko`)

Both shipped USB gadget modules implement the **ChipIdea `vusb20` (ARC/HSUSB) high-speed device controller** register layout (`+0x100` CAPLENGTH/DCCPARAMS, `+0x140` USBCMD, `+0x144` USBSTS, `+0x148` USBINTR, `+0x154` DEVICEADDR, `+0x158` ENDPTLISTADDR, `+0x184` PORTSC, `+0x1a8` USBMODE, `+0x1ac` ENDPTSETUPSTAT):

| Controller | Device ID (`_usb*_device_init`) | Physical MMIO | IRQ | Stock Module / Role | Mainline Linux 6.x Target |
| :--- | :--- | :--- | :--- | :--- | :--- |
| **USB UDC 0 (`vusb0`)** | `2` (`8` endpoints) | `0xb0005000` (`0xf00151xx`) | `20` (`0x14`) | `ikvm_vmass.ko` (`/dev/scull*` ISO/floppy virtual media) | `ci_hdrc_npcm` + ConfigFS `mass_storage` (clean read-only CD-ROM ISO) |
| **USB UDC 1 (`vusb1`)** | `1` (`2` endpoints) | `0xb0006000` (`0xf00161xx`) | `21` (`0x15`) | `usb_hid.ko` (`/dev/keyboard`, `/dev/mouse`; live `lsusb`: `0557:2221` 12M 2-IF HID on `00:1a.0` RMH Port 2) | `ci_hdrc_npcm` + ConfigFS `hid` (USB keyboard + absolute/relative mouse) |

* **Clock & Pinmux Setup (`_usb20_dci_vusb20_chip_initialize`):**
  * `GCR+0x0c` (`0xb000000c`) `|= 0x800000`
  * `GCR+0x3c` (`0xb000003c`) `|= 0x6000`
  * `CLK+0x04` (`0xb0000204`) `&= ~0x80` (IPRST1 USB device reset release / clock gate)
* **Mainline Delta (`drivers/usb/chipidea/ci_hdrc_npcm.c`):** Directly reusable for WPCM450 by binding `ci_hdrc` at `0xb0005000` (IRQ `20`) and `0xb0006000` (IRQ `21`) with `dr_mode = "peripheral"` and the WPCM450 GCR/CLK bits above (replaces both legacy `ikvm_vmass.ko` and `usb_hid.ko` with standard Linux ConfigFS gadgets).

### 8.2 Video Capture & Graphics Engine (`vcddev.ko`, `ikvmserver`)

| Block | Physical MMIO | VA (Stock Kernel/User) | IRQ | Verified Registers & Purpose |
| :--- | :--- | :--- | :--- | :--- |
| **VCD (Video Capture & Diff)** | `0xb0018000` | `0xf0028000` | `22` (`0x16`) | `+0x08` = `0xfe00fe00` (presence check), `+0x0c` = `(w & 0x7ff)<<16 \| (h & 0x7ff)` (max `1280x1024` / `0x7ff07ff` reset), `+0x14` `VCD_MODE` (color mode bits `[5:4]`: `0x00`/`0x10`/`0x20`/`0x30`, `0x401` enable), `+0x18` `VCD_CMD` (`2` = capture), `+0x1c` `VCD_STAT` (bit 0 done, `0xffffffff` ack), `+0x20` IRQ mask, `+0x24` LUT/FB cfg, `+0x30..+0x58` capture offsets |
| **VCD 16x16 Diff Bitmap / GFX Aperture** | `0xb0010000` | `0xf0020000` | — | 16x16 tile change bitmask polled in `ikvmserver` (`FUN_0000c4c4`) |
| **GFXI (Graphics Core Info)** | `0xb8000300` | `0xf0030300` | — | `+0x00` `DISPST` (`0x80` digital vs `0x86` text mode), `+0x10`, `+0x14`, `+0x20`/`+0x24` pixel/line counters, `+0x44..+0x70` timings |
| **GCR Video Bits (`0xb0000000`)** | `0xb0000000` | `0xf0010000` | — | `+0x0c &= ~0x08000000`, `+0x3c &= ~0x300` (GFXCKSEL) / bit 17 (`rev < 8`), `+0x60 \|= 0x60` (`rev >= 8`, read from `GCR+0x00 >> 24`) |

* **Key Architectural Finding — No Hardware ECE (JPEG) Engine:** Neither `vcddev.ko` nor `ikvmserver` touches an NPCM7xx/8xx ECE JPEG engine (`0xb0020000` / `0xf0030000` is absent). `ikvmserver` captures changed 16x16 tiles using the VCD diff bitmap and encodes/sends tiles in software.
* **Mainline Delta (`drivers/media/platform/nuvoton/npcm-video.c`):** Upstream `npcm-video.c` requires a `"nuvoton,npcm750-ece"` phandle at probe time. For `new-bmc` on WPCM450, our Linux 6.x kernel patch adds a WPCM450 VCD/GFXI mode (or makes ECE optional in `npcm-video.c`) so VCD captures frames into V4L2/mmap buffers and lightweight software JPEG/Zlib encoding feeds the HTML5 noVNC WebSocket stream.

---

## 9. Live BMC I2C Bus Scan & Complete Peripheral Audit

Verified live against the running BMC (`192.168.1.25`, KCS from `192.168.1.17`) and cross-checked with an exhaustive static sweep of `1stfs` modules and userland libraries (`libutility.so`, `libgpio.so`, `libuart.so`):

### 9.1 Live Read-Only I2C Bus Scan (`smb0..smb5`, `0x08..0x77`)

Scanned via standard IPMI `Master Write-Read` (`NetFn 0x06`, `Cmd 0x52`, private bus IDs `0x01..0x0b`, 1-byte read, zero write bytes; saved in `re/live_i2c_scan.txt`):

| WPCM450 Bus | MMIO Base | IPMI Bus ID | Responding 7-bit Addr(s) | Live Read-Only Identification |
|---|---|---|---|---|
| **I2C 0 (`smb0`)** | `0xb8006000` | `0x01` | None (`0x08..0x77`) | Unused / no responding slave |
| **I2C 1 (`smb1`)** | `0xb8006100` | `0x03` | None (`0x08..0x77`) | Unused / no responding slave |
| **I2C 2 (`smb2`)** | `0xb8006200` | `0x05` | **`0x2c`** (8-bit `0x58`) | **Nuvoton NCT6776F HWM** (`reg 0x4e=0x00`, `0x4f=0xa3`, `0x58=0xc1`) |
| **I2C 3 (`smb3`)** | `0xb8006300` | `0x07` | None (`0x08..0x77`) | Unused (slot/backplane SMBus unused on X9SCM-F) |
| **I2C 4 (`smb4`)** | `0xb8006400` | `0x09` | None (`0x08..0x77`) | Unused (IPMB channel 0 unused here) |
| **I2C 5 (`smb5`)** | `0xb8006500` | `0x0b` | None (`0x08..0x77`) | Unused (IPMB channel 5 unused here) |

* **EEPROM / FRU / SDR / Fan Mode Check (Live):** `NVRAM_Shm` (`platform_X9SCM.xml` `<NVRAMTbl> APIType="1"`) stores FRU/SEL/SDR/PS in BMC SPI flash (`/nv`), not on an external I2C EEPROM. Live `ipmitool raw 0x30 0x45 0x00` returned `00` (Standard fan mode).

### 9.2 Additional Stock Modules, UART/SOL Mux, & Finalized X9SCM-F GPIO List

* **Watchdog (`wdt_drv.ko`):** Timer/WDT MMIO `0xb800101c` (`WTCR`, VA `0xf003101c`).
* **UART0 / UART1 / SOL MUX (`uart_drv.ko`, `libuart.so`):** `UART_IRQ = {7, 8}`; `init_uart_module` sets `GCR+0x0c |= 0xc00` (`MFSEL1` UART pinmux); `PltUART_SetSerialPortMode` writes `GCR+0x38` (`0xb0000038`, `SPSWC[1:0] = param_2 - 1`) to switch WPCM450 UART1 onto host COM3 (`ControlCode="3"` in `platform_X9SCM.xml`, mapped at x86 `0x3e8` IRQ `10` / Linux `/dev/ttyS2`).
* **Watch-out on `InitGPIOHandlerTbl` (`libutility.so`) for `PdtID = 0x0624` (`X9SCM-F`):** Tracing `InitGPIOHandlerTbl` and `Is12VProtectionEnable` confirms that for `0x0624` the handler setup terminates before adding `PowerOnInt` (`gpio0.4`), `PCHHOT_ISR` (`gpio0.5`), `CPU_ERR_ISR*` (`gpio0.6`, `gpio1.8`, `gpio1.9`), or `CPLD_ISR` (`gpio0.8`).
* **Newly Confirmed GPIO — `gpio5.3` (`led-overheat` / FP Fault LED):** `FPSetLED` (`0x6e294`) and `FPLedTimerFunc` drive `0x53800000` (ON/low) / `0x53c00000` (OFF/high) for NCT6776F (`hwmonitor_type == 3`): solid ON on Overheat, `1 Hz` blink on Fan Fail, `0.25 Hz` blink on Power Fail.
* **Remaining Live-Only Pinmux Audit:** `SMASH-CLP v1.04` SSH does not expose raw register dumps, so reading live `GCR+0x0c`/`0x10` (`MFSEL1`/`MFSEL2`) and GPIO direction latches (`0xb8003000`) directly is deferred cleanly to Phase 1 `new-bmc` RAM-boot over `UART0`.

### 9.3 Live Hardware Fact-Check Matrix (`192.168.1.17` & Live BMC)

| Document Claim | Live Hardware Probe | Result & Fix Applied |
|---|---|---|
| Host SPI chip, IFD locks, BIOS lock | `flashrom -p internal -c "W25Q64BV/W25Q64CV/W25Q64FV" --ifd` | Confirmed `Winbond W25Q64BV/CV/FV` (`8192 KiB`), `FLMSTR1=0x1a1b0000` (`fd` RO, `gbe` RW, `me` locked, `bios` RW), `BIOS_CNTL=0x08` (`BLE=0`), zero `PR0..PR4` locks |
| `gbe.bin` MAC (`enp0s25`) & bank layout | `ip link` + `ethtool -e enp0s25` + `live_gbe.bin` | **Fixed:** `0c:c4:7a:47:4c:54` is discrete `eno1`; `0c:c4:7a:47:4c:55` is PCH 82579LM (`enp0s25`) using 64 KiB Bank 1 `0x10000` (`w3f=0x86c2`, `sum=0xbaba`). Replaced `coreboot-x9scm-f/blobs/gbe.bin` with `live_gbe.bin` & rebuilt `coreboot.rom` |
| SuperIOs, LPC decode & KCS/SOL ports | `/dev/port` + `setpci -s 00:1f.0 84..90.l` + `/proc/ioports` + `ipmitool sol activate` | Confirmed NCT6776F `0xc333` (`HWM=0x0a30`), WPCM450 `SID=0x1a` (`COM3=0x03e8` IRQ `10`, `KCS=0x0ca2/0x0ca3`), `GEN1..4_DEC`, bidirectional SOL on `ttyS2` |
| Matrox VRAM reservation | `lspci -vv -s 05:03.0` | Confirmed `102b:0532` (Subsystem `15d9:0624`) `BAR0 = 0xde000000` (**16 MiB**) |
| BMC USB HID gadget topology | `lsusb -t` / `lsusb` on host | Confirmed `0557:2221` 12M 2-interface HID device on host `00:1a.0` RMH Port 2 |
| IPMI SDR scales & thresholds | `sudo ipmitool sensor` | All 18 active SDRs & thresholds matched `SDRBlock.NCT6776F.X9SCM` |
| Host SMBus & BMC I2C slaves | `/sys/bus/i2c/devices` + IPMI `0x06 0x52` scan | Host `i801_smbus` has 4× DIMM SPDs (`0x50..0x53`) + `jc42` (`0x18..0x1b`); BMC `smb2` has only NCT6776F (`0x2c`), zero slaves on `smb0,1,3,4,5` |
| BMC LAN IP assignment | `ipmitool lan print 1` | Clarified BMC uses **DHCP** (`0c:c4:7a:47:49:d2` observed on both `.12` and `.25`) |

---

## 10. Live `UART0` + `new-bmc` Linux `6.9.0-rc1` Verification & 16 MiB SPI Backup (2026-12-15)

* **BMC `UART0` & Bootloader Probe (`115200 8N1`):**
  * `WPCM450 Boot Loader [ Version:1.0.14 ]`, `HardCoded CPU: 180 MHz` (`178.58 BogoMIPS`), SDRAM `0x8000000` (`128 MiB`), SPI Flash `0x1000000` (`16 MiB`) identified on silicon as Macronix **`MX25L12805D`**.
  * Dedicated NIC confirmed: `EMC1 OK`, `PHYAD = 5`, **`RTL8201N`**, `100MB - Full Duplex`.
  * OEM GPIO init observed at boot: `Port:2 Pin:2 Dir:1 Value:1` (`gpio2.2`).
* **Full 16 MiB Live SPI NOR Backup (`live_bmc_mx25l12805d_16m.bin`):**
  * Captured read-only from RAM-booted `new-bmc` (`/dev/mtd0`, `16,777,216` bytes) across two LAN passes + on-BMC `sha256sum` + Windows `Get-FileHash`:
  * **SHA-256:** `9c3dd3828ff285be64967509ff04b15f6629f36c4367f506bcdbee8ff0ebdf5b`
  * Region comparison vs [`SMT_X9_352.bin`](file:///c:/Users/Sanjay/Documents/AI%20Projects/x9scm-f/BMC/SMT_X9_352.bin) (see [`live_bmc_backup_analysis.md`](file:///c:/Users/Sanjay/Documents/AI%20Projects/x9scm-f/live-dumps/live_bmc_backup_analysis.md)): `bootloader` (`0x000000–0x00ffff`), `kernel`, `2ndfs`, and `tail_512k` (`0xf80000–0xffffff`, 100% `0xFF`) are bit-identical; `nvram` (`0x040000–0x17ffff`, 64 KiB JFFS2 erase blocks) holds all 43 runtime config/FRU/SDR/SEL files and board identity (`/platform.conf`: `624 7 2 c c4 7a 47 4c 54`).
* **`new-bmc` Linux `6.9.0-rc1` Verified Subsystems (`new_bmc_live_diag.txt`):**
  * Confirmed live: `wpcm450-aic`, `npcm7xx-timer1`, `b0000200.clock-controller`, `b8003000.pinctrl` (`gpiochip0..7`), `gpio-keys`, `gpio-leds`, `ttyS0`/`ttyS1`, FIU `spi0.0` (`MX25L12805D`, `64 KiB` erase blocks via `# CONFIG_MTD_SPI_NOR_USE_4K_SECTORS is not set`), `eth0` (`RTL8201N`, factory MAC `0c:c4:7a:47:49:d2`, DHCP `192.168.1.12`), `eth1` (NCSI), `b800101c.watchdog` (probed; `S15watchdog` kept in safe standby pending WPCM450 `WTIS` calibration), `b8008000.kcs1..3` (`/dev/ipmi-kcs1..3`), Port `0x80` snooping (`BPCGEN=0x10`), and patched `b8000200.peci-controller` (`peci-0`).
  * **Verified Power/Reset Control (`bmc-power` + `S16power-init` + `S70httpd`):**
    * `power-chassis-good` (`gpio0.11` = `0` in S5), `power-chassis-control-n` (`gpio0.12`, `500 ms` LOW pulse for on/ACPI soft-off, `<= 5.5 s` polled LOW hold for force-off), `host-reset-control-n` (`gpio0.1`, `500 ms` LOW pulse), `host-reset-in` (`gpio0.13`), `host-nmi-n` (`gpio1.6`, `200 ms` LOW pulse).
    * BusyBox `httpd` + CGI API live-verified (`http://192.168.1.12/index.html` HTTP `200 OK`, `/cgi-bin/api?action=status` returning valid JSON).
  * **Verified WPCM450 I2C/SMBus (`i2c-wpcm450` + `AIC_GEN` Fix):**
    * Upstream `irq-wpcm450-aic.c` left `AIC_GEN` (`0xb8002084`) unconfigured (`0`), blocking `SMB2` from AIC IRQ `26`; adding `0004-irqchip-wpcm450-aic-enable-i2c-group.patch` (`AIC_GEN |= 0x4c000000` for `SMB0/1/2`) resolved the `-110` timeout (`AIC_GEN=0x4C000000`, `MFSEL1=0x0401F338`, `226` real interrupts on `b8006200.i2c` during `i2cdetect -y 2` with fast clean NACK while host is off and `hwm-i2c-ready gpio5.1 == 0`).
  * **Verified Host BIOS SPI Mux (`bmc-bios-flash id`):**
    * Read-only probe cleanly switched `gpio4.0` (`bios-spi-mux-bmc-en-n`) and restored `host` ownership (`MUX_AFTER=host`); `spi0.1` returned `00 00 00` while host is powered off in S5 standby (`NCT6776F` + `W25Q64` standby/power-rail behavior ready to verify on host power-on).
  * **Verified Phase 2 USB 2.0 UDC0/UDC1 (`ci_hdrc_npcm`), EMC BH Fix & Web UI ([`new_bmc_phase2_diag.txt`](file:///c:/Users/Sanjay/Documents/AI%20Projects/x9scm-f/live-dumps/new_bmc_phase2_diag.txt)):**
    * **USB Gadgets Bound on Silicon:** `npcm_udc` probed both controllers (`flags=0x43000`, `GCR+0x0c=0x0481F338`, `GCR+0x3c=0x0000636E`), registering `ci_hdrc.0` (`b0005000.usb`, `DCCPARAMS=0x00000088`, `PORTSC1=0x10000885`, IRQ `20`) -> `newbmc_vmass` (`0557:2412` CD-ROM) and `ci_hdrc.1` (`b0006000.usb`, `DCCPARAMS=0x00000083`, `PORTSC1=0xE0000000`, IRQ `21`) -> `newbmc_hid` (`0557:2221` 2-IF Boot Keyboard `/dev/hidg0` + Absolute Mouse `/dev/hidg1` with `no_out_endpoint=1`).
    * **WPCM450 `udc1` `OP_PORTSC` Quirk:** Writing `OP_PORTSC` (`0xb0006184`, reset value `0xE0000000` serial FS PHY) stalls the ARM926 AHB bus on `udc1`; fixed by setting `CI_HDRC_OVERRIDE_PHY_CONTROL` for `nuvoton,wpcm450-udc` in `0005-usb-chipidea-npcm-add-wpcm450-udc-support.patch` (`usb-nop-xceiv` PHYs in DT + `CONFIG_NOP_USB_XCEIV=y`) and omitting `maximum-speed = "full-speed";` on `udc1`.
    * **Web UI & `nuvoton-emc` Bottom-Half Fix:** `HEAD http://192.168.1.12/` returned `HTTP/1.1 200 OK` (BusyBox `httpd` `CONFIG_FEATURE_HTTPD_BASIC_AUTH=y`), `GET /cgi-bin/api?action=status` returned valid JSON (`udcs: "ci_hdrc.0 ci_hdrc.1 "` + `hid`/`power`), and a 30-request LAN stress test (`10` concurrent + `20` sequential `curl` requests + final `HEAD /`) passed `30/30` HTTP `200` with `NO_OOPS_FOUND` in `dmesg`.
    * **MFT/PWM Pinctrl Excluded Intentionally:** All 5 board fans reside on `NCT6776F` (`i2c2` `0x2c`), and WPCM450 `pwm4` is muxed to `gpio5.3` (`led-overheat`), so `npcm750-pwm-fan` / WPCM450 MFT/PWM pinctrl are left unclaimed.
  * **Verified Phase 3 & Phase 4 VCD/GFXI KVM, PECI, ADC, IPMI LAN & Watchdog Silicon Timing ([`new_bmc_phase3_4_diag.txt`](file:///c:/Users/Sanjay/Documents/AI%20Projects/x9scm-f/live-dumps/new_bmc_phase3_4_diag.txt)):**
    * **PECI Fixed & Verified:** Shrinking `peci-controller@b8000200` in DTS from `0x200` to `0x100` eliminated the `-16` (`-EBUSY`) overlap with GFXI (`0xb8000300`), registering `/sys/bus/peci/devices/peci-0` and `peci-npcm-irq` (`8` IRQs on `wpcm450-aic` `6`).
    * **VCD + GFXI (`/dev/vcd0`, `0008-misc-add-wpcm450-vcd-kvm-driver.patch`):** Probed cleanly (`pdid=0x0a926450`, `3072 KiB` CMA DMA buffer `@ 0x06d00000`, `GCR+0x60=0x00000060`, `VCD+0x08=0xFE00FE00`, `VCD+0x0c=0x07FF07FF`, IRQ `22` `wpcm450-vcd`). Live capture of an active host framebuffer requires host power-on.
    * **HTML5 KVM (`bmc-kvmd` TCP `:5901` + `/kvm.html`):** Verified live RFC 6455 WebSocket upgrade + RFB `003.008` handshake (`640x360`, `"new-bmc X9SCM-F KVM"` standby frame, `23` rects, `921,600` B raw pixel payload) + `HEAD /kvm.html` `200 OK` + `20/20` stress requests (`NO_OOPS_FOUND`).
    * **On-SoC ADC (`b8009000.adc`, `0009-iio-adc-npcm-add-wpcm450-support.patch`):** `NPCM ADC driver probed`, `9` interrupts on IRQ `31` (`NPCM_ADC`), all 8 IIO channels readable (`in_voltage0..7_raw = 559, 380, 379, 378, 1021, 379, 379, 64`).
    * **IPMI-over-LAN (`bmc-ipmid` UDP `:623`):** Verified live from `.15` via `ipmitool -I lan`: `mc info` (`Device ID 32`, `IPMI 1.5`, Supermicro `0x2A7C` Product `0x0624` `X9SCM`), `chassis status` (`System Power : off`, `always-off`), and `sdr list` (`BMC ADC0 | 1.11 Volts | ok`, host sensors `ns` while off).
    * **WPCM450 Watchdog `WTCR` (`0xb800101c`) Silicon Timing Measurement (`WTRE=0`):** Non-resetting hardware probes established exact prescaler behavior: `0x30` (`WTCLK=00, WTIS=11`) fired `WTIF` in `0.12 s` (`0x000000B8`); `0x830` (`BIT(11)`) is masked by hardware (`0x000000B8`, `0.11 s`); **`0x430` (`BIT(10)=1`, `WTIS=11`) is implemented and fired `WTIF` in `11.16 s` (`0x000004B8`)**. Therefore `0007`'s current `0x30` mapping expires at `~0.12 s` (why `S15watchdog` keeps WDT in standby); calibrating `0007` to `0x430` (`<=11 s` max) will enable multi-second hardware WDT operation.

---

---

## 12. Dedicated `supermicro/x9scm_f` UEFI Coreboot & `buildroot-bmc` Software Readiness (2026-12-16)

* **`x9scl` Boot Capture Diagnosis & AMI `@rea` RE Findings:**
  * Captured `29,715` B (`447` lines) on COM1 (`~/x9scm-f/live-dumps/coreboot_com1_boot1.log` on `.15`): native raminit succeeded on all `4x 8 GiB` ECC DDR3-1600 (`32 GiB`, `ECC active`), `ME`, `00:19.0`, `04:00.0`, and `05:03.0` Matrox VGA, then halted serial output when `ramstage` `assign_resources()` moved `NCT6776F 2e.2` from `0x3e8 -> 0x3f8`.
  * `@rea` analysis of stock AMI `SBPEI.efi`, `SerialMuxControl.efi`, `DSDT.aml`, and `Boot0000` NVRAM proved TrueNAS SCALE `25.10.8` boots **UEFI GPT** (`\EFI\debian\grubx64.efi`), PCH `.gpio24` is `GPIO_LEVEL_LOW` (`0x0001` in `SBPEI.efi .data @ 0x39c0`), and BMC `spiflash_bios.ko` (`0x13eb8`) / `libupdate.so` (`0x11fc4`) cannot unlock Intel ME from BMC without Node Manager (`0x2c`).
* **Dedicated [`supermicro/x9scm_f`](file:///c:/Users/Sanjay/Documents/AI%20Projects/x9scm-f/coreboot-x9scm-f/mainboard_x9scm_f/) EDK2 UEFI Build:**
  * [`coreboot.rom`](file:///c:/Users/Sanjay/Documents/AI%20Projects/x9scm-f/coreboot-x9scm-f/coreboot.rom) (`8,388,608` B, `SHA-256: c5f128fa65a9156b28716175138bd70ed60ae6e7b39331271fe7f9a40cc0ce7a`, `SI_BIOS` `ef0dcfb7682301904a5630b99af307679c3f7ca2d87671213379d6167c1ed6ab`): `RW_MRC_CACHE` (`64 KiB`), `SMMSTORE` (`256 KiB` UEFI NVRAM), `COREBOOT` (`1,375,268` B free), dual CPU microcode (`0x206a7` rev `0x2f` + `0x306a9` rev `0x21`), **Tianocore EDK2 UEFI + UEFI Shell + `efi/ipxe.efi` + Coreboot CFR Setup + Matrox `102b:0532` VESA→GOP**, fixed `NCT6776F` `0x3f8` COM1 + `WPCM450` `0x3e8` IRQ `10` SOL (`SER2`/`SER3`/`UAR3`), and **`CONFIG_BOOTMEDIA_LOCK_NONE=y`** (unlocked BIOS SPI for future zero-clip internal OS updates).
* **`buildroot-bmc` Hardening & Image Rebuild:**
  * Fixed `bmc-kvmd.c` (`150 ms` `poll()` before `MSG_PEEK` for raw RFB + WS dual-stack, live verified `RFB 003.008` in `166 ms`), [`0003-hwmon-nct6775-i2c-dt-fan-mask-and-write.patch`](file:///c:/Users/Sanjay/Documents/AI%20Projects/x9scm-f/new-bmc/board/supermicro/x9scm-f/patches/linux/0003-hwmon-nct6775-i2c-dt-fan-mask-and-write.patch) (real `nct6775_i2c_write()` byte/word I2C writes when `nuvoton,allow-write` + error bank `0xff` invalidation), `bmc-fan` (clean `2-002c` unbind on standby + `200 ms` bind settle), `cgi-bin/api` (accurate active PECI status + immediate `bmc-fan check`), Dropbear root password + SSH key auth (`/root/.ssh/authorized_keys`), and Web UI [`bmc-fw-upload`](file:///c:/Users/Sanjay/Documents/AI%20Projects/x9scm-f/new-bmc/board/supermicro/x9scm-f/rootfs_overlay/var/www/cgi-bin/bmc-fw-upload) (`mtd3` `"ATENs_FW"` updater).
  * Packaged and live-flashed [`zImage-dtb`](file:///c:/Users/Sanjay/Documents/AI%20Projects/x9scm-f/new-bmc/images/zImage-dtb) (`8,898,353` B, `1e9f66fff739e9194f80b38ff468efad3511a9d82c3b70a04cc8f4235f42f97d`), [`buildroot-bmc-payload-0x180000.bin`](file:///c:/Users/Sanjay/Documents/AI%20Projects/x9scm-f/new-bmc/images/buildroot-bmc-payload-0x180000.bin) (`8,912,896` B, `6f839e26d7bed3b87e136e8f5cc42927789c7e4c6aac7dff2b3911bce83049cd`, `"ATENs_FW"` + `0xa0ffff9f` verified, unattended cold boot + password/key SSH verified on `192.168.1.12`), and [`buildroot-bmc-16m-full.bin`](file:///c:/Users/Sanjay/Documents/AI%20Projects/x9scm-f/new-bmc/images/buildroot-bmc-16m-full.bin) (`16,777,216` B, `ea123f36b9073969f9b2a9fd798b6742d2a3380865a9779304b18e7e9d0c1231`). See [`spi_flash_layout_and_plan.md`](file:///c:/Users/Sanjay/Documents/AI%20Projects/x9scm-f/docs/spi_flash_layout_and_plan.md).


* **Rebased & Flashed to `MX25L12805D` (`mtd3` `firmware`, Cold-Boot Verified):** Built `zImage-dtb` (`8,898,113` B, `sha256: 03e9be4d6397fb8185f1fa8b26a8a2740c6a2b822f02eb51920fcb4fe8a0c312`) and packaged [`buildroot-bmc-payload-0x180000.bin`](file:///c:/Users/Sanjay/Documents/AI%20Projects/x9scm-f/new-bmc/images/buildroot-bmc-payload-0x180000.bin) (`8,912,896` B, `sha256: cdfcca0352fe22c65f10a3f44419aa81540cdca8e2fb17f20a6b12e822f57354`) + [`buildroot-bmc-16m-full.bin`](file:///c:/Users/Sanjay/Documents/AI%20Projects/x9scm-f/new-bmc/images/buildroot-bmc-16m-full.bin) (`sha256: 15f72f17b7e4d5bb9d2f9a31a5f0eae4c2df3b65d385a61305c141ecf2d35ca6`) via [`mk_wpcm_flash.py`](file:///c:/Users/Sanjay/Documents/AI%20Projects/x9scm-f/new-bmc/tools/mk_wpcm_flash.py). Disassembly of Supermicro's Winbond bootloader (`0xd78..0xe10`) proved it requires `"ATENs_FW"` at `footer_off - 13` (`0x9fffb3..0x9fffba`) to skip `FW UPDATE FAIL-OVER`; placing `"ATENs_FW"` there and wiping stock footers on `mtd3`/`mtd4` achieved unattended cold-boot directly from SPI flash (`Remain 10s -> Executing image 3 -> buildroot-bmc login:`, HTTP `200 OK`, MAC `0c:c4:7a:47:49:d2` preserved).
* **Kernel & Daemon Calibration (`0007`, `0008`, `nct6775-i2c`, `KCS`, `SOL`):** `npcm_wdt.c` calibrated to `WTCLK=01` (`0x410..0x430`, max `11 s`) with active `wdt->clk` & staged `npcm_wdt_restart()` (reboot tested `10 s` clean); `wpcm450-vcd.c` preserves `INTCR GFXIFDIS=0` for rear Matrox VGA; `bmc-fan` uses `nct6775-i2c` + `power-chassis-good` (`gpio5.1` reads `0` even when `0x2c` ACKs); `kcs1..3` disabled in DT to prevent IRQ #21 storms; `S50sol` routes COM3 via `SPSWC` (`0xb0000038 = 0x22`).
* **Host `W25Q64` 3-Round CH341A Backup, Final Coreboot UEFI Flash & Live Unattended Boot Verification (`2026-12-16`):**
  * Initial 3/3 bit-identical CH341A backup archived at [`live_host_w25q64_stock_3pass_8m.bin`](file:///c:/Users/Sanjay/Documents/AI%20Projects/x9scm-f/live-dumps/live_host_w25q64_stock_3pass_8m.bin) (`sha256: 80557a30d54c38f69c4ebd690bc3af48bb216676b1abd9eb0c6507528b5b297a`).
  * Verified `c5f128fa65a9156b28716175138bd70ed60ae6e7b39331271fe7f9a40cc0ce7a` (`SI_BIOS` `ef0dcfb7682301904a5630b99af307679c3f7ca2d87671213379d6167c1ed6ab`) flashed cleanly via CH341A (`--ifd -i bios`) and verified by full 8 MiB readback ([`verify_8m_after_ch341a.bin`](file:///c:/Users/Sanjay/Documents/AI%20Projects/x9scm-f/live-dumps/verify_8m_after_ch341a.bin)).
  * **Unattended TrueNAS SCALE Boot on Default `console=tty1 console=ttyS2,115200`:** Cold `bmc-power on` booted cleanly to `192.168.1.17` (`COM1 = 69,027 B`, `SOL = 74,380 B` via `192.168.1.12:2200` with `WPCM450_CLK_HUART` `CLKEN` bit 17 = `1`), `/sys/firmware/efi` active, `ie31200_edac` ECC active, `BIOS_CNTL = 0x09` unlocked, live `1024x768` KVM frame captured, `NCT6776F` live at `2-002d` with `System Temp: +34.5 °C` (`temp2_type=4`), `overheat-led = 0`, zero false SEL alarms, and composite `0557:2221` (Virtual CD-ROM + Boot Keyboard + Absolute Mouse) bound at `480M` on `ci_hdrc.0` (`2-1.1`).
* **KVM Display/Keyboard Fix, `VCD`/`i2c5` Rebuild & S5 SPI Probe (`2026-12-16` `07:03` Build):**
  * Persistently fixed TrueNAS KVM display + keyboard via `midclt call system.advanced.update '{"kernel_extra_options": "initcall_blacklist=framebuffer_driver_init"}'` so `mgag200.ko` claims `05:03.0` VRAM cleanly (`/proc/fb` = `0 mgag200drmfb`, `/dev/input/event0` active), rebuilt `buildroot-bmc` (`Linux 6.9.0-rc1 #5`: `VCD_MODE_COLOR_NORM = 0x0` `VCD+0x14=0x00000403`, `i2c-5` `0xb8006500` enabled, `bmc-kvmd` `hid_write_retry()`, Web UI `Map(activeKeys)` by `e.code` / `e.repeat` filter), and cold-flashed `mtd3` (`zImage-dtb` `5a6ba6f1...`, `buildroot-bmc-payload-0x180000.bin` `77e27fd4...`, `buildroot-bmc-16m-full.bin` `76e00482...`). Verified live `1024x768` TrueNAS console capture ([`kvm_truenas_verified_final.png`](file:///c:/Users/Sanjay/Documents/AI%20Projects/x9scm-f/live-dumps/kvm_truenas_verified_final.png)).
  * **Critical Safety Rule:** Never reboot or reset the BMC while host `mgag200` (`05:03.0` behind `00:1e.0 SERR+`) is running — it wedges C204 PCH standby and requires a ~15s AC PSU cycle. Always power off host before rebooting/flashing BMC.
  * **Phase A+ (`buildroot-bmc`) & Phase B (`coreboot` `ca2.0 on`) Completed (`2026-12-16`):** Rebuilt `Linux 6.9.0-rc1 #5` (`zImage-dtb` `6b1bf6ca...`, `buildroot-bmc-payload-0x180000.bin` `25a677c8...`) with `0007`/`0010`/`0011` (`SHM2=0x20` eliminating the post-BMC-reboot PCH power-on wedge), `RGB555 -> RGB565` neutral KVM (`0xacaeac`), `kcs1` + polling-only `bmc-postcode` (`0xb8008046=0x00`, zero `hwirq 9` storm), `i2c-4`/`i2c-5`, and RO NFS/SMB `/mnt/iso` Virtual Media; built and single-flashed Coreboot Phase B (`ca2.0 on`, `coreboot.rom` `bbe232d3...`) with `/dev/ipmi0` (`IPI0001:00`) auto-bound and in-band `flashrom` read/write/restore verified. See master workspace [`README.md`](file:///c:/Users/Sanjay/Documents/AI%20Projects/x9scm-f/README.md) and [`x9scm_f_architecture_and_gaps.md`](file:///c:/Users/Sanjay/Documents/AI%20Projects/x9scm-f/docs/x9scm_f_architecture_and_gaps.md).

---

## 13. Stock-ROM-Fact-Checked BMC Hardware & BMC↔Host Integration Map

Cross-checked across stock `platform_X9SCM.xml` (`BL_SUPERMICRO_X7SB3_2016-11-10_B0070`, `PdtID=0x0624`), `libutility.so`, `libupdate.so`, `libipmi.so`, `gpiodrv.ko`, `spiflash_bios.ko`, and live hardware probing:

| Subsystem / Bus | Stock BMC Resource / Channel | Hardware Signal / Host Mapping | Verified Status in `buildroot-bmc` & Coreboot |
|---|---|---|---|
| **I2C/SMBus `i2c2`** (`0xb8006200`) | `smb2` (IPMI bus `0x05`, AIC `hwirq 26`, `AIC_GEN=0x4c000000`) | **NCT6776F HWM** (`0x2c` stock AMI, `0x2d` Coreboot default; powered only when host `S0/S3`, empty in S5) | Live-verified (`2-002d`, `temp2_type=4` thermistor `34.5 °C`, PWM writes via `0003`) |
| **I2C/SMBus `i2c4`** (`0xb8006400`) | `smb4` (`ChnlNum=0`, `HardWarePhysicalChanl=4`) | Primary IPMB bus (no responding slave on X9SCM-F) | Enabled in DT (`i2c-4`) |
| **I2C/SMBus `i2c5`** (`0xb8006500`) | `smb5` (`ChnlNum=5`, `HardWarePhysicalChanl=5`) | Intel ME / Node Manager IPMB (`0x2c` 8-bit / `0x16` 7-bit used on X9 C602 boards; `re/live_i2c_scan.txt` & live S0/S5/`JPME1` scans confirmed unpopulated on X9SCM-F) | Enabled in DT (`i2c-5`); unpopulated on X9SCM-F |
| **LPC KCS & Port `0x80`** (`0xb8008000`) | `ChnlNum=15`, `kcs_drv.ko`, `Addr=0xA20CA30C` | Host PCH `LPC_GEN3_DEC` `0x0CA2/0x0CA3`; Port `0x80` BPC snooping (`0xb8008046=0x00`) | Live-verified: `kcs1` enabled (`hwirq 9`, `/dev/ipmi-kcs1`) + polling-only `bmc-postcode` (`0xb8008046=0x00`, zero IRQ storm) + Coreboot Phase B `ca2.0 on` (`IPI0001:00` -> `/dev/ipmi0`) |
| **Host SOL UART** (`0xb8000100`) | `SOLInfoTbl` `HardWarePhysicalChanl=1`, `ControlCode=3`, `GCR+0x38=0x22` | WPCM450 `ttyS1` ↔ Host SuperIO COM3 (`0x03e8`, IRQ `10`, Linux `ttyS2`, ACPI `UAR3`) | Live-verified full `74,380 B` GRUB+Linux+systemd boot on `:2200` via `0010` (`CLKEN bit 17=1`) |
| **FIU SPI NOR** (`0xc8000000`) | `CS0` = BMC `MX25L12805D`; **`CS3`** (`SPISelect=3`, `MFSEL1` bit 5 = `0`) + `gpio4.0` LOW | On X9 C602 boards, `74CBTLV3125` muxes `W25Q64`; in `SMT_X9_352.bin` on X9SCM-F (`0x0624`), `PlatformCapability=0x00080701` (bit 19 `0x80000` set even with `/nv/bios_license` present) and `FIU CS3` is unpopulated on PCB | `CS0` = `0xc2 0x20 0x18`; **`CS1..CS3` read `00 00 00` in S5 across `GPIO4.0` LOW/HIGH/Hi-Z + `0xAB` wakeup and AC-cycled `JPME1` Recovery Mode** ([`stock_bios_update_flow_and_root_cause.md`](file:///c:/Users/Sanjay/Documents/AI%20Projects/x9scm-f/docs/stock_bios_update_flow_and_root_cause.md)); host internal `flashrom` (`--ifd -i bios --noverify-all`, `BIOS_CNTL=0x09`) verified for read/write/restore and clean Phase B revert (`bbe232d3...`) |
| **USB 2.0 UDC0 / UDC1** (`0xb0005000` / `0xb0006000`) | `ikvm_vmass.ko` (`udc0` HS 8-EP) + `usb_hid.ko` (`udc1` FS 2-EP) | Connected to PCH EHCI `00:1a.0` RMH (`2-1.1` / `2-1.2`) | Composite `0557:2221` (`sr0` backed by dynamic RO NFS/SMB `/mnt/iso` via `bmc-iso` + Boot Kbd + Abs Mouse) live at `480M` on `udc0` (`2-1.1`); `udc1` disabled in DT (`2-1.2` fails FS EP0 `error -32`) |
| **VCD / GFXI Video** (`0xb0018000` / `0xb8000300`) | `vcddev.ko` + `ikvmserver` (integrated 2D/VGA Matrox G200eW) | Host PCI `05:03.0` (`102b:0532`, `BAR0=0xde000000`), `INTCR_GFXIFDIS=0` rear VGA | Live `1024x768` host capture + `RGB555 -> RGB565` neutral gray (`0xacaeac`) + RFB/WS `:5901` verified |
| **PECI (`0xb8000200`) & ADC (`0xb8009000`)** | `peci_drv.ko` (IRQ `6`), `hermon_adc_drv.ko` (IRQ `31`, 8 ch) | Host Xeon `E3-1280 V2` PECI + 8 analog voltage rails | Live-verified (`/sys/bus/peci/devices/peci-0`, `in_voltage0..7_raw`) |
| **Dual NICs (`EMC0` / `EMC1`)** | `ChannelNum1=1` (`eth_wpcm450mac.ko`) | `eth0` dedicated PHY `5` (`RTL8201N`, `0c:c4:7a:47:49:d2`); `eth1` shared NC-SI (`82579LM` / `82574L`) | `eth0` DHCP (`192.168.1.12`) + `eth1` NC-SI configured |


