# Supermicro X9SCM-F SPI Flash Layout, Backup Integrity & Flash Plan

> Consolidated reference for the **16 MiB BMC SPI NOR (`Macronix MX25L12805D`)** and **8 MiB Host BIOS SPI NOR (`Winbond W25Q64BV/CV/FV`)** on the **Supermicro X9SCM-F**, including verified artifact digests, host-OS visibility constraints, and gated flash/rollback procedures.

---

## 1. Verified Pre-POST Baseline Backups

| Target | Artifact Path | Exact Size | Verified SHA-256 | Status |
| :--- | :--- | :--- | :--- | :--- |
| **BMC 16 MiB SPI (`MX25L12805D`)** | [`live_bmc_mx25l12805d_16m.bin`](file:///c:/Users/Sanjay/Documents/AI%20Projects/x9scm-f/live-dumps/live_bmc_mx25l12805d_16m.bin) | `16,777,216` B | `9c3dd3828ff285be64967509ff04b15f6629f36c4367f506bcdbee8ff0ebdf5b` | Read-only `/dev/mtd0` capture verified across LAN + Windows |
| **Host 8 MiB Stock BIOS (3-Round CH341A Full Dump)** | [`live_host_w25q64_stock_3pass_8m.bin`](file:///c:/Users/Sanjay/Documents/AI%20Projects/x9scm-f/live-dumps/live_host_w25q64_stock_3pass_8m.bin) | `8,388,608` B | `80557a30d54c38f69c4ebd690bc3af48bb216676b1abd9eb0c6507528b5b297a` | **3/3 bit-identical CH341A reads (`r1 == r2 == r3`)**, incl. live `FD` (`31c1ce30...`), `GbE` (`b7b92178...`), real `ME` (`251d64d8...`), & AMI `BIOS` (`0975371c...`) |
| **Host 8 MiB Stock BIOS (reconstructed pre-CH341A)** | [`stock_host_reconstructed_8m.bin`](file:///c:/Users/Sanjay/Documents/AI%20Projects/x9scm-f/live-dumps/stock_host_reconstructed_8m.bin) | `8,388,608` B | `b2b713980be333da96ff4de6882a22ba5d744cf66c59856fcc5a4a97368b252e` | Assembled from `live_descriptor` + `live_gbe` + factory `me.bin` + `live_bios` |

> **3-Round Host SPI Integrity Verification (Before Host Coreboot Flash):** Once the BMC is power-cycled and the host is powered on (`bmc-power on`), extract the live host BIOS SPI chip 3 independent times via BMC FIU CS3 (`bmc-bios-mux bmc`, read `/dev/mtdX` three separate passes over SSH/HTTP into `host_stock_r1..r3.bin`, or from TrueNAS `flashrom -p internal -r ...`), confirm all 3 SHA-256 digests match identically (`r1 == r2 == r3`), archive the 3-round-verified image alongside `stock_host_reconstructed_8m.bin`, and restore `bmc-bios-mux host`.

| **Host 8 MiB Known-Good Coreboot Backup (`live-dumps/`)** | [`live_host_coreboot_bios_backup_8m.bin`](file:///c:/Users/Sanjay/Documents/AI%20Projects/x9scm-f/live-dumps/live_host_coreboot_bios_backup_8m.bin) | `8,388,608` B | `b3d9eb725a853a6a89dc5ce238f82993cc304a07692bfe80552df72950e7cb86` | 2-pass verified + live write/erase/restore verified via `/dev/shm/flashrom-deb12` (`--ifd -i bios`) |

---

## 2. Built `buildroot-bmc` (`2026.11`) & Coreboot Release Artifacts

| Artifact | Path | Exact Size | Verified SHA-256 |
| :--- | :--- | :--- | :--- |
| **`buildroot-bmc` Kernel + DTB + Initramfs** (`#5`) | [`zImage-dtb`](file:///c:/Users/Sanjay/Documents/AI%20Projects/x9scm-f/new-bmc/images/zImage-dtb) | `9,621,425` B | `6b1bf6ca8c0f5cb5783c1dc9e766363a06a022982cb9e2573c65ebced8edb0bd` |
| **`buildroot-bmc` `0x180000` MTD Payload** (`mtd3` `firmware`, live flashed + cold-boot verified) | [`buildroot-bmc-payload-0x180000.bin`](file:///c:/Users/Sanjay/Documents/AI%20Projects/x9scm-f/new-bmc/images/buildroot-bmc-payload-0x180000.bin) | `9,633,792` B (`0x180000..0xaaffff`) | `25a677c8fda9b5e1bcc7147a804e11e41732ce630dc802bd06c6d3b1c8de815e` |
| **`buildroot-bmc` Full 16 MiB Cold-Bootable SPI** | [`buildroot-bmc-16m-full.bin`](file:///c:/Users/Sanjay/Documents/AI%20Projects/x9scm-f/new-bmc/images/buildroot-bmc-16m-full.bin) | `16,777,216` B | `4faeb037e63f9b6f5f3ca324d415b0633266912ce488fd314560b5fff40fe3a6` |
| **Coreboot Phase B (`supermicro/x9scm_f` `ca2.0 on`)** | [`coreboot.rom`](file:///c:/Users/Sanjay/Documents/AI%20Projects/x9scm-f/coreboot-x9scm-f/coreboot.rom) | `8,388,608` B (`SI_BIOS` `3de15baf16cb3852c2ba6aa509c49d65e8485e78623da5cec7f2ec5fa6506a6d`) | `bbe232d365da9ca60eee099d5c07650e878c03bb5dc1668033eee512cc30de27` |

---

## 3. Clean 16 MiB BMC SPI Flash Layout (`buildroot-bmc`)

Packaged by [`mk_wpcm_flash.py`](file:///c:/Users/Sanjay/Documents/AI%20Projects/x9scm-f/new-bmc/tools/mk_wpcm_flash.py) and mapped in [`nuvoton-wpcm450-supermicro-x9scm-f.dts`](file:///c:/Users/Sanjay/Documents/AI%20Projects/x9scm-f/new-bmc/board/supermicro/x9scm-f/dts/nuvoton-wpcm450-supermicro-x9scm-f.dts):

| MTD | Partition | Offset Range | Size | Contents & Bootloader Footer Audit |
| :--- | :--- | :--- | :--- | :--- |
| `mtd0` (`ro`) | `spi0.0` (whole chip) | `0x000000`–`0xffffff` | `16 MiB` | `CONFIG_MTD_PARTITIONED_MASTER=y` whole-flash master device |
| `mtd1` (`ro`) | `bootloader` | `0x000000`–`0x03ffff` | `256 KiB` | Stock Winbond WPCM450 Boot Loader `v1.0.14` + `BOOT INFO` Image `0` (`0x40010000`, `65,480` B, footer @ `0x01ffc0`, `0xA0FFFF9F` ones-complement checksum OK) |
| `mtd2` (`rw`) | `nvram` | `0x040000`–`0x17ffff` | `1,280 KiB` | Preserved live factory JFFS2 `/nv` store (`43` files: FRU, SDR, MACs, `/platform.conf`) |
| `mtd3` (`rw`) | `firmware` | `0x180000`–`0xbfffff` | `10.5 MiB` | **LIVE COLD-BOOT VERIFIED:** `buildroot-bmc` Image `3` (`64 B` `GO_LINUX_64B` ARMv5TE trampoline + `zImage-dtb` + `0xFF` pad + `"ATENs_FW"` signature @ `0x9fffb3` (`footer_off - 13`) + Winbond `tfooter` @ `0x9fffc0`, flags `0x07` `-a -c -x`, SDRAM `0x04000000`). Trailing `0xa00000..0xbfffff` verified `0xFF`; stock ATEN `1stFS`/`kernel`/`2ndfs` footers (`0x94ffc0`, `0xa9ffc0`, `0xdcffc0`) wiped. |
| `mtd4` (`rw`) | `data` | `0xc00000`–`0xffffff` | `4 MiB` | Clean user data partition (`0xFF` erased; verified zero stale `0xA0FFFF9F` signatures) |

64 KiB stride scan of [`buildroot-bmc-16m-full.bin`](file:///c:/Users/Sanjay/Documents/AI%20Projects/x9scm-f/new-bmc/images/buildroot-bmc-16m-full.bin) confirmed **only two** `0xA0FFFF9F` Winbond footers exist:
1. `0x01ffc0` — Image `0` (`BOOT INFO`)
2. `0x9fffc0` — Image `3` (`buildroot-bmc`, preceded by required `"ATENs_FW"` tag at `0x9fffb3..0x9fffba` so Supermicro's bootloader clears its failover flag at `0xd78..0xe10`)

---

## 4. Host OS vs. BMC SPI Visibility & Update Paths

* **Can the host OS (`Xeon E3-1280 V2` / `C204 PCH`) directly see the BMC SPI flash?**
  * **No.** Unlike the host BIOS `W25Q64` SPI chip (which switches via `gpio4.0` MUX between the PCH and WPCM450 `FIU CS3`), the BMC `MX25L12805D` (`FIU CS0`) is **wired exclusively to the WPCM450 BMC SoC**. `flashrom -p internal` on the host only sees the host PCH SPI (`8 MiB`), never the BMC SPI chip.
* **Can the BMC be updated from the host OS or directly?**
  * **Indirectly from host OS (when running stock ATEN):** Only via proprietary ATEN OEM IPMI commands over LPC KCS (`0xca2/0xca3`, e.g. Supermicro `ipmicfg`/`yafuflash`/SUM), which sends chunks to the BMC CPU to write its own SPI flash.
  * **Directly on `buildroot-bmc` (Recommended, live-verified):** Update directly from the BMC over SSH (`bmc-fw-update flash-firmware ... --force`, key or password auth enabled), Web UI (`/cgi-bin/bmc-fw-upload` with `"ATENs_FW"` + `0xA0FFFF9F` validation), or TFTP/UART bootloader — leaving `bootloader` (`mtd1`) and factory `nvram` (`mtd2`) untouched. External SOIC-16 SPI clip programming (`buildroot-bmc-16m-full.bin`) also remains available as hardware recovery.

---

## 5. Cold-Boot Flash Status, Proven Host SPI Topology & Rollback

### A. Stock BMC Replacement (`mtd3` `firmware` — Completed & Cold-Boot Verified)
1. Flashed [`buildroot-bmc-payload-0x180000.bin`](file:///c:/Users/Sanjay/Documents/AI%20Projects/x9scm-f/new-bmc/images/buildroot-bmc-payload-0x180000.bin) to `/dev/mtd3` (`firmware`) while wiping trailing `mtd3` and all `mtd4` (`data`) to `0xFF` (`mtd0` whole chip, `mtd1` `bootloader`, and `mtd2` `nvram` left untouched).
2. Readback SHA-256 across all `8,912,896` B of `/dev/mtd3` verified bit-identical (`77e27fd474b49fb6a9a3e9c5320e4dc3e3c53f5d872a4145918cd585a98a351d`).
3. Unattended `reboot` without UART/TFTP intervention counted `Remain 10s .. Remain 1s` cleanly (no `FW UPDATE FAIL-OVER`), executed Image `3` (`buildroot-bmc`), preserved MAC `0c:c4:7a:47:49:d2` from `/nv`, and reached `buildroot-bmc login:` + `HTTP/1.1 200 OK` on `http://192.168.1.12/` with host **OFF**. (**Always power off the host before rebooting or flashing the BMC**: rebooting BMC while host `mgag200` runs behind `00:1e.0 SERR+` wedges C204 PCH standby, requiring a ~15s AC PSU cycle.)

### B. Rolling Back BMC to Stock ATEN Firmware
* Extract bytes `0x180000..0xf7ffff` (`14 MiB`) from [`live_bmc_mx25l12805d_16m.bin`](file:///c:/Users/Sanjay/Documents/AI%20Projects/x9scm-f/live-dumps/live_bmc_mx25l12805d_16m.bin), write `mtd3` (`0x180000..0xbfffff`) and `mtd4` (`0xc00000..0xffffff`) with `flash_erase` + `flashcp`, or program `live_bmc_mx25l12805d_16m.bin` directly via SOIC-16 clip.

### C. Host `W25Q64` Coreboot Flash Status & Next One-Time CH341A UEFI Flash
* **3-Round Raw Backup Complete:** [`live_host_w25q64_stock_3pass_8m.bin`](file:///c:/Users/Sanjay/Documents/AI%20Projects/x9scm-f/live-dumps/live_host_w25q64_stock_3pass_8m.bin) (`SHA-256: 80557a30d54c38f69c4ebd690bc3af48bb216676b1abd9eb0c6507528b5b297a`, 3/3 reads identical; full 8 MiB including real `ME` `251d64d8...`).
* **Initial `supermicro/x9scl` + SeaBIOS Boot Findings (`2026-12-16`):** Native raminit brought up all `32 GiB` ECC DDR3-1600 (`4x 8 GiB`), ME, GbE (`00:19.0` + `04:00.0`), and Matrox G200eW (`05:03.0`), but stopped after `447` lines because `assign_resources()` moved `NCT6776F 2e.2` from `0x3e8 -> 0x3f8`, `x9scl` misconfigured `pcie_rp2..4`/mobile USB gain/`gpio24=HIGH`/`ca2.0 on`, and TrueNAS SCALE requires **UEFI GPT** (`\EFI\debian\grubx64.efi` in `Boot0000` NVRAM).
* **Dedicated `supermicro/x9scm_f` + EDK2 UEFI Build (Flashed & Verified via CH341A):** [`coreboot.rom`](file:///c:/Users/Sanjay/Documents/AI%20Projects/x9scm-f/coreboot-x9scm-f/coreboot.rom) (`c5f128fa65a9156b28716175138bd70ed60ae6e7b39331271fe7f9a40cc0ce7a`, FMAP `RW_MRC_CACHE` `64 KiB` + `SMMSTORE` `256 KiB` + `COREBOOT` with `1,375,268` B free, dual CPU microcodes `0x206a7`/`0x306a9`, EDK2 UEFI + UEFI Shell + `efi/ipxe.efi` + CFR Setup + Matrox `102b:0532` VESA→GOP, fixed COM1 `0x3f8` + WPCM450 SOL `0x3e8` IRQ `10`, `SBPEI`-verified `.gpio24=LOW`, `CONFIG_BOOTMEDIA_LOCK_NONE=y`). Verified full 8 MiB CH341A readback across all 4 IFD regions: `FD` `31c1ce30cb7fbbbf13050cc9928e588b7aa029c1dc99888e6d8f6b58b5b9b93d`, `GbE` `b7b921784f605719666b97d1ec1696eca376a5ba9052fe8c802cbf05126e5ca6`, `ME` `251d64d80553c78f2df1938fcdc4b42fef6600582bc1359c20869192eed987ed`, and `BIOS` `ef0dcfb7682301904a5630b99af307679c3f7ca2d87671213379d6167c1ed6ab`.
* **One-Time CH341A Flash Command (host AC-off; keeps `FD`, `GbE`, live `ME` untouched):**
  * `flashrom -p ch341a_spi -c "W25Q64BV/W25Q64CV/W25Q64FV" --ifd -i bios -w coreboot.rom`
* **Zero-Clip Internal OS Flash / Restore Command (verified live on TrueNAS SCALE via `/dev/shm/flashrom-deb12`):**
  * `sudo LD_LIBRARY_PATH=/dev/shm/flashrom-deb12 /dev/shm/flashrom-deb12/flashrom -p internal -c "W25Q64BV/W25Q64CV/W25Q64FV" --ifd -i bios --noverify-all -w coreboot.rom`
  * *(NEVER wipe or zero Intel ME `FREG2` `0x030000..0x3fffff` on C204 PCH — ME brings up PCH ICC clocks and CPU reset release.)*
* **Online `buildroot-bmc` Update Command (once BMC is up and host is OFF, updates `mtd3` `firmware` without clip):**
  * `flashcp -v /tmp/buildroot-bmc-payload-0x180000.bin /dev/mtd3` (or `bmc-fw-update flash-firmware ... --force`) + SHA-256 readback check + `reboot`
* **Host SPI Note:** Verified strictly against `SMT_X9_352.bin` (`live_bmc_mx25l12805d_16m.bin`): even with `/nv/bios_license` (`SFT-OOB-LIC`) active on this board, `libutility.so` `PlatformInit()` sets bit 19 (`0x80000`, `PlatformCapability=0x00080701`) for `X9SCM` (`0x0624`) so `topmenu.www` hides the UI BIOS Update menu. Testing stock `kernel.bin` + `gpiodrv.ko` + `spiflash_bios.ko` bit-for-bit in S5 (`0011` FIU init, `MFSEL1` bit 5 = `0`, `MFSEL2=0`, `GPIO4.0` LOW/HIGH/Hi-Z + `0xAB` wakeup, and AC-cycled `JPME1` Recovery Mode) still returned `00 00 00` on `CS1..CS3` and empty `i2c-5`, proving `FIU CS3` is not wired to `W25Q64` on X9SCM-F ([stock_bios_update_flow_and_root_cause.md](file:///c:/Users/Sanjay/Documents/AI%20Projects/x9scm-f/docs/stock_bios_update_flow_and_root_cause.md)). Host internal `flashrom` from `/dev/shm/flashrom-deb12` (`BIOS_CNTL = 0x09`) passed 2-pass readback, live sector write/erase, byte-identical restore (`b3d9eb72...`), and the clean Phase B revert (`bbe232d3...` `VERIFIED.`); CH341A clip ([`verify_8m_after_ch341a.bin`](file:///c:/Users/Sanjay/Documents/AI%20Projects/x9scm-f/live-dumps/verify_8m_after_ch341a.bin)) handles dead-POST recovery.
