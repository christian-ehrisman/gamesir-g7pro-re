#!/usr/bin/env python3
"""Host tool for the G7 Pro BR23 standalone/inline Pico flasher.

The Pico exposes two CDC serial ports.  The data port answers ``ping`` with
``PONG``; this tool discovers it, stages ``br23loader.bin`` and a G7 Pro
slot-B image into the Pico's on-board store, commits the CRC-covered storage
header, and (optionally) asks the Pico to reboot into forced USB_KEY mode and
auto-flash the controller while polling progress.

Safety checks run by default before any mutating command:
  * the full stock controller backup is present and its SHA-256 matches
    e158b1b4f264257bd62555f9d53393661d88e289457e773868d870e3f640bc16;
  * br23loader.bin is exactly 11264 bytes with the known SHA-256;
  * the image is non-empty and fits the slot-B application area.

Run with pyserial supplied by uv, for example:
  uv run --with pyserial python tools/pico-br23-flasher/tools/g7p.py ping
"""

from __future__ import annotations

import argparse
import hashlib
import struct
import sys
import time
import zlib
from pathlib import Path
from typing import Optional

# ---------------------------------------------------------------------------
# Storage / protocol constants (mirror src/storage_layout.h)
# ---------------------------------------------------------------------------

PICO_STORAGE_SECTOR_SIZE = 0x1000
PICO_STORAGE_HEADER_OFF = 0x00100000
PICO_STORAGE_LOADER_OFF = 0x00101000
PICO_STORAGE_LOADER_AREA_SIZE = 0x00004000
PICO_STORAGE_IMAGE_OFF = 0x00105000
PICO_STORAGE_IMAGE_AREA_SIZE = 0x000FB000

G7P_APP_FLASH_ADDR = 0x00086000
G7P_APP_MAX_LEN = 0x00076000  # [0x86000, 0xFC000), 118 x 4 KiB sectors
G7P_BR23_LOADER_LEN = 0x00002C00  # 11264 bytes
G7P_BR23_FLASH_ID = 0x00CD7114
G7P_BR23_CHIP_KEY = 0x4317
G7P_BR23_DEV_TYPE = 0x03

STORAGE_MAGIC = b"G7PF"
STORAGE_VERSION = 1
STORAGE_HEADER_SIZE = 64
STORAGE_HEADER_CRC_COVER = 28

STATE_EMPTY = 0
STATE_PENDING = 1
STATE_DONE = 2
STATE_FAILED = 3
STATE_NAMES = {
    STATE_EMPTY: "EMPTY",
    STATE_PENDING: "PENDING",
    STATE_DONE: "DONE",
    STATE_FAILED: "FAILED",
}

ACTIVE_PHASES = {"LOADER", "INFO", "FLASH", "RUN_APP"}

BACKUP_SHA256 = "e158b1b4f264257bd62555f9d53393661d88e289457e773868d870e3f640bc16"
BACKUP_SIZE = 1024 * 1024
LOADER_SHA256 = "7384429e33ee1f340fbffe46aa928a0099c163e1374a40f6f9f27468a6f16ddf"

PICO_USB_VID = 0x2E8A
PICO_USB_PID = 0x000A

PROJECT_DIR = Path(__file__).resolve().parents[1]
REPO_ROOT = Path(__file__).resolve().parents[3]
DEFAULT_BACKUP = (
    REPO_ROOT / "binaries" / "g7pro-official" / "backups" / "controller-v255-full-flash.bin"
)
DEFAULT_LOADER = (
    REPO_ROOT / "third_party" / "jl-uboot-tool" / "data" / "loaderblobs" / "usb" / "br23loader.bin"
)


class ToolError(RuntimeError):
    """User-facing error."""


class LinkError(RuntimeError):
    """Serial communication error."""


# ---------------------------------------------------------------------------
# Pure helpers (unit-testable without pyserial or hardware)
# ---------------------------------------------------------------------------


def crc32(data: bytes) -> int:
    """zlib-compatible CRC32 as uint32."""
    return zlib.crc32(data) & 0xFFFFFFFF


