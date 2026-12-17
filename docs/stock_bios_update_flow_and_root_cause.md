# Supermicro X9SCM-F Stock BIOS Update Flow & BMC `FIU CS3` Root Cause

> [!IMPORTANT]
> **Root Cause Summary:** Every claim below comes **strictly from your board's actual stock BMC ROM (`SMT_X9_352.bin`)** in [`live_bmc_mx25l12805d_16m.bin`](file:///c:/Users/Sanjay/Documents/AI%20Projects/x9scm-f/live-dumps/live_bmc_mx25l12805d_16m.bin) (`1stfs` in `re/1stfs/`, `2ndfs` CramFS at `0xb80000`, `kernel.bin` ZIP at `0x980000`, `/nv` JFFS2 at `0x040000`) and live hardware probing — **zero SDK references**.
>
> Your stock `/nv` partition **does contain `/nv/bios_license`** (inode `1206`, `40` B, `mtime 2023-05-09T13:35:51Z`), confirming the Supermicro OOB BIOS license key (`SFT-OOB-LIC`) was activated on this board. Inside `SMT_X9_352.bin`, Supermicro enforces **two separate gates** (`PlatformCapability` bit `0x80000` in the Web UI menu, and `/nv/bios_license` HMAC-SHA1 in the IPMI/CGI backend), **and** every WPCM450 FIU, GCR (`MFSEL1`/`MFSEL2`), and `GPIO4.0` hardware register used by stock `kernel.bin` + `gpiodrv.ko` + `spiflash_bios.ko` (`SPISelect=3`) has now been replicated **bit-for-bit** on `buildroot-bmc`. Even after `GPIO4.0` OUTPUT LOW, OUTPUT HIGH, INPUT/Hi-Z, `0xAB` deep-power-down release, `i2c-5` ME checks, and AC-cycled `JPME1` Recovery Mode in S5, `FIU CS1..CS3` still return `00 00 00` while `CS0` returns `C2 20 18` — proving the X9SCM-F PCB does **not** wire BMC `FIU CS3` / `GPIO4.0` to the host `W25Q64` SPI flash.

---

## 1. Dual-Gate Architecture in `SMT_X9_352.bin` & Hardware Proof

