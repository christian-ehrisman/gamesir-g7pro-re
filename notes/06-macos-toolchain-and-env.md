# macOS-native build chain & development environment

Set up 2026-12-19 on the Mac (`/Users/christian/re`). Goal: develop, compile,
test and emulate pi32v2/BR23 firmware natively on macOS; only use a tiny
on-demand Alpine VM for `BR23 UBOOT1.00` mass-storage flashing.

## Installed layout

All heavy/downloaded content is gitignored (`toolchains/`, `third_party/`,
`cache/`, VM images). Recreate with:

```sh
scripts/setup-env.sh
source scripts/env.sh
```

| Component | Location / version |
|---|---|
| pi32v2 tool suite (Rust) | `toolchains/pi32v2/` — release `v0.4.0` (sha256 verified): `pi32d`, `pi32emu`, `pi32fw`, `pi32v2ctl` (decoder/spec pinned to `quarkslab/ghidra-jieli` commit `e1bd0707`) |
| pi32v2 LLVM compiler | `~/.pi32v2/pi32v2-llvm-23.1.7-3-macos-arm64/bin/` (clang 23.1.7 from `jvitkauskas/pi32v2-llvm`, installed via `pi32v2ctl setup`); symlinked at `toolchains/jl-toolchain/pi32v2/bin` and on PATH via `scripts/env.sh` |
| JieLi BR23 SDK | `third_party/fw-AC63_BT_SDK/` at commit `fdc018de81629e21e594d677cf05f87d288be0f0` (same as c2-open-firmware pin; 802 MB) |
| Reference firmware repos | `third_party/c2-open-firmware/` (Apache-2.0, Cyclone 2/BR23), `third_party/chitu-pro2-cfw/` (GPL-3.0, Mobapad Pro2-HD/AC6951C BR23 with native macOS Makefile), `third_party/pi32v2-toolchain-macos/` (toolchain source/spec) |
| Flasher | `third_party/jl-uboot-tool/` (Windows/Linux SCSI backend + `data/loaderblobs/usb/br23loader.bin`), used inside VM or on cpc |
| Host Python (probes) | `uv` / Python 3; `yaml`, `crcmod`, `tqdm` available in flash VM (host install optional) |

## Verified working

- `pi32v2ctl verify` in `third_party/pi32v2-toolchain-macos`: vendor
  `llvm-objdump` and `pi32d` agree on all 36 instruction boundaries.
- `pi32d --stats binaries/.../controller-v255/dec/app.bin`: decodes 97.22% of
  141,858 instructions (3,938 unknown) directly from the raw stock `app.bin`.
- `pi32fw info`/`pi32fw funcs` work on stock controller `app.bin`.
- `pi32emu build/g7pro.elf`: runs our pi32v2 ELF (register dump, MMIO trace,
  step budget) — useful for instruction-level tests.
- Cross-build in `impl/g7pro-fw/`: `make fw` compiles `src/startup.S` +
  `src/main.c` + `src/hal_stub.c` + `src/core/g7_input.c` with
  `pi32v2-clang -target pi32v2 -mcpu=r3 -flto`, links with `pi32v2-ld.lld`
  using `ld/br23-g7pro.ld`, and `pi32d` decodes 32/32 instructions of the
  resulting 84-byte `g7pro.bin`.
- Host unit tests in `impl/g7pro-fw/`: `make test` builds with
  ASan/UBSan + `-Werror` and runs 11 checks (identity mapping, remaps to
  gamepad/keyboard/mouse, 6-key rollover).
- `third_party/chitu-pro2-cfw` compiles BR23 sources with our toolchain/SDK;
  its full link currently hits a minor SDK-API drift (`config_vendor_le_bb`
  `const` mismatch vs our c2-pinned SDK commit), not a toolchain problem.

## Firmware project skeleton (`impl/g7pro-fw/`)