def sha256_bytes(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def verify_backup(path: Path) -> str:
    """Verify the full controller backup by size and SHA-256."""
    path = Path(path)
    if not path.is_file():
        raise ToolError(
            f"controller backup not found: {path}\n"
            "Refusing to modify controller storage without a verified backup."
        )
    digest = hashlib.sha256()
    size = 0
    with path.open("rb") as f:
        while True:
            chunk = f.read(1024 * 1024)
            if not chunk:
                break
            size += len(chunk)
            digest.update(chunk)
    actual = digest.hexdigest()
    if size != BACKUP_SIZE or actual != BACKUP_SHA256:
        raise ToolError(
            "controller backup verification FAILED:\n"
            f"  path:   {path}\n"
            f"  size:   {size} (expected {BACKUP_SIZE})\n"
            f"  sha256: {actual}\n"
            f"  expect: {BACKUP_SHA256}"
        )
    return actual


def validate_loader(data: bytes) -> None:
    if len(data) != G7P_BR23_LOADER_LEN:
        raise ToolError(
            f"loader size {len(data)} != expected {G7P_BR23_LOADER_LEN} bytes"
        )
    actual = sha256_bytes(data)
    if actual != LOADER_SHA256:
        raise ToolError(
            f"loader SHA-256 mismatch: {actual} (expected {LOADER_SHA256})"
        )


def validate_image(data: bytes) -> None:
    if not data:
        raise ToolError("image is empty")
    if len(data) > G7P_APP_MAX_LEN:
        raise ToolError(
            f"image size {len(data)} exceeds slot-B maximum {G7P_APP_MAX_LEN} bytes"
        )


def load_and_validate_loader(path: Path) -> bytes:
    path = Path(path)
    try:
        data = path.read_bytes()
    except OSError as exc:
        raise ToolError(f"cannot read loader {path}: {exc}") from exc
    validate_loader(data)
    return data


def load_and_validate_image(path: Path) -> bytes:
    path = Path(path)
    try:
        data = path.read_bytes()
    except OSError as exc:
        raise ToolError(f"cannot read image {path}: {exc}") from exc
    validate_image(data)
    return data


def pad_to_sector(data: bytes, sector_size: int = PICO_STORAGE_SECTOR_SIZE) -> bytes:
    if sector_size <= 0:
        raise ValueError("sector_size must be positive")
    rem = len(data) % sector_size
    if rem == 0:
        return data
    return data + b"\xFF" * (sector_size - rem)


def plan_sector_uploads(data: bytes, area_size: int) -> list[tuple[int, bytes, int]]:
    """Pad data with 0xFF to 4 KiB sectors and return (offset, sector, crc32)."""
    padded = pad_to_sector(data)
    if len(padded) > area_size:
        raise ToolError(
            f"padded image {len(padded)} bytes exceeds storage area {area_size} bytes"
        )
    uploads: list[tuple[int, bytes, int]] = []
    for off in range(0, len(padded), PICO_STORAGE_SECTOR_SIZE):
        sector = padded[off : off + PICO_STORAGE_SECTOR_SIZE]
        uploads.append((off, sector, crc32(sector)))
    return uploads


def format_sector_command(kind: str, offset: int, sector: bytes) -> str:
    if kind not in ("sloader", "simage"):
        raise ValueError(f"invalid upload kind: {kind}")
    if len(sector) != PICO_STORAGE_SECTOR_SIZE:
        raise ValueError(
            f"sector length {len(sector)} != {PICO_STORAGE_SECTOR_SIZE}"
        )
    return f"{kind} {offset} {len(sector)} {crc32(sector):08X}"


def format_commit_command(
    loader_len: int,
    image_len: int,
    app_addr: int = G7P_APP_FLASH_ADDR,
) -> str:
    return f"scommit {loader_len} {image_len} 0x{app_addr:X}"


def build_storage_header(
    *,
    loader_len: int,
    loader_crc: int,
    image_len: int,
    image_crc: int,
    app_addr: int,
    state: int,
) -> bytes:
    """Build the 64-byte little-endian G7pStorageHeader and its CRC."""
    body = struct.pack(
        "<4sHHIIIII",
        STORAGE_MAGIC,
        STORAGE_VERSION,
        state,
        loader_len,
        loader_crc,
        image_len,
        image_crc,
        app_addr,
    )
    if len(body) != STORAGE_HEADER_CRC_COVER:
        raise AssertionError("unexpected header layout")
    header_crc = crc32(body[:STORAGE_HEADER_CRC_COVER])
    header = body + struct.pack("<I", header_crc) + b"\x00" * 32
    if len(header) != STORAGE_HEADER_SIZE:
        raise AssertionError("unexpected header size")
    return header


def parse_storage_header(blob: bytes) -> dict:
    """Validate and decode a 64-byte G7pStorageHeader."""
    if len(blob) < STORAGE_HEADER_SIZE:
        raise ValueError("header shorter than 64 bytes")
    (
        magic,
        version,
        state,
        loader_len,
        loader_crc,
        image_len,
        image_crc,
        app_addr,
        header_crc,
    ) = struct.unpack_from("<4sHHIIIIII", blob, 0)
    if magic != STORAGE_MAGIC:
        raise ValueError(f"bad magic {magic!r}")
    if version != STORAGE_VERSION:
        raise ValueError(f"bad version {version}")
    if state not in STATE_NAMES:
        raise ValueError(f"bad state {state}")
    if crc32(blob[:STORAGE_HEADER_CRC_COVER]) != header_crc:
        raise ValueError("header CRC mismatch")
    return {
        "magic": magic.decode("ascii"),
        "version": version,
        "state": state,
        "state_name": STATE_NAMES[state],
        "loader_len": loader_len,
        "loader_crc": loader_crc,
        "image_len": image_len,
        "image_crc": image_crc,
        "app_addr": app_addr,
        "header_crc": header_crc,
    }


def _parse_kv(line: str, prefix: str = "OK") -> dict[str, str]:
    text = line.strip()
    if not text.startswith(prefix):
        raise ToolError(f"unexpected device reply: {line!r}")
    rest = text[len(prefix) :].strip()
    out: dict[str, str] = {}
    for token in rest.split():
        if "=" in token:
            key, value = token.split("=", 1)
            out[key] = value
        else:
            out.setdefault("_raw", "")
    return out


def parse_status(line: str) -> dict:
    """Parse the core-0 ``status`` response line."""
    kv = _parse_kv(line, "OK")
    required = (
        "uboot",
        "mounted",
        "hdr",
        "state",
        "loader_len",
        "image_len",
        "app_addr",
        "loader_crc",
        "image_crc",
        "phase",
        "done",
        "total",
        "err",
        "current",
    )
    missing = [key for key in required if key not in kv]
    if missing:
        raise ToolError(f"status reply missing fields {missing}: {line!r}")
    return {
        "uboot": int(kv["uboot"], 10),
        "mounted": int(kv["mounted"], 10),
        "hdr": int(kv["hdr"], 10),
        "state": kv["state"],
        "loader_len": int(kv["loader_len"], 10),
        "image_len": int(kv["image_len"], 10),
        "app_addr": int(kv["app_addr"], 16),
        "loader_crc": int(kv["loader_crc"], 16),
        "image_crc": int(kv["image_crc"], 16),
        "phase": kv["phase"],
        "done": int(kv["done"], 10),
        "total": int(kv["total"], 10),
        "err": int(kv["err"], 10),
        "current": int(kv["current"], 16),
        "raw": line.strip(),
    }


def parse_commit_ok(line: str) -> tuple[int, int]:
    """Parse ``OK state=PENDING loader_crc=... image_crc=...``."""
    kv = _parse_kv(line, "OK")
    if kv.get("state") != "PENDING":
        raise ToolError(f"commit did not enter PENDING: {line!r}")
    if "loader_crc" not in kv or "image_crc" not in kv:
        raise ToolError(f"commit reply missing CRCs: {line!r}")
    return int(kv["loader_crc"], 16), int(kv["image_crc"], 16)


def expect_ok(line: str, what: str) -> str:
    text = line.strip()
    if not text.startswith("OK"):
        raise ToolError(f"{what} failed: {line!r}")
    return text


def format_status(st: dict) -> str:
    return (
        f"state={st['state']} hdr={st['hdr']} uboot={st['uboot']} mounted={st['mounted']} "
        f"phase={st['phase']} sectors={st['done']}/{st['total']} err={st['err']} "
        f"current={st['current']:06X} image_len={st['image_len']} "
        f"image_crc={st['image_crc']:08X}"
    )


# ---------------------------------------------------------------------------
# Serial transport / discovery
# ---------------------------------------------------------------------------


def _import_serial():
    try:
        import serial
        from serial.tools import list_ports
    except ImportError as exc:  # pragma: no cover - depends on environment
        raise ToolError(
            "pyserial is required; run e.g.\n"
            "  uv run --with pyserial python tools/pico-br23-flasher/tools/g7p.py ..."
        ) from exc
    return serial, list_ports


class Link:
    """One line-oriented command link to the Pico data CDC port."""

    def __init__(self, port: str, ser) -> None:
        self.port = port
        self._ser = ser
        self._rx = bytearray()

    @classmethod
    def open(cls, port: str, timeout: float = 0.05) -> "Link":
        serial, _ = _import_serial()
        ser = serial.Serial()
        ser.port = port
        ser.baudrate = 115200
        ser.timeout = timeout
        ser.write_timeout = 10.0
        ser.dsrdtr = False
        ser.rtscts = False
        try:
            ser.open()
        except Exception as exc:
            raise LinkError(f"{port}: cannot open: {exc}") from exc
        return cls(port, ser)

    def close(self) -> None:
        try:
            self._ser.close()
        except Exception:
            pass

    def __enter__(self) -> "Link":
        return self

    def __exit__(self, exc_type, exc, tb) -> None:
        self.close()

    def read_line(self, timeout: float = 5.0) -> str:
        deadline = time.monotonic() + timeout
        while True:
            idx = self._rx.find(b"\n")
            if idx >= 0:
                raw = bytes(self._rx[:idx])
                del self._rx[: idx + 1]
                return raw.decode("utf-8", errors="replace").strip("\r")
            if time.monotonic() > deadline:
                raise TimeoutError(
                    f"{self.port}: timed out waiting for reply"
                )
            try:
                waiting = self._ser.in_waiting
                chunk = self._ser.read(waiting if waiting > 0 else 1)
            except Exception as exc:
                raise LinkError(f"{self.port}: read failed: {exc}") from exc
            if chunk:
                self._rx.extend(chunk)
            else:
                time.sleep(0.005)

    def command(
        self,
        line: str,
        payload: Optional[bytes] = None,
        timeout: float = 5.0,
    ) -> str:
        data = line.encode("ascii") + b"\n"
        if payload is not None:
            data += payload
        try:
            self._ser.write(data)
            self._ser.flush()
        except Exception as exc:
            raise LinkError(f"{self.port}: write failed: {exc}") from exc
        return self.read_line(timeout=timeout)

    def ping(self, timeout: float = 1.0) -> bool:
        try:
            return self.command("ping", timeout=timeout).strip() == "PONG"
        except (LinkError, TimeoutError):
            return False


def _candidate_ports() -> tuple[list[str], list]:
    _, list_ports = _import_serial()
    ports = list(list_ports.comports())
    primary = [
        p.device
        for p in ports
        if getattr(p, "vid", None) == PICO_USB_VID
        and getattr(p, "pid", None) == PICO_USB_PID
    ]
    if primary:
        return primary, ports
    # Some OS/driver combinations hide vid/pid; match the advertised strings.
    secondary = []
    for p in ports:
        text = " ".join(
            str(x or "")
            for x in (
                getattr(p, "product", ""),
                getattr(p, "description", ""),
                getattr(p, "manufacturer", ""),
            )
        )
        if "G7 Pro BR23" in text:
            secondary.append(p.device)
    return secondary, ports


def _format_ports(ports: list) -> str:
    if not ports:
        return "  (none)"
    lines = []
    for p in ports:
        vid = getattr(p, "vid", None)
        pid = getattr(p, "pid", None)
        dev = getattr(p, "device", "")
        product = getattr(p, "product", "") or getattr(p, "description", "")
        usb = f"{vid:04X}:{pid:04X}" if vid is not None and pid is not None else "-"
        lines.append(f"  {dev} [{usb}] {product}")
    return "\n".join(lines)


def discover_link(port: Optional[str] = None, timeout: float = 1.0) -> Link:
    if port:
        link = Link.open(port)
        if link.ping(timeout=timeout):
            return link
        link.close()
        raise ToolError(
            f"{port} did not answer 'ping' with PONG (is it the data CDC port?)"
        )

    candidates, all_ports = _candidate_ports()
    if not candidates:
        raise ToolError(
            "no Pico USB CDC ports found. Attach the Pico data USB port and check:\n"
            + _format_ports(all_ports)
        )

    for dev in candidates:
        link = None
        try:
            link = Link.open(dev)
            if link.ping(timeout=timeout):
                return link
        except LinkError:
            pass
        if link is not None:
            link.close()
    raise ToolError(
        "no Pico data port answered PONG. Ports tried:\n"
        + "\n".join(f"  {dev}" for dev in candidates)
        + "\nAll ports:\n"
        + _format_ports(all_ports)
    )


def wait_for_link(port: Optional[str], timeout: float) -> Link:
    deadline = time.monotonic() + timeout
    last_error: Optional[Exception] = None
    while time.monotonic() < deadline:
        try:
            return discover_link(port, timeout=0.8)
        except (ToolError, LinkError, OSError, TimeoutError) as exc:
            last_error = exc
            time.sleep(0.5)
    raise ToolError(f"timed out waiting for Pico data port to reconnect: {last_error}")


# ---------------------------------------------------------------------------
# Operations
# ---------------------------------------------------------------------------


def verify_mutation_backup(args: argparse.Namespace) -> None:
    if args.no_backup_check:
        print("WARNING: --no-backup-check set; skipping controller backup hash check.")
        return
    verify_backup(Path(args.backup))
    print(f"Backup verified: {args.backup} sha256={BACKUP_SHA256}")


def upload_data(link: Link, kind: str, data: bytes, area_size: int, label: str) -> None:
    uploads = plan_sector_uploads(data, area_size)
    total = len(uploads)
    print(f"Uploading {label}: {len(data)} bytes in {total} padded 4 KiB sectors")
    for index, (off, sector, _crc) in enumerate(uploads, 1):
        line = format_sector_command(kind, off, sector)
        reply = link.command(line, payload=sector, timeout=15.0)
        if reply.strip() != "OK":
            raise ToolError(
                f"{label} sector {index}/{total} (offset 0x{off:X}) failed: {reply!r}"
            )
        if index == 1 or index == total or index % 16 == 0:
            print(f"  {label}: {index}/{total} sectors")
    print(f"  {label}: upload OK")


def preflight_stage(link: Link) -> dict:
    st = parse_status(link.command("status", timeout=5.0))
    if st["phase"] in ACTIVE_PHASES:
        raise ToolError(
            "Pico is already auto-flashing "
            f"(phase={st['phase']} sectors={st['done']}/{st['total']}); "
            "wait for it to finish or reset the Pico"
        )
    if st["state"] == "PENDING":
        raise ToolError(
            "Pico storage is already PENDING; run 'flash' to write it or "
            "'clear' before staging a different image"
        )
    return st


def stage_with_link(link: Link, loader: bytes, image: bytes) -> dict:
    loader_crc = crc32(loader)
    image_crc = crc32(image)
    upload_data(
        link, "sloader", loader, PICO_STORAGE_LOADER_AREA_SIZE, "loader"
    )
    upload_data(link, "simage", image, G7P_APP_MAX_LEN, "image")
    commit_line = format_commit_command(
        len(loader), len(image), G7P_APP_FLASH_ADDR
    )
    reply = link.command(commit_line, timeout=10.0)
    dev_loader_crc, dev_image_crc = parse_commit_ok(reply)
    if dev_loader_crc != loader_crc or dev_image_crc != image_crc:
        raise ToolError(
            "commit CRC mismatch:\n"
            f"  loader crc device={dev_loader_crc:08X} host={loader_crc:08X}\n"
            f"  image  crc device={dev_image_crc:08X} host={image_crc:08X}"
        )
    print(
        "Committed PENDING header: "
        f"loader={len(loader)}B crc={loader_crc:08X}, "
        f"image={len(image)}B crc={image_crc:08X}, app_addr=0x{G7P_APP_FLASH_ADDR:X}"
    )
    return {
        "loader_len": len(loader),
        "loader_crc": loader_crc,
        "image_len": len(image),
        "image_crc": image_crc,
    }


def send_sflash(link: Link) -> str:
    """Send sflash. Returns 'reboot' or 'active'."""
    try:
        reply = link.command("sflash", timeout=3.0)
    except (TimeoutError, LinkError, OSError):
        print("sflash: link dropped (Pico rebooted immediately)")
        return "reboot"
    text = reply.strip()
    if text.startswith("OK"):
        print("sflash: OK rekey - Pico rebooting into forced USB_KEY auto-flash")
        return "reboot"
    if text.startswith("ERR busy-flash"):
        print("sflash: auto-flash is already active")
        return "active"
    raise ToolError(f"sflash failed: {reply!r}")


def poll_progress(
    port: Optional[str],
    *,
    timeout: float,
    interval: float,
    link: Optional[Link],
    wait_reconnect: bool,
) -> dict:
    start = time.monotonic()
    deadline = start + timeout
    dev_link = link
    last_key = None
    print(
        "Waiting for auto-flash progress. If the controller is attached, "
        "unplug/replug it from the Pico adapter when asked so forced USB_KEY "
        "can reset the BR23 boot ROM."
    )
    try:
        while time.monotonic() < deadline:
            if dev_link is None:
                try:
                    dev_link = discover_link(port, timeout=0.8)
                except (ToolError, LinkError, OSError, TimeoutError):
                    time.sleep(0.5)
                    continue
            try:
                raw = dev_link.command("status", timeout=3.0)
            except (LinkError, TimeoutError, OSError):
                dev_link.close()
                dev_link = None
                time.sleep(0.5)
                continue

            st = parse_status(raw)
            key = (
                st["state"],
                st["phase"],
                st["done"],
                st["total"],
                st["err"],
                st["current"],
            )
            if key != last_key:
                elapsed = time.monotonic() - start
                print(f"[{elapsed:6.1f}s] {format_status(st)}")
                last_key = key
            if st["state"] == "DONE":
                print(
                    "DONE: controller slot image written and verified; "
                    "controller booted the new firmware."
                )
                return st
            if st["state"] == "FAILED":
                raise ToolError(
                    f"auto-flash FAILED: phase={st['phase']} err={st['err']} "
                    f"sectors={st['done']}/{st['total']} current={st['current']:06X}"
                )
            time.sleep(interval)
        raise ToolError(
            f"timed out after {timeout:.0f}s waiting for auto-flash; "
            "if progress stayed at WAIT_KEY, power-cycle/unplug-replug the controller "
            "while the Pico is in forced USB_KEY mode, then retry status/flash"
        )
    finally:
        if dev_link is not None:
            dev_link.close()


def cmd_ping(args: argparse.Namespace) -> int:
    with discover_link(args.port) as link:
        print(f"PONG on {link.port}")
    return 0


def cmd_status(args: argparse.Namespace) -> int:
    with discover_link(args.port) as link:
        if not args.watch:
            reply = link.command("status", timeout=5.0)
            st = parse_status(reply)
            print(f"{link.port}: {st['raw']}")
            print(format_status(st))
            return 0
        last = None
        try:
            while True:
                try:
                    reply = link.command("status", timeout=5.0)
                    st = parse_status(reply)
                    key = (
                        st["state"],
                        st["phase"],
                        st["done"],
                        st["total"],
                        st["err"],
                        st["current"],
                    )
                    if key != last:
                        print(format_status(st), flush=True)
                        last = key
                except (LinkError, TimeoutError, OSError) as exc:
                    print(f"link error: {exc}", file=sys.stderr)
                    break
                time.sleep(args.interval)
        except KeyboardInterrupt:
            pass
    return 0


def cmd_stage(args: argparse.Namespace) -> int:
    verify_mutation_backup(args)
    loader = load_and_validate_loader(Path(args.loader))
    image = load_and_validate_image(Path(args.image))
    print(f"Loader OK: {len(loader)} bytes sha256={LOADER_SHA256}")
    print(f"Image OK: {len(image)} bytes crc32={crc32(image):08X}")
    with discover_link(args.port) as link:
        print(f"Pico data port: {link.port}")
        preflight_stage(link)
        stage_with_link(link, loader, image)
    return 0


def cmd_flash(args: argparse.Namespace) -> int:
    if bool(args.loader) != bool(args.image):
        raise ToolError("--loader and --image must be given together")
    verify_mutation_backup(args)

    link: Optional[Link] = None
    try:
        link = discover_link(args.port)
        print(f"Pico data port: {link.port}")
        if args.loader:
            loader = load_and_validate_loader(Path(args.loader))
            image = load_and_validate_image(Path(args.image))
            print(f"Loader OK: {len(loader)} bytes sha256={LOADER_SHA256}")
            print(f"Image OK: {len(image)} bytes crc32={crc32(image):08X}")
            preflight_stage(link)
            stage_with_link(link, loader, image)
        else:
            st = parse_status(link.command("status", timeout=5.0))
            print(format_status(st))
            if st["state"] != "PENDING":
                raise ToolError(
                    "no PENDING staged image; pass --loader and --image to stage first"
                )

        mode = send_sflash(link)
        if args.no_wait:
            print("Requested flash; not waiting for progress (--no-wait).")
            return 0
        if mode == "reboot":
            link.close()
            link = None
            time.sleep(0.6)
            poll_progress(
                args.port,
                timeout=args.timeout,
                interval=args.poll_interval,
                link=None,
                wait_reconnect=True,
            )
        else:
            poll_progress(
                args.port,
                timeout=args.timeout,
                interval=args.poll_interval,
                link=link,
                wait_reconnect=False,
            )
        return 0
    finally:
        if link is not None:
            link.close()


def cmd_clear(args: argparse.Namespace) -> int:
    verify_mutation_backup(args)
    with discover_link(args.port) as link:
        reply = link.command("sclear", timeout=10.0)
        expect_ok(reply, "sclear")
        print("Storage header cleared (EMPTY).")
    return 0


def cmd_rekey(args: argparse.Namespace) -> int:
    verify_mutation_backup(args)
    with discover_link(args.port) as link:
        reply = link.command("rekey", timeout=3.0)
        expect_ok(reply, "rekey")
        print("Pico rebooting into forced USB_KEY mode.")
    return 0


def build_parser() -> argparse.ArgumentParser:
    common = argparse.ArgumentParser(add_help=False)
    common.add_argument(
        "--port",
        help="Pico data CDC serial port (default: auto-detect by ping/PONG)",
    )
    common.add_argument(
        "--no-backup-check",
        action="store_true",
        help="skip backup SHA-256 verification (only for explicit synthetic tests)",
    )
    common.add_argument(
        "--backup",
        default=str(DEFAULT_BACKUP),
        help=f"full stock controller backup (default: {DEFAULT_BACKUP})",
    )

    parser = argparse.ArgumentParser(
        description="G7 Pro BR23 Pico flasher host tool",
        formatter_class=argparse.RawDescriptionHelpFormatter,
        epilog=(
            "Examples:\n"
            "  g7p.py ping\n"
            "  g7p.py stage --image impl/g7pro-fw/build/g7pro-slot.bin\n"
            "  g7p.py flash --loader <br23loader.bin> --image <g7pro-slot.bin>\n"
            "  g7p.py flash --timeout 300\n"
        ),
    )
    sub = parser.add_subparsers(dest="command", required=True)

    p = sub.add_parser("ping", parents=[common], help="discover the data port")
    p.set_defaults(func=cmd_ping)

    p = sub.add_parser("status", parents=[common], help="show storage/auto-flash status")
    p.add_argument("--watch", action="store_true", help="poll status until interrupted")
    p.add_argument("--interval", type=float, default=0.5, help="watch interval seconds")
    p.set_defaults(func=cmd_status)

    p = sub.add_parser(
        "stage",
        parents=[common],
        help="upload loader+image into Pico storage and commit PENDING header",
    )
    p.add_argument(
        "--loader",
        default=str(DEFAULT_LOADER),
        help=f"br23loader.bin (default: {DEFAULT_LOADER})",
    )
    p.add_argument("--image", required=True, help="G7 Pro slot-B image (g7pro-slot.bin)")
    p.set_defaults(func=cmd_stage)

    p = sub.add_parser(
        "flash",
        parents=[common],
        help="stage (if --loader/--image given), send sflash, poll auto-flash progress",
    )
    p.add_argument("--loader", help="br23loader.bin (with --image: stage before flash)")
    p.add_argument("--image", help="G7 Pro slot-B image (with --loader: stage before flash)")
    p.add_argument(
        "--timeout",
        type=float,
        default=300.0,
        help="seconds to wait for DONE/FAILED progress (default: 300)",
    )
    p.add_argument(
        "--poll-interval", type=float, default=0.5, help="status poll interval seconds"
    )
    p.add_argument(
        "--no-wait",
        action="store_true",
        help="send sflash and return without polling progress",
    )
    p.set_defaults(func=cmd_flash)

    p = sub.add_parser("clear", parents=[common], help="erase Pico storage header")
    p.set_defaults(func=cmd_clear)

    p = sub.add_parser(
        "rekey", parents=[common], help="reboot Pico into forced USB_KEY mode"
    )
    p.set_defaults(func=cmd_rekey)

    return parser


def main(argv: Optional[list[str]] = None) -> int:
    parser = build_parser()
    args = parser.parse_args(argv)
    try:
        return args.func(args)
    except ToolError as exc:
        print(f"error: {exc}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
