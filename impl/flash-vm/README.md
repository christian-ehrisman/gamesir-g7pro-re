# On-demand Alpine flash VM

Tiny, on-demand Linux VM used **only** for `BR23 UBOOT1.00` USB Mass Storage
access (`4c4a:2342`) when flashing/dumping the controller from the Mac. No VM
runs when you are not flashing; normal development is native macOS.

- Image: Alpine 3.25.1 aarch64 cloud image (pinned, sha512-checked), qcow2
  overlay, 1 vCPU / 512 MB RAM / ~217 MB base.
- Headless QEMU (HVF), SSH on `127.0.0.1:2222`, dedicated key
  `id_ed25519` (gitignored).
- Contains Python 3 + `crcmod`, `pyyaml`, `pycryptodomex`, `tqdm` and
  `~/jl-uboot-tool` preinstalled.

## One-time setup

```sh
impl/flash-vm/build-vm.sh
```

The build verifies the base image sha512, boots once, installs the Python
deps and `~/jl-uboot-tool`, runs VM checks (deps import + `jluboottool.py
--help`), then powers off.

## Usage

```sh
# shell / arbitrary command, VM starts + stops automatically
impl/flash-vm/vm-run.sh 'cd ~/jl-uboot-tool && python3 jluboottool.py --chip br23 "dump 0 64"'

# higher-level helper (controller must be in UBOOT: hold Xbox+Menu while plugging USB-C)
impl/flash-vm/flash.sh dump  ../binaries/g7pro-official/backups/controller-full.bin
impl/flash-vm/flash.sh reset
```

USB passthrough is added automatically when a `4c4a` device is present on the
Mac (or force with `vm-run.sh --usb ...`). The VM-only path is verified; USB
passthrough itself has not been tested yet because it needs a controller in
UBOOT mode attached to the Mac. If macOS refuses to release the USB
mass-storage device to QEMU, keep `cpc` as the fallback flash bench; see
`notes/05-hardware-update-path-and-backup.md`.

## Files (all generated/ignored)

`alpine-*.qcow2` base, `flash-vm.qcow2` overlay, `vars.fd`, `seed.iso`,
`id_ed25519*`, `qemu.pid`, `serial.log`, `qemu.log`, `seed/`.