```
Makefile                 host tests + pi32v2 cross-build
ld/br23-g7pro.ld         minimal XIP layout at 0x01E000C0 (expand for full SDK)
src/startup.S            XIP entry (cli; stack; call g7_main)
src/main.c               bring-up loop
src/hal_stub.c           placeholder target HAL
src/core/g7_input.c      button bits, bindings, report output mapping
include/g7_input.h       logical buttons, target kinds, g7_output_t
include/g7_hal.h         HAL boundary (time/input/store/log)
tests/test_input.c       host unit test suite
```

Next firmware milestones: port stock board/pin map & drivers; link full SDK
static bitcode libs with LTO (see `third_party/chitu-pro2-cfw/Makefile` and
`ld/pro2hd.ld` for section placement/linker patterns); expand HAL with
SDK-backed input, flash store, USB, Bluetooth Classic HID; package image /
`.ufw` for v2.55 layout; flash via UBOOT and verify.

## On-demand Alpine flash VM (`impl/flash-vm/`)

- Pinned Alpine 3.25.1 aarch64 cloud-init qcow2 (217 MB, sha512 checked),
  qcow2 overlay, 1 vCPU / 512 MB RAM, headless QEMU (`-M virt -accel hvf`),
  UEFI pflash from Homebrew QEMU.
- Cloud-init creates `dev` user with dedicated `id_ed25519` (random
  ephemeral password, not locked, so pubkey SSH works), disables IPv6 default
  route/DHCP ordering issues, installs Python3 + `crcmod`, `pyyaml`,
  `pycryptodomex`, `tqdm`, `doas`, and copies `third_party/jl-uboot-tool`
  (including `scsiio/linuxport.py`) to `~/jl-uboot-tool`.
- `build-vm.sh` self-verifies after first boot: deps import, `~/.flashvm-ready`,
  and `python3 jluboottool.py --help` inside the VM. `vm-start.sh` waits for the
  serial login marker before opening SSH (early hostfwd connections hang on
  banner exchange); `common.sh` bounds SSH waits.
- Verified 2026-12-19: `vm-build` 33 s; `vm-run` boots in ~27 s, prints
  Python 3.14.11, deps-ok, tool-ok, doas uid 0, and powers off cleanly.
  USB passthrough (`--usb`) remains unverified until a controller in UBOOT
  mode is attached to the Mac.
- Scripts:
  - `impl/flash-vm/build-vm.sh` — one-time download/build/first-boot.
  - `impl/flash-vm/vm-start.sh [--usb|--no-usb]` — start on demand; auto
    attaches `usb-host,vendorid=0x4c4a,productid=0x2342` when present.
  - `impl/flash-vm/vm-run.sh [--keep] '<vm shell command>'` — run command,
    then power off automatically.
  - `impl/flash-vm/flash.sh dump <out.bin> [addr] [len] | write <in.bin>
    [addr] | reset | tool '<args>'` — wrapper around `jl-uboot-tool` in VM.
- **USB passthrough verified 2026-12-19** with controller on Mac in UBOOT:
  - QEMU's libusb backend needs root on macOS (`sudo -n`) to detach Apple's
    `IOUSBMassStorageDriver`; `vm-start.sh --usb` now launches QEMU via
    passwordless sudo and resets `vars.fd` each boot (do NOT use
    `-daemonize` on macOS: QEMU's fork crashes in Swift/ObjC init).
  - Alpine's virt kernel has `usb-storage` built in but `sg` as a module:
    inside the VM run `doas modprobe sg`; the device then appears as
    `/dev/sda` and `/dev/sg0`. `flash.sh` loads `sg`, chmods `/dev/sg*`, and
    invokes `jluboottool.py --chip br23 --device /dev/sg0`.
  - Verified read: chip key `0x4317`, online device ID `0xcd7114`, flash
    header `JS_3103_DV` v2.55 read correctly through the VM on the Mac.
  - Note: after `jl-uboot-tool` runs, stopping the QEMU VM/USB release appears
    to reset the controller back to normal firmware (3537:1022); re-enter
    UBOOT (`Xbox + Menu` while plugging USB-C) for each operation/session.
