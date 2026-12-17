# Supermicro X9SCM-F — Reserved Headers, `J29` / `J31` / `U142` (`74CBTLV3125`) & Stock ROM `GPIO4` Audit

Reference compiled from:
- Supermicro `X9SCM/X9SCM-F/X9SCL/X9SCL-F/X9SCL+-F` User's Manual ([MNL-1270.pdf](file:///c:/Users/Sanjay/Documents/AI%20Projects/x9scm-f/datasheets/MNL-1270.pdf))
- Nexperia `74CBTLV3125` 4-bit FET Bus Switch Datasheet ([74CBTLV3125.pdf](file:///c:/Users/Sanjay/Documents/AI%20Projects/x9scm-f/datasheets/74CBTLV3125.pdf))
- PCB trace verification ([Screenshot 2026-11-28 225752.png](file:///c:/Users/Sanjay/Documents/AI%20Projects/x9scm-f/Screenshot%202026-11-28%20225752.png) & [Screenshot 2026-11-28 225723.png](file:///c:/Users/Sanjay/Documents/AI%20Projects/x9scm-f/Screenshot%202026-11-28%20225723.png))
- Live BMC & stock firmware reverse engineering ([phase0_hardware_map.md](file:///c:/Users/Sanjay/Documents/AI%20Projects/x9scm-f/docs/phase0_hardware_map.md) & [stock_bios_update_flow_and_root_cause.md](file:///c:/Users/Sanjay/Documents/AI%20Projects/x9scm-f/docs/stock_bios_update_flow_and_root_cause.md))

---

## 1. Complete Inventory of Reserved, Internal & Engineering Headers / Jumpers

| Designator | Manual Label / Class | Default | Pins / Signal Summary | Verified Purpose & Reverse-Engineering Notes |
| :--- | :--- | :--- | :--- | :--- |
| **`J29`** | SPI Programming (internal use) | **Closed (Normal)** | 2-pin power jumper; Pin 1 feeds `U3` (`W25Q64`) `VCC` + `U142` (`74CBTLV3125`) Pin 14 `VCC` | Controls onboard 3.3V power rail to the Host BIOS SPI chip (`U3`) and `U142`. **Open `J29`** when back-powering `U3` externally via `J31` to avoid back-feeding motherboard 3.3VSB. |
| **`J31`** | SPI Programming (internal use) | Open (unpopulated header) | Adjacent to `U3` (Host BIOS `W25Q64`) | **Host BIOS (`U3`)** in-system SPI programming header (NOT BMC flash `U63`). Wired directly to the `U3` side of `U142` so an external SPI programmer can flash `U3` while `U142` isolates Intel C204 PCH. Use Section 3 below to beep-map the exact 1–8/10 pin numbering on your board revision before external recovery. |
| **`U142`** | `74CBTLV3125` (TSSOP-14) | `nOE#` LOW in S0 | 4-bit 1:1 FET bus switch (~4–5 Ω on-resistance, `I_OFF` backflow isolation) | **NOT a 2:1 mux!** Acts as an SPST isolation gate between Host PCH SPI pins and `U3` / `J31`. All four `1OE#..4OE#` (Pins 1, 4, 10, 13) are tied together. |
| **`U63` / `R1115`** | BMC SPI (`MX25L12805D`) | Soldered SOIC-16 | Near WPCM450 (`U60`) | Dedicated to BMC firmware on `FIU CS0`. `CLK` passes through `R1115`. Not connected to `J31` or `U142`. |
| **`JPME1`** | Intel ME Recovery | **Open (Normal)** | 2-pin header (`1-2` = ME Recovery) | Holds PCH HDA/ME descriptor override in Manufacturing/Recovery mode so `FREG2` (`ME`) can be flashed unlocked; leaves host `FREG1` (`BIOS`) unchanged. |
| **`JPME2`** | Manufacturing / Descriptor Override | Undocumented in text (next to `JPME1`) | Shown on board silkscreen/layout (`MNL-1270` p. 13) | Factory PCH Descriptor Security Override / Manufacturing Test header (`Flash Descriptor Security Override` strap on C204 PCH). Typically left Open in normal operation. |
| **`JTPM`** | Trusted Platform Module | Open | 20-pin 2x10 LPC (`LCLK`, `GND`, `LFRAME`, `LRESET`, `VCC5`, `LAD3..0`, `VCC3`, `SB3V`, `SERIRQ`, `CLKRUN`, `LPCPD`, `RSV0..2`) | Full LPC bus + 3.3V/5V/3VSB + `SERIRQ` + `LRESET#` exposed on a standard 20-pin 2mm Supermicro TPM header (`0x2E`/LPC debug modules or TPM 1.2). |
| **`T-SGPIO1` / `T-SGPIO2`** | Serial_Link SGPIO | Open | 2x4 pin: `1,2,8=NC`, `3,6=GND`, `4=DATA Out`, `5=Load`, `7=Clock` | SFF-8485 SGPIO bus from C204 PCH AHCI SATA controller for backplane per-drive Activity / Locate / Fail LEDs (`I-SATA 0..3` & `4..5`). |
| **`JPI2C`** | Power Supply I2C | Open | 5-pin: `1=Clock`, `2=Data`, `3=PWR Fail`, `4=GND`, `5=3.3V` | SMBus PMBus telemetry from redundant PSUs to BMC (`FRU`/PSU status). |
| **`JI2C1` / `JI2C2`** | PCI Slot SMB Enable | **Open (Disabled)** | 2-pin jumpers (`Short` = Enabled) | Bridges PCH SMBus (`CLK`/`DAT`) to PCIe/PCI add-on card SMBus pins (`SMCLK`/`SMDAT`). Leave Open unless an add-on HBA/NIC requires SMBus sideband telemetry. |
| **`JWF1`** | SATA DOM Power | Open | 3-pin: `1=5V`, `2=GND`, `3=GND` | +5V power tap for Supermicro SATA DOMs on `I-SATA`. |
| **`JWOL`** | Wake-on-LAN | Open | 3-pin: `1=+5VSB`, `2=GND`, `3=Wake-up` | Legacy PCIe/NIC PME# wake header into chipset standby domain. |
| **`JL1`** | Chassis Intrusion | Open / Chassis switch | 2-pin: `1=Intrusion Input`, `2=GND` | Routed to `NCT6776F` `CASEOPEN#` (`intrusion0`, bank 0 `0x42` bit 4). |
| **`JLED1`** | Onboard Power LED | Open | 3-pin: `1=VCC`, `2=NC`, `3=PWR LED in JF1` | Mirrors `JF1` Power LED pins 15–16 for internal chassis routing. |
| **`JF1`** | Front Panel Control | Connected | 16-pin 2x8 (`1-2 PWR Btn`, `3-4 Reset`, `7=UID+/VCC`, `8=OH/FanFail`, `9-10 NIC2`, `11-12 NIC1`, **`13-14 HDD Active LED`**, `15-16 PWR LED`) | **Important:** Pins 13 (`+3.3V`) and 14 (`HD Active#`) come directly from the PCH/SATA controller and add-on HBA activity open-drain net — they are NOT wired to a readable WPCM450 GPIO on X9SCM-F, which is why BMC HDD activity requires host/HBA telemetry (`sysfs` `/proc/diskstats`) or tapping `JF1` pin 14. |
| **`JWD`** | Watchdog Timer Action | **Pins 1-2 (Reset)** | 3-pin (`1-2=Reset`, `2-3=NMI`, `Open=Disabled`) | Routes `NCT6776F` `WDTO#` output to `SYSRST#` or `NMI#`. |
| **`JPB`** | BMC Enable | **Pins 1-2 (Enabled)** | 3-pin (`1-2=Enabled`, `2-3=Disabled`) | Holds WPCM450 BMC out of reset / enables BMC rails & LPC KCS decode. |
| **`JPG1`** | Onboard VGA Enable | **Pins 1-2 (Enabled)** | 3-pin (`1-2=Enabled`, `2-3=Disabled`) | Enables Matrox G200eW (`102b:0532`) PCI device inside WPCM450 (`INTCR GFXIFDIS`). |
| **`JPL1` / `JPL2`** | LAN1 / LAN2 Enable | **Pins 1-2 (Enabled)** | 3-pin (`1-2=Enabled`, `2-3=Disabled`) | Hardware strap for onboard Intel `82574L` (`LAN1`) and `82579LM` (`LAN2`). |
| **`JPUSB1`** | Backplane USB 0/1 Wakeup | **Pins 1-2 (Enabled)** | 3-pin (`1-2=Enabled`, `2-3=Disabled`) | +5VSB power select for rear USB `0/1` S3/S5 wake. |
| **`JBT1`** | Clear CMOS | Open contact pads | 2 solder pads near `B1` battery | Short with `AC` removed to clear RTC/CMOS (`RTCRST#`). |
| **`R1247` / `R1162`** | BMC UART0 Debug Pads | Unpopulated `0402` pads | Right pads near `U61`/`LE7` & `U60` crystal | `R1247` (right pad) = **BMC `UART0 TX` (`ttyS0`, 115200 8N1)**; `R1162` (right pad) = **BMC `UART0 RX`**. Shown in [Screenshot 2026-11-28 225723.png](file:///c:/Users/Sanjay/Documents/AI%20Projects/x9scm-f/Screenshot%202026-11-28%20225723.png). |
| **`LE4` / `LE7` / `LE2`** | Board LEDs | Green | `LE4` = +5VSB Standby Power; `LE7` = WPCM450 `gpio1.4` Heartbeat; `LE2` = Standby Power warning reference | Verify `LE4` is OFF before soldering or unplugging internal cables. |

---

## 2. How `U142` (`74CBTLV3125`), `J29` & `J31` Work (and Can the BMC Control `U142`?)

### What `U142` Actually Does
Per [74CBTLV3125.pdf](file:///c:/Users/Sanjay/Documents/AI%20Projects/x9scm-f/datasheets/74CBTLV3125.pdf) and board tracing ([Screenshot 2026-11-28 225752.png](file:///c:/Users/Sanjay/Documents/AI%20Projects/x9scm-f/Screenshot%202026-11-28%20225752.png)):
- `U142` is a **4-bit 1:1 SPST bus switch** (TSSOP-14), **NOT** a 2:1 multiplexer between PCH and BMC.
- All four active-low Output Enables (`1OE#` Pin 1, `2OE#` Pin 4, `3OE#` Pin 10, `4OE#` Pin 13) are tied together on one enable net:
  - When `nOE# == LOW`: `A <-> B` switch is **ON** (~4–5 Ω), connecting C204 PCH SPI lines to `U3` (`W25Q64`) and `J31`.
  - When `nOE# == HIGH`: `A <-> B` switch is **OFF (High-Z)**, isolating PCH SPI pins so an external programmer plugged into `J31` can drive `U3` cleanly without fighting the PCH.
- Recorded `U142` TSSOP-14 <-> `U3` (`W25Q64`) trace connections:
  - `U142 Pin 14 (VCC)` <-> `U3 Pin 8 (VCC)` <-> **`J29 Pin 1`**
  - `U142 Pin 7 (GND)` <-> `GND` (`U3 Pin 4`)
  - `U142 Pin 11 (4B)` <-> `U3 Pin 1 (CS#)` (`Pin 12 4A` <-> PCH SPI `CS0#`)
  - `U142 Pin 2 (1A)` <-> `U3 Pin 2 (DO / MISO)` (`Pin 3 1B` <-> PCH SPI `MISO`)
  - `U142 Pin 6 (2B)` <-> `U3 Pin 5 (DI / MOSI)` (`Pin 5 2A` <-> PCH SPI `MOSI`)
  - `U142 Pin 8 (3B)` <-> `U3 Pin 6 (CLK)` (`Pin 9 3A` <-> PCH SPI `CLK`)

### Can the BMC Flip `U142` or Program `U3`?
- **No data path to WPCM450 `FIU CS3`:** Empirical tests on **both** stock ATEN firmware (`SMT_X9_352.bin` with `SFT-OOB-LIC` active) and `buildroot-bmc` confirmed across S5 and S0 that `FIU CS1..CS3` return `00 00 00` because `U3` / `U142` traces go only to the PCH and `J31`, not to WPCM450 `SCS3#`.
- **`GPIO4.0` (`GPIO64`):** See Section 4 for the complete stock ROM audit of `GPIO4`. Whether `GPIO4.0` electrically drives `U142 nOE#` or is unrouted on the X9SCM-F PCB can only be confirmed by probing `U142 Pin 1` with a multimeter while toggling `GPIO4.0`.

---

## 3. Exact Multimeter Procedure to Map `J31`, Unknown PCB Nets & BMC Control

> **Safety First:** Perform Step A with the **AC power cord unplugged and standby LED `LE4` completely OFF**. Use a multimeter in **Continuity / Ohms** mode (or Diode mode) with fine needle probes.

### Step A: Map Every Pin of `J31` (Power & AC OFF, `LE4` OFF)
1. **Locate Pin 1 of `J31`** (square pad on the silkscreen near `U3`) and number the remaining pins sequentially.
2. Probe each `J31` pin against these reference points and record `<1 Ω` hits:
   - `GND` (e.g., USB shell or ATX black pin)
   - `U3 Pin 1` (`CS#` = `U142 Pin 11`)
   - `U3 Pin 2` (`DO/MISO` = `U142 Pin 2`)
   - `U3 Pin 3` (`WP#`)
   - `U3 Pin 5` (`DI/MOSI` = `U142 Pin 6`)
   - `U3 Pin 6` (`CLK` = `U142 Pin 8`)
   - `U3 Pin 7` (`HOLD#`)
   - `U3 Pin 8` (`VCC` = `J29 Pin 1` = `U142 Pin 14`)
   - **`U142 Pin 1` (`nOE#`):** Check whether one extra pin on `J31` connects (directly or via ~100 Ω–1 kΩ resistor) to `U142 Pin 1` (`nOE#`) so a factory fixture pulls `nOE#` HIGH (`3.3V`) to tri-state the PCH!

### Step B: Test Whether BMC `GPIO4.0` Controls `U142 nOE#` (AC Standby `S5`, Host OFF)
1. Connect AC power only (leave Host **OFF** in `S5`; verify `bmc-power status` is `off`).
2. Put black probe on `GND` and red probe carefully on **`U142 Pin 1` (`1OE#`)** (and **`U142 Pin 14` (`VCC`)**).
3. On BMC (`root@192.168.1.12`), toggle `GPIO4.0` while watching the voltage on `U142 Pin 1`:
   - Run `bmc-bios-mux bmc` (`GPIO4.0 = 0`) -> record `V(U142 Pin 1)`
   - Run `bmc-bios-mux host` (`GPIO4.0 = 1`) -> record `V(U142 Pin 1)`
4. **Interpretation:**
   - If `V(U142 Pin 1)` switches between `~0 V` and `~3.3 V` when `GPIO4.0` toggles, then **yes**, WPCM450 `GPIO4.0` already controls `U142` bus isolation electrically!
   - If `V(U142 Pin 1)` stays `0 V` (or `3.3 V` in S5), check continuity between `U142 Pin 1` and `J31` unused pins / `R` pull-up/pull-down resistors around `U142` to find what drives `nOE#`.

---

## 4. Stock ROM (`SMT_X9_352.bin`) Complete Audit of `GPIO4`

Auditing every ELF binary and kernel module across `re/1stfs/` (`170+` `PltGPIO_*` / `GPIOSetup` call sites across `gpiodrv.ko`, `spiflash_bios.ko`, `libupdate.so`, `libutility.so`, `libipmi.so`, `libgpio.so`, etc.):
- **`gpiodrv.ko` (`GPIOSetup` @ `0x124c`, Bank 4 branch @ `0x149c..0x14b0`):** Drives WPCM450 Bank 4 MMIO registers (`0xb8003064` `CFG0`, `0xb8003068` `CFG1`, `0xb8003070` `DOUT`). Live X9SCM-F BMC reads `MFSEL2 (0xb0000010) = 0x00000000`, `GPIO4 CFG0 = 0x00000001` (`GPIO4.0` configured as push-pull Output).
- **`GPIO4.0` (`GPIO64`, ATEN codes `0x40800000` LOW / `0x40c00000` HIGH):** Called **exclusively** in:
  - `libupdate.so`: `init_flash_dev` (`0x3f0c`, sets `0x40800000` LOW before inserting `spiflash_bios.ko`) and `exit_flash_dev` (`0x3e7c`, restores `0x40c00000` HIGH after removing it).
  - `spiflash_bios.ko`: `wpcm450_spiflash_probe`, `read`, `write`, `erase` (`0x40800000` before `FIU CS3` transfers, `0x40c00000` afterward).
  - It is **not** used for power, reset, LEDs, fans, or sensors anywhere in the stock ROM.
- **`GPIO0.4` (pin 4 of Bank 0):** **Zero** call sites exist across the entire stock ROM.
- **Other Bank 4 pins:** The only other Bank 4 reference in the entire stock ROM is `GPIO4.13` (`0x4d800000`) inside `libutility.so` `MonitorGPUTemp` for unrelated GPU-server boards (`0x0624` X9SCM-F does not use it).
- **X9SCM-F Board Reality:** On X9SCM-F (`0x0624`), `FIU CS3` is unwired (`CS1..CS3` = `00 00 00`) and `U142` is a 1:1 SPST isolator (`74CBTLV3125`). There are no plans to add external BIOS chips; whether `GPIO4.0` electrically drives `U142 nOE#` or floats unconnected on this PCB revision can only be verified by probing `U142 Pin 1` while toggling `GPIO4.0` per Step B above. Host BIOS updates use in-band `flashrom --ifd -i bios` over TrueNAS.