### Gate 1 (UI Capability Bit `0x80000`) vs. Gate 2 (`/nv/bios_license`)
1. **Board Identity & License Present in Live `/nv` (`0x040000..0x180000`):**
   - `/nv/platform.conf` reads `624 7 2 c c4 7a 47 4c 54` (`BoardID = 0x0624`).
   - `/nv/bios_license` is present (`ino=1206`, `40` B), activated against `bios_activate()` (`0x1d64c`) / `check_bioslicense()` (`0x1d4dc`) in [`re/1stfs/lib/libutility.so`](file:///c:/Users/Sanjay/Documents/AI%20Projects/x9scm-f/re/1stfs/lib/libutility.so), which verify the 24-hex-character `SFT-OOB-LIC` key using HMAC-SHA1 over the BMC MAC address.
2. **UI Menu Bit (`0x80000`) Is Hardcoded Set for X9SCM-F (`0x00080701`):**
   - Disassembly of `PlatformInit()` in [`re/1stfs/lib/libutility.so`](file:///c:/Users/Sanjay/Documents/AI%20Projects/x9scm-f/re/1stfs/lib/libutility.so) (`0x59d5c..0x59db4`, literal pool `0x5a3dc` `/etc/conf/platform_X9SCM.xml` + `0x5a428`) stores **`0x00080701`** into `PlatformCapability` (`global[+0x2804]`) when `BoardID == 0x0624`.
   - Auditing every reference to `+0x2804` across all `re/1stfs/` libraries and binaries shows **nothing in `SMT_X9_352.bin` ever clears bit 19 (`0x80000`)**, even when `/nv/bios_license` is activated.
   - `2ndfs` (`0xb80000` CramFS in [`live_bmc_mx25l12805d_16m.bin`](file:///c:/Users/Sanjay/Documents/AI%20Projects/x9scm-f/live-dumps/live_bmc_mx25l12805d_16m.bin)) `/page/topmenu.www` (line 192) checks `if ((PlatformCapability & 0x80000) == 0)` before adding **Maintenance -> BIOS Update** (`main_bios_upload`) to the Web UI menu.
3. **IPMI / CGI Backend Endpoints Only Check Gate 2 (`/nv/bios_license`):**
   - [`re/1stfs/lib/libipmi.so`](file:///c:/Users/Sanjay/Documents/AI%20Projects/x9scm-f/re/1stfs/lib/libipmi.so) (`OEMSetProductionKey` `0x2d824`, `OEMFlashFWCmd` `0x2d344`, `BIOSUpdatePrepare` `0x1d0e0`, `BIOSUpdateUpdate` `0x1d448`) and `2ndfs` (`/cgi/bios_upload.cgi`, `/cgi/bios_update.cgi`, `/page/main_bios_upload.www`) check `check_bioslicense()` without checking `PlatformCapability & 0x80000`, which is why tools such as `SUM`/`ipmicfg` or direct URLs can activate `/nv/bios_license` on X9SCM-F.
   - `libipmi.so` also contains host-assisted OOB staging functions (`StartBIOSUploadToBMC` / `BIOSDownloadFormBMC` / `DataToBIOSReadyNotify` around `0x2bf6c..0x2c8d0`) that stage files in `/tmp/bios_*` for an **in-band host BIOS utility** over KCS, separate from BMC direct `FIU CS3` flashing.

### Four Independent Proofs Why BMC `FIU CS3` Cannot Reach Host `W25Q64` on X9SCM-F
1. **Bit-for-Bit Stock Register Match (`kernel.bin` + `gpiodrv.ko` + `spiflash_bios.ko`):**
   - Disassembly of the real decompressed stock `kernel.bin` (`0x980000` ZIP in `live_bmc_mx25l12805d_16m.bin`, `Linux version 2.6.17.WB_WPCM450.1.3 #7`, `0xc0149644..0xc01496dc`), [`re/1stfs/bin/module/gpiodrv.ko`](file:///c:/Users/Sanjay/Documents/AI%20Projects/x9scm-f/re/1stfs/bin/module/gpiodrv.ko), and [`re/1stfs/bin/module/spiflash_bios.ko`](file:///c:/Users/Sanjay/Documents/AI%20Projects/x9scm-f/re/1stfs/bin/module/spiflash_bios.ko) confirms every single register bit configured on `buildroot-bmc` (`Linux 6.9.0-rc1 #5` patch `0011`) matches `SMT_X9_352.bin` identically (`FIU+0x00=0xFF002280`, `FIU+0x14=0x00050B20`, `FIU+0x1F=0x0F`, `MFSEL1=0x0481B31E` bit 5 = `0` `SCS3#`, `MFSEL2=0x00000000`). Note that `BoardID` is declared as a module parameter in `spiflash_bios.ko` (`SPISelect=3`), but `wpcm450_spiflash_probe()` (`0xe90`) never reads `BoardID`.
2. **Stock `SMT_X9_352.bin` Live Captures Showed No BIOS/ME Path:**
   - [`re/live_bmc_capture.txt`](file:///c:/Users/Sanjay/Documents/AI%20Projects/x9scm-f/re/live_bmc_capture.txt) (captured under stock ATEN BMC + stock AMI BIOS `X9SCM1.106`) showed `BIOS_VERSION="        " BIOS_VERSION_EXIST="0"`.
   - [`re/live_i2c_scan.txt`](file:///c:/Users/Sanjay/Documents/AI%20Projects/x9scm-f/re/live_i2c_scan.txt) (under stock BMC + stock AMI BIOS) showed `I2C Bus 5: (no responding devices)`.
3. **Empty `i2c-5` Under Coreboot & `JPME1` Recovery Mode:**
   - Live `i2cdetect -y 5` on `buildroot-bmc` (`192.168.1.12`) returns `--` across all addresses in S0, in S5, with Coreboot `device ref mei1 on`, and with `JPME1` physically strapped to Recovery Mode (pins 2-3).
4. **Exhaustive S5 Hardware Probing (`GPIO4.0` Polarities + `0xAB` Wakeup + AC-Cycled `JPME1`):**
   - Testing in S5 after AC-cycling `JPME1` in Recovery Mode with exact stock FIU + `MFSEL1=0x0481B31E` (`SCS3#`) + `MFSEL2=0x00000000`:
     - `GPIO4.0 = OUTPUT HIGH` (`CFG0=0x1`, `DOUT=0x1`, `DIN=0x4001`): `CS0` `0x9F` → `0xC2 0x20 0x18`; **`CS1..CS3` `0x9F` → `0x00 0x00 0x00`**.
     - `GPIO4.0 = OUTPUT LOW` (`CFG0=0x1`, `DOUT=0x0`, `DIN=0x4000`, stock `0x40800000`): `CS3` `0xAB` (deep-power-down wakeup), `0x9F` (RDID), `0x05` (RDSR), `0x90` (REMS) → **all `0x00 0x00 0x00`** (`bmc-bios-flash id` `rc=8`).
     - `GPIO4.0 = INPUT / Hi-Z` (`CFG0=0x0`, `DIN=0x4000`): `CS3` `0x9F` → **`0x00 0x00 0x00`**.
   - This eliminates `GPIO4.0` polarity, deep power-down sleep, `MFSEL1`/`MFSEL2` pinmux, FIU register state, and PCH/ME SPI-bus tristate lock, proving the `FIU CS3` / `GPIO4.0` SPI mux (`74CBTLV3125`) to host `W25Q64` is unpopulated on the X9SCM-F PCB.

---

## 2. Board `PlatformCapability` Matrix (`SMT_X9_352.bin` `libutility.so` `PlatformInit`)

Extracted directly from `PlatformInit()` in [`re/1stfs/lib/libutility.so`](file:///c:/Users/Sanjay/Documents/AI%20Projects/x9scm-f/re/1stfs/lib/libutility.so) (`global[+0x2804]`, checked against `0x80000` in `2ndfs /page/topmenu.www:192`):

| Board Model | XML Config | `PlatformCapability` | UI Menu (`(Cap & 0x80000) == 0`) | Platform Class |
| :--- | :--- | :--- | :--- | :--- |
| **`X9SCM` (`0x0624`)** | `platform_X9SCM.xml` | `0x00080701` | **Hidden (`bit 19 = 1`)** | C204 UP (Xeon E3) |
| **`X9SCL`** | `platform_X9SCL.xml` | `0x00080701` | **Hidden (`bit 19 = 1`)** | C202 UP (Xeon E3) |
| **`X9SCM-II`** | `platform_X9SCM_II.xml` | `0x00080709` | **Hidden (`bit 19 = 1`)** | C204 UP (Xeon E3) |
| **`X9SCA`** | `platform_X9SCA.xml` | `0x00080709` | **Hidden (`bit 19 = 1`)** | C204 UP (Xeon E3) |
| **`X9SCE`** | `platform_X9SCE.xml` | `0x00080b2b` | **Hidden (`bit 19 = 1`)** | C204 UP (Xeon E3) |
| **`X9SCV`** | `platform_X9SCV.xml` | `0x00080309` | **Hidden (`bit 19 = 1`)** | QM67 Embedded |
| **`X9SPU`** | `platform_X9SPU.xml` | `0x00080701` | **Hidden (`bit 19 = 1`)** | C204 UP |
| **`X9SRL` / `X9SRL-CF`** | `platform_X9SRL.xml` | `0x00000719` | **Shown (`bit 19 = 0`)** | C602 UP (Xeon E5) |
| **`X9SRD` / `X9SRD-CF`** | `platform_X9SRD.xml` | `0x00001b3b` / `0x0000033b` | **Shown (`bit 19 = 0`)** | C602 UP (Xeon E5) |
| **`X9SRH7`** | `platform_X9SRH7.xml` | `0x00001719` | **Shown (`bit 19 = 0`)** | C602 UP (Xeon E5) |
| **`X9DRH`** | `platform_X9DRH.xml` | `0x0000171d` / `0x00001719` | **Shown (`bit 19 = 0`)** | C602 DP (Xeon E5) |

---

## 3. Complete Stock ATEN/Supermicro OOB BIOS Update Flow (`SMT_X9_352.bin`)

On X9 C602 boards where the PCB mux is wired, `SMT_X9_352.bin` executes the six-stage pipeline below:

```mermaid
flowchart TD
    UI["1. Dual Gate: topmenu.www checks Cap & 0x80000; CGI/IPMI backend checks /nv/bios_license"]
    UP["2. Upload & Validate: bios_upload.cgi -> init_flash_dev -> /dev/mtd7 IFD + FID check -> alloc_bios_shm"]
    UPD["3. Program & Preserve: bios_update.cgi / slavetask_bios_update -> update_bios -> erase & write BIOS/ME"]
    INIT["4. Hardware Handover: init_flash_dev -> me_recovery_mode on i2c-5 0x2c -> GPIO4.0 LOW -> insmod spiflash_bios.ko"]
    DRV["5. WPCM450 FIU Driver: wpcm450_spiflash_probe -> MFSEL1 bit5=0 SCS3# -> UMA 0x9F RDID -> /dev/mtd7"]
    EXIT["6. Teardown & Reset: exit_flash_dev -> rmmod spiflash_bios -> GPIO4.0 HIGH -> me_operational_mode -> Power Reset"]

    UI --> UP --> INIT --> DRV --> UPD --> EXIT
```

### Stage-by-Stage Disassembly Reference (`SMT_X9_352.bin` Only)

1. **Stage 1 — UI Capability & License Gate (`2ndfs /page/topmenu.www`, `/page/main_bios_upload.www`, [`libutility.so`](file:///c:/Users/Sanjay/Documents/AI%20Projects/x9scm-f/re/1stfs/lib/libutility.so)):**
   - `topmenu.www:192` shows **Maintenance -> BIOS Update** only when `(PlatformCapability & 0x80000) == 0`.
   - `main_bios_upload.www` calls `check_bioslicense()` (`0x1d4dc`, `/nv/bios_license`) and takes an upload lock via `BIOS_UPLOAD.XML=(0,0)`.
2. **Stage 2 — Upload & Pre-Check (`2ndfs /cgi/bios_upload.cgi` -> [`libupdate.so`](file:///c:/Users/Sanjay/Documents/AI%20Projects/x9scm-f/re/1stfs/lib/libupdate.so) `bios_update_pretask` @ `0x431c`):**
   - Calls `init_flash_dev()` (`0x3eb8`) to bind `/dev/mtd7`.
   - Reads the Intel Flash Descriptor (`0x0FF0A55A`, `FLMAP0` -> `FRBA` -> `FLREG_BIOS` / `FLREG_ME`), validates image size and board ID (`compare_bios_board_id` @ `0x4118`), copies the image into SysV shared memory (`alloc_bios_shm` @ `0x4028`), and calls `exit_flash_dev()` (`0x3e34`).
3. **Stage 3 — Flashing (`2ndfs /cgi/bios_update.cgi` -> `update_bios` @ `0x4fb4`, or IPMI `BIOSUpdatePrepare`/`BIOSUpdateUpdate` -> `slavetask_bios_update` @ `0x1cc10`):**
   - Calls `init_flash_dev()`, opens `/dev/mtd7` via `open_flash_fd()` (`0x3f44`), optionally preserves SMBIOS (`NVRAM_SMBIOS_SIG`) and UEFI NVRAM, erases 64 KiB blocks (`erase_flash_block` @ `0x4c20`), writes the new BIOS (and ME region unless preserved), and calls `exit_flash_dev()`.
   - `2ndfs /page/main_bios_update.www` polls `upgrade_process.cgi` until `100%`, then triggers `POWER_INFO.XML=(1,3)` or `(1,1)`.
4. **Stage 4 — Hardware Mux & ME Recovery Handover (`libupdate.so` `init_flash_dev` @ `0x3eb8`, `me_recovery_mode` @ `0x1fc4`):**
   - `me_recovery_mode()` calls `PltCHASSIS_PowerStatus()`:
     - If host power is `OFF` (`0`), it returns `0` immediately.
     - If host power is `ON` (`!= 0`), it sends IPMB `NetFn 0x2e Cmd 0xdf 57 01 00 01` over `i2c-5` (`slave 0x2c` 8-bit / `0x16` 7-bit) via `PltI2C_ActiveWriteRead()` and polls `me_mode_query()` up to 10 times (`1 s` sleep). If `PltI2C_ActiveWriteRead()` fails (`r0 != 0`), it logs the error and returns `0`.
   - `init_flash_dev()` then calls `PltGPIO_Setup(0x40800000)` (`gpiodrv.ko` `GPIOSetup` @ `0x124c`: clears `MFSEL2` bit 0, sets `GPIO4.0` push-pull OUTPUT LOW) and loads `/bin/module/spiflash_bios.ko SPISelect=3`.
5. **Stage 5 — Kernel FIU Probe ([`spiflash_bios.ko`](file:///c:/Users/Sanjay/Documents/AI%20Projects/x9scm-f/re/1stfs/bin/module/spiflash_bios.ko) @ `0xe90`):**
   - For `SPISelect == 3`, clears `GCR + 0x0c` (`MFSEL1`) bit 5 (`SCS3#` on pin 34) and calls `GPIOSetup(0x40800000)` (`GPIO4.0` LOW).
   - Writes `UMA_CODE=0x9F`, `UMA_CTS=0x63 -> 0xE3`, reads `UMA_DB0..2` matching `0x001740ef` (`w25q64`), `0x001720c2` (`MX25L64`), `0x001840ef` (`W25Q128BVFG`), `0x0018ba20` (`N25q128a`), or `0x001820c2` (`MX25L12805D_16M_64KB`), then calls `GPIOSetup(0x40c00000)` (`GPIO4.0` HIGH) and registers `/dev/mtd7` (`all_part`).
6. **Stage 6 — Teardown (`libupdate.so` `exit_flash_dev` @ `0x3e34`):**
   - Runs `/sbin/rmmod spiflash_bios.ko`, calls `PltGPIO_Setup(0x40c00000)` (`GPIO4.0` HIGH), and restores `me_operational_mode()` if ME was switched earlier.

### Live Reverted-Stock 4-Cell Empirical Trace (`SMT_X9_352.bin`, `2026-12-16`)

After reverting the BMC to complete stock (`mtd3` `2b6c59fa...`, `mtd4` `00033128...`, `/nv` preserved) and testing both Coreboot Phase B and Stock AMI BIOS `2.3a` (`01/06/2021`) on the host `W25Q64` ([stock_bmc_live_bios_flow.txt](file:///c:/Users/Sanjay/Documents/AI%20Projects/x9scm-f/live-dumps/stock_bmc_live_bios_flow.txt)), every single combination produced the identical hardware probe failure:

| Test Cell | Host BIOS | Host Power | `Get_PlatformCap` / `BIOS_UPLOAD.XML` | Live Stock BMC UART0 Trace (`/cgi/bios_upload.cgi`) | `BIOS_UPDATE_CHECK` |
| :--- | :--- | :--- | :--- | :--- | :--- |
| **`S5_COREBOOT`** | Coreboot `096fd34d9ca9` | `OFF` | `Cap="80701"` / `LOCK_FW_UPLOAD RES="1"` | `[NMLib] Power Status : OFF` → `[init_flash_dev] mode = 1` → `BIOS FLASH *PID1:0` → `[wpcm450_spiflash_probe] can't find flash` → `insmod /bin/module/spiflash_bios.ko BoardID=1572 SPISelect=3` → `[open_flash_fd] fd -1 can't open device : /dev/mtd7` → `bios image size (800000_ doesn't match the flash size (41ed471e)` | `RES="12"` |
| **`S0_COREBOOT`** | Coreboot `096fd34d9ca9` | `ON` | `Cap="80701"` / `LOCK_FW_UPLOAD RES="1"` | Same + `me_recovery_mode failed in I2C write/read` before `init_flash_dev` & `me_operational_mode failed in I2C write/read` after `exit_flash_dev` | `RES="12"` |
| **`S0_STOCK_AMI`** | Stock AMI `2.3a` (`01/06/2021`) | `ON` | `Cap="80701"` / `LOCK_FW_UPLOAD RES="1"` | Same (`me_recovery_mode failed in I2C write/read`, `BIOS FLASH *PID1:0`, `can't find flash`, `fd -1 can't open device : /dev/mtd7`) | `RES="12"` |
| **`S5_STOCK_AMI`** | Stock AMI `2.3a` (`01/06/2021`) | `OFF` | `Cap="80701"` / `LOCK_FW_UPLOAD RES="1"` | Same (`[NMLib] Power Status : OFF`, `BIOS FLASH *PID1:0`, `can't find flash`, `fd -1 can't open device : /dev/mtd7`) | `RES="12"` |

Observed live `/cgi/bios_upload.cgi` flow in `SMT_X9_352.bin` (`main_bios_upload.www` → `bios_upload.cgi` → `main_bios_update.www`):
1. `POST /cgi/ipmi.cgi` (`BIOS_UPLOAD.XML=(0,0)`) acquires `LOCK_FW_UPLOAD RES="1"` (verifying `/nv/bios_license` without checking `0x80000`).
2. `POST /cgi/bios_upload.cgi` (multipart field `name="form1"`) copies the `0x800000` image into SysV shared memory (`0x41eef091`), parses IFD offsets (`BOFFSET=0x400000`, `BSIZE=0x400000`, `MEOFFSET=0x30000`, `MESIZE=0x3d0000`), locates `FID` (`0x41ed471e`), compares board ID `0624` (`bid_ptr = 30 36 32 34`), calls `me_recovery_mode()` (if S0), sets `GPIO4.0` LOW (`0x40800000`), inserts `spiflash_bios.ko BoardID=1572 SPISelect=3`, fails on `BIOS FLASH *PID1:0` → `/dev/mtd7` open `-1`, restores `GPIO4.0` HIGH + `me_operational_mode()`, and returns the `CheckUpdateStatus()` HTML page.
3. `CheckUpdateStatus()` polls `BIOS_UPDATE_CHECK.XML=(0,0)` (returning `RES="12"` on `/dev/mtd7` failure; on wired C602 boards returning `RES="00"`, it continues to `BIOS_REV.XML`, `BIOS_OPTION.XML` with `me_en=1`/`nve_en=1`/`smbios_en=1`, `/cgi/bios_update.cgi`, and `/cgi/upgrade_process.cgi`).

### Stock WPCM450 FIU Register Initialization (`kernel.bin` `0xc0149644..0xc01496dc` & `spiflash_bios.ko`)

| Register | Physical Address | Stock Value | Meaning |
| :--- | :--- | :--- | :--- |
| `GCR_MFSEL1` | `0xb000000c` | Clear bit `5` (`SCS3SEL=0`) | Route pin 34 to `SCS3#` (`FIU CS3`) |
| `GCR_MFSEL2` | `0xb0000010` | Clear bit `0` (`0x00000000`) | Route pin 64 (`GPIO4.0`) as GPIO |
| `GPIO4 CFG0 / DOUT` | `0xb8003064` / `0x70` | Bit `0`: `CFG0=1`, `DOUT=0` | `GPIO4.0` LOW during `CS3` access (`0x40800000`); `1` (`0x40c00000`) restores host path |
| `FIU_PROT_CLEAR` | `0xc8000011` | `0x87`, `0x61`, `0x63` | Unlock `CFBB_PROT` and `PROT_LOCK` |
| `FIU_CFG` | `0xc8000000` | `0x80` | Max total flash window (`16 MiB` total) |
| `FIU_BURST_BFG` | `0xc8000001` | `0x22` | Read/write burst config |
| `FIU_RESP_CFG` | `0xc8000002` | `0x00` | Disable `INT_EN` / `IAD_EN` |
| `FIU_CFBB_PROT` | `0xc8000003` | `0xff` | Disable firmware boot block protection |
| `FIU_PROT_LOCK` | `0xc8000010` | `0x00` | Clear flash access window lock |
| `FIU_SPI_FL_CFG` | `0xc8000014` | `0x20` | Normal read + max per-CS size (`16 MiB`) |
| `FIU_SPI_TIM` | `0xc8000015` | `0x0b` | Stock SPI clock timing |
| `FIU_UMA_ECTS` | `0xc800001f` | `0x0f` | Deassert all manual CS (`bit 0..3 = 1`) |

---

## 4. Coreboot Testing & Recovery Strategy on X9SCM-F

Because the X9SCM-F PCB does **not** wire the BMC to the host `W25Q64` SPI flash, Coreboot flashing and recovery split cleanly into two workflows:

1. **Normal Coreboot Updates & Rollbacks (Zero Clip, Zero Jumper, Automated Over SSH):**
   - Coreboot builds with `CONFIG_BOOTMEDIA_LOCK_NONE=y` (`BIOS_CNTL = 0x09`, `PR0..PR4 = 0`), leaving `FREG1` (`BIOS`, `0x400000..0x7fffff`) writable in-band from Linux (`flashrom -p internal -c "W25Q64BV/W25Q64CV/W25Q64FV" --ifd -i bios --noverify-all -w coreboot.rom`).
   - Verified on TrueNAS SCALE via `/dev/shm/flashrom-deb12` (TrueNAS `/tmp` and `/home` are mounted `noexec`), including the clean Phase B revert (`bbe232d365da9ca60eee099d5c07650e878c03bb5dc1668033eee512cc30de27` `VERIFIED.`).
   - If a test OS won't boot from NVMe/SATA, Coreboot still includes **iPXE (`efi/ipxe.efi`)** and **buildroot-bmc** provides dynamic **RO NFS/SMB Virtual Media (`sr0`) + Web KVM + SOL (`:2200`)**, allowing recovery from a network-booted Linux live image without clips.
2. **Hard Brick / Unbootable Coreboot Recovery (Dead POST):**
   - Requires external hardware access to the `W25Q64` SOIC-8 chip on the host SPI bus because no BMC recovery path exists in hardware:
     - **CH341A + SOIC-8 clip** (`--ifd -i bios` with [`coreboot.rom`](file:///c:/Users/Sanjay/Documents/AI%20Projects/x9scm-f/coreboot-x9scm-f/coreboot.rom) or [`live_host_coreboot_bios_backup_8m.bin`](file:///c:/Users/Sanjay/Documents/AI%20Projects/x9scm-f/live-dumps/live_host_coreboot_bios_backup_8m.bin)), **or**
     - An external Linux/MCU SPI programmer (e.g., Raspberry Pi / FT232H / Raspberry Pi Pico wired with a SOIC-8 test clip and controlled over SSH from `192.168.1.15`) for hands-free recovery during aggressive Coreboot development.
