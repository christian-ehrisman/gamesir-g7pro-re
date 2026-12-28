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
import os
import re
import shutil
import struct
import sys
import threading
import time
import zlib
from collections import deque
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

UF2_BLOCK_SIZE = 512
UF2_MAGIC_START0 = 0x0A324655
UF2_MAGIC_START1 = 0x9E5D5157
UF2_MAGIC_END = 0x0AB16F30

PROJECT_DIR = Path(__file__).resolve().parents[1]
REPO_ROOT = Path(__file__).resolve().parents[3]
DEFAULT_BACKUP = (
    REPO_ROOT / "binaries" / "g7pro-official" / "backups" / "controller-v255-full-flash.bin"
)
DEFAULT_LOADER = (
    REPO_ROOT / "third_party" / "jl-uboot-tool" / "data" / "loaderblobs" / "usb" / "br23loader.bin"
)
DEFAULT_UF2 = PROJECT_DIR / "build" / "g7p_br23_flasher.uf2"
DEFAULT_BOOTSEL_MOUNT = Path("/Volumes/RPI-RP2")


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


def validate_uf2(data: bytes) -> None:
    if not data:
        raise ToolError("UF2 file is empty")
    if len(data) % UF2_BLOCK_SIZE != 0:
        raise ToolError(
            f"UF2 size {len(data)} is not a multiple of {UF2_BLOCK_SIZE} bytes"
        )
    for off in range(0, len(data), UF2_BLOCK_SIZE):
        m0, m1 = struct.unpack_from("<II", data, off)
        mend = struct.unpack_from("<I", data, off + UF2_BLOCK_SIZE - 4)[0]
        if m0 != UF2_MAGIC_START0 or m1 != UF2_MAGIC_START1 or mend != UF2_MAGIC_END:
            raise ToolError(
                f"invalid UF2 magic at block {off // UF2_BLOCK_SIZE} (offset 0x{off:X})"
            )


def load_and_validate_uf2(path: Path) -> bytes:
    path = Path(path)
    try:
        data = path.read_bytes()
    except OSError as exc:
        raise ToolError(f"cannot read UF2 {path}: {exc}") from exc
    validate_uf2(data)
    return data


def is_bootsel_mount(mount: Path) -> bool:
    mount = Path(mount)
    return mount.is_dir() and (mount / "INFO_UF2.TXT").is_file()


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


def parse_info_ok(line: str) -> dict:
    """Parse ``OK key=4317 type=3 id=CD7114`` from the core-1 info command."""
    kv = _parse_kv(line, "OK")
    missing = [key for key in ("key", "type", "id") if key not in kv]
    if missing:
        raise ToolError(f"info reply missing fields {missing}: {line!r}")
    return {
        "key": int(kv["key"], 16),
        "type": int(kv["type"], 10),
        "id": int(kv["id"], 16),
        "raw": line.strip(),
    }


def validate_info(info: dict) -> None:
    if (
        info["key"] != G7P_BR23_CHIP_KEY
        or info["type"] != G7P_BR23_DEV_TYPE
        or info["id"] != G7P_BR23_FLASH_ID
    ):
        raise ToolError(
            "unexpected BR23 identity: "
            f"chip key {info['key']:04X} (expected {G7P_BR23_CHIP_KEY:04X}), "
            f"type {info['type']} (expected {G7P_BR23_DEV_TYPE}), "
            f"flash id {info['id']:06X} (expected {G7P_BR23_FLASH_ID:06X})"
        )


def choose_console_port(
    candidates: list[str],
    data_port: Optional[str],
    preferred: Optional[str] = None,
) -> Optional[str]:
    """Pick the sibling CDC0 console port, never the data port."""
    if preferred and preferred != data_port:
        if not candidates or preferred in candidates:
            return preferred
    others = [port for port in candidates if port != data_port]
    if others:
        # CDC0 is normally the lower-numbered usbmodem interface.
        return sorted(others)[0]
    if preferred and preferred != data_port:
        return preferred
    return None


_DLOG_RE = re.compile(r"^\[\s*\d+\s+us\]")


def console_line_is_important(line: str) -> bool:
    """True for firmware dlog lines and errors; filters TinyUSB chatter."""
    if _DLOG_RE.match(line):
        return True
    upper = line.upper()
    if any(token in upper for token in ("FAILED", "ERROR", "STALL", "TIMEOUT")):
        return True
    return line.startswith(("G7 Pro", "Pico USB", "CORE1", "AUTO FLASH", "STORE"))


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


def uboot_is_ready(st: dict) -> bool:
    """True once core 1 mounted the BR23 UBOOT and INQUIRY identified it."""
    return st.get("uboot") == 1 and st.get("mounted") == 1


def wait_for_uboot(
    link,
    *,
    timeout: float,
    interval: float = 0.25,
    poll_timeout: float = 5.0,
    log_status=None,
) -> dict:
    """Poll status until BR23 UBOOT is mounted and ready (or timeout)."""
    deadline = time.monotonic() + timeout
    last_key = None
    while True:
        try:
            raw = link.command("status", timeout=poll_timeout)
        except TimeoutError as exc:
            raise ToolError(f"timed out waiting for Pico status: {exc}") from exc
        st = parse_status(raw)
        key = (st["uboot"], st["mounted"], st["phase"], st["state"])
        if key != last_key:
            if log_status is not None:
                log_status(st)
            last_key = key
        if st["phase"] in ACTIVE_PHASES:
            raise ToolError(
                f"Pico is already auto-flashing (phase={st['phase']}); wait for it to finish"
            )
        if uboot_is_ready(st):
            return st
        remaining = deadline - time.monotonic()
        if remaining <= 0:
            raise ToolError(
                f"timed out after {timeout:.0f}s waiting for BR23 UBOOT "
                f"(uboot={st['uboot']} mounted={st['mounted']}); if the controller "
                "is attached, power-cycle it while the Pico waits in forced USB_KEY mode"
            )
        time.sleep(min(interval, remaining))


def query_info(
    link,
    *,
    timeout: float,
    interval: float = 0.25,
    poll_timeout: float = 5.0,
    log_status=None,
) -> str:
    """Send info, waiting/retrying across a transient ERR no-uboot."""
    deadline = time.monotonic() + timeout
    while True:
        remaining = deadline - time.monotonic()
        if remaining <= 0:
            raise ToolError("timed out waiting for info reply")
        try:
            reply = link.command("info", timeout=remaining)
        except TimeoutError as exc:
            raise ToolError("timed out waiting for info reply") from exc
        text = reply.strip()
        if text.startswith("OK"):
            return reply
        if "no-uboot" not in text:
            raise ToolError(f"info failed: {reply!r}")
        remaining = deadline - time.monotonic()
        if remaining <= 0:
            raise ToolError(f"info failed: {reply!r}")
        wait_for_uboot(
            link,
            timeout=remaining,
            interval=interval,
            poll_timeout=poll_timeout,
            log_status=log_status,
        )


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


def discover_link(
    port: Optional[str] = None,
    timeout: float = 1.0,
    prefer: Optional[str] = None,
) -> Link:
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
    if prefer and prefer in candidates:
        candidates = [prefer] + [dev for dev in candidates if dev != prefer]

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


class ConsoleTap:
    """Background tee of the Pico CDC0 log console."""

    def __init__(
        self,
        data_port: Optional[str],
        *,
        port: Optional[str] = None,
        log_path: Optional[Path] = None,
        quiet: bool = False,
    ) -> None:
        self.data_port = data_port
        self.preferred = port
        self.log_path = Path(log_path) if log_path else None
        self.quiet = quiet
        self.port: Optional[str] = port
        self._stop = threading.Event()
        self._thread: Optional[threading.Thread] = None
        self._lock = threading.Lock()
        self._log_lock = threading.Lock()
        self._log_file = None
        self._lines: deque[str] = deque(maxlen=200)

    def _resolve_port(self) -> Optional[str]:
        candidates: list[str] = []
        try:
            candidates, _ = _candidate_ports()
        except ToolError:
            pass
        return choose_console_port(candidates, self.data_port, self.preferred)

    def start(self) -> None:
        if self.log_path:
            self.log_path.parent.mkdir(parents=True, exist_ok=True)
            self._log_file = self.log_path.open("w", encoding="utf-8")
        self.port = self.port or self._resolve_port()
        self._thread = threading.Thread(
            target=self._run, name="g7p-console", daemon=True
        )
        self._thread.start()

    def stop(self) -> None:
        self._stop.set()
        if self._thread is not None:
            self._thread.join(timeout=1.5)
            self._thread = None
        with self._log_lock:
            if self._log_file is not None:
                self._log_file.close()
                self._log_file = None

    def tail(self, n: int = 20) -> list[str]:
        with self._lock:
            return list(self._lines)[-n:]

    def _emit(self, line: str) -> None:
        line = line.rstrip("\r\n")
        if not line:
            return
        with self._lock:
            self._lines.append(line)
        with self._log_lock:
            if self._log_file is not None:
                self._log_file.write(line + "\n")
                self._log_file.flush()
        if not self.quiet and console_line_is_important(line):
            print(f"[console] {line}", flush=True)

    def _run(self) -> None:
        try:
            serial, _ = _import_serial()
        except ToolError:
            return
        while not self._stop.is_set():
            port = self._resolve_port()
            if not port:
                self._stop.wait(0.2)
                continue
            self.port = port
            ser = None
            try:
                ser = serial.Serial()
                ser.port = port
                ser.baudrate = 115200
                ser.timeout = 0.1
                ser.write_timeout = 1.0
                ser.dtr = True
                ser.rts = False
                ser.open()
                if not self.quiet:
                    print(f"[console] connected to {port}", flush=True)
                rx = bytearray()
                while not self._stop.is_set():
                    try:
                        chunk = ser.read(256)
                    except Exception:
                        break
                    if not chunk:
                        if not Path(port).exists():
                            break
                        continue
                    rx.extend(chunk)
                    while True:
                        idx = rx.find(b"\n")
                        if idx < 0:
                            break
                        raw = bytes(rx[:idx])
                        del rx[: idx + 1]
                        self._emit(raw.decode("utf-8", errors="replace"))
            except Exception:
                pass
            finally:
                if ser is not None:
                    try:
                        ser.close()
                    except Exception:
                        pass
            self._stop.wait(0.15)


def start_console(
    args: argparse.Namespace, data_port: Optional[str]
) -> Optional[ConsoleTap]:
    if getattr(args, "no_console", False):
        return None
    console = ConsoleTap(
        data_port,
        port=getattr(args, "console_port", None),
        log_path=Path(args.console_log) if getattr(args, "console_log", None) else None,
    )
    console.start()
    if console.port:
        suffix = f" -> {args.console_log}" if getattr(args, "console_log", None) else ""
        print(f"Console tap: {console.port}{suffix}")
    else:
        print("Console tap: waiting for Pico console port")
    return console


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
    console: Optional[ConsoleTap] = None,
) -> dict:
    start = time.monotonic()
    deadline = start + timeout
    dev_link = link
    last_port = link.port if link is not None else None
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
                    dev_link = discover_link(port, timeout=0.8, prefer=last_port)
                except (ToolError, LinkError, OSError, TimeoutError):
                    time.sleep(0.5)
                    continue
                if dev_link.port != last_port:
                    last_port = dev_link.port
                    if console is not None:
                        console.data_port = dev_link.port
                    print(f"Pico data port reconnected: {dev_link.port}")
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
    console: Optional[ConsoleTap] = None
    try:
        link = discover_link(args.port)
        print(f"Pico data port: {link.port}")
        console = start_console(args, link.port)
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
            if st["state"] == "FAILED":
                print(
                    "Staged image header is FAILED; sending sflash to resume it "
                    "(the Pico resets the header to PENDING before auto-flash)."
                )
            elif st["state"] != "PENDING":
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
                console=console,
            )
        else:
            poll_progress(
                args.port,
                timeout=args.timeout,
                interval=args.poll_interval,
                link=link,
                wait_reconnect=False,
                console=console,
            )
        return 0
    finally:
        if link is not None:
            link.close()
        if console is not None:
            console.stop()


def cmd_info(args: argparse.Namespace) -> int:
    link = discover_link(args.port)
    console: Optional[ConsoleTap] = None
    try:
        print(f"Pico data port: {link.port}")
        st = parse_status(link.command("status", timeout=5.0))
        print(format_status(st))
        if st["phase"] in ACTIVE_PHASES:
            raise ToolError(
                f"Pico is already auto-flashing (phase={st['phase']}); wait for it to finish"
            )
        if st["state"] == "PENDING":
            if not args.force:
                raise ToolError(
                    "storage state is PENDING: attaching BR23 UBOOT would trigger auto-flash. "
                    "Run 'clear' first (the staged loader stays in Pico XIP and is validated "
                    "against G7P_BR23_LOADER_CRC32) or pass --force."
                )
            print("WARNING: --force with PENDING; attaching UBOOT may start auto-flash.")
        console = start_console(args, link.port)
        log_status = lambda s: print(format_status(s))
        if not uboot_is_ready(st):
            print(
                f"Waiting up to {args.timeout:.0f}s for BR23 UBOOT mount; if the "
                "controller is attached, power-cycle it while the Pico waits in "
                "forced USB_KEY mode"
            )
            st = wait_for_uboot(
                link,
                timeout=args.timeout,
                log_status=log_status,
            )
        reply = query_info(
            link,
            timeout=args.timeout,
            log_status=log_status,
        )
        text = reply.strip()
        if not text.startswith("OK"):
            raise ToolError(f"info failed: {reply!r}")
        info = parse_info_ok(reply)
        print(
            f"BR23 chip key={info['key']:04X} type={info['type']} "
            f"flash_id={info['id']:06X}"
        )
        validate_info(info)
        print("Identity OK: BR23 chip and SPI NOR flash match expected controller.")
        return 0
    finally:
        if console is not None:
            # Let the CDC0 tee drain the final Pico log lines before closing.
            time.sleep(0.6)
            console.stop()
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
    console: Optional[ConsoleTap] = None
    with discover_link(args.port) as link:
        if getattr(args, "watch", False):
            console = start_console(args, link.port)
        try:
            reply = link.command("rekey", timeout=3.0)
            expect_ok(reply, "rekey")
        except (TimeoutError, LinkError, OSError):
            pass
        print("Pico rebooting into forced USB_KEY mode.")
    if console is not None:
        try:
            time.sleep(args.timeout)
        except KeyboardInterrupt:
            pass
        finally:
            console.stop()
    return 0


def trigger_1200_baud_bootsel(console_port: str, open_serial=None) -> None:
    """Open CDC0 at 1200 baud to trigger usb_device.c's BOOTSEL reset callback."""
    if open_serial is None:
        serial, _ = _import_serial()
        open_serial = serial.Serial
    ser = None
    try:
        ser = open_serial(console_port, baudrate=1200, timeout=0.2)
        time.sleep(0.15)
    except Exception:
        # Immediate USB disconnect while setting line coding is expected.
        pass
    finally:
        if ser is not None:
            try:
                ser.close()
            except Exception:
                pass


def resolve_bootsel_console_port(
    data_port_arg: Optional[str], console_port_arg: Optional[str]
) -> Optional[str]:
    if console_port_arg:
        return console_port_arg
    candidates, _ = _candidate_ports()
    if not candidates:
        return None
    data_port = data_port_arg
    if not data_port:
        for dev in candidates:
            link = None
            try:
                link = Link.open(dev)
                if link.ping(timeout=0.6):
                    data_port = dev
                    break
            except LinkError:
                pass
            finally:
                if link is not None:
                    link.close()
    return choose_console_port(candidates, data_port)


def wait_for_bootsel_mount(
    mount: Path, timeout: float, interval: float = 0.25
) -> Path:
    mount = Path(mount)
    deadline = time.monotonic() + timeout
    while True:
        if is_bootsel_mount(mount):
            return mount
        remaining = deadline - time.monotonic()
        if remaining <= 0:
            raise ToolError(
                f"timed out after {timeout:.0f}s waiting for BOOTSEL volume {mount}; "
                "if 'RP2 Boot' (2E8A:0003) is blocked by macOS 'Allow accessories to connect', "
                "click Allow or hold physical BOOTSEL while replugging the Pico"
            )
        time.sleep(min(interval, remaining))


def cmd_bootsel(args: argparse.Namespace) -> int:
    mount = Path(args.mount)
    uf2_path = Path(args.uf2)
    uf2_data: Optional[bytes] = None
    if not args.no_copy:
        uf2_data = load_and_validate_uf2(uf2_path)
        print(
            f"UF2 OK: {uf2_path} ({len(uf2_data)} bytes, sha256={sha256_bytes(uf2_data)})"
        )

    if is_bootsel_mount(mount):
        print(f"BOOTSEL volume already mounted at {mount}")
    else:
        cport = resolve_bootsel_console_port(args.port, args.console_port)
        if cport:
            print(f"Sending 1200-baud BOOTSEL touch on {cport}")
            trigger_1200_baud_bootsel(cport)
        else:
            print(
                f"No running Pico CDC port found; waiting for BOOTSEL volume at {mount}..."
            )
        wait_for_bootsel_mount(mount, timeout=args.timeout)
        print(f"BOOTSEL volume mounted at {mount}")

    if args.no_copy:
        return 0

    assert uf2_data is not None
    dest = mount / uf2_path.name
    try:
        shutil.copyfile(uf2_path, dest)
        if hasattr(os, "sync"):
            os.sync()
    except OSError as exc:
        # RP2040 bootrom often detaches right as the final UF2 block lands.
        if is_bootsel_mount(mount):
            raise ToolError(f"copying UF2 to {dest} failed: {exc}") from exc
    print(f"Copied {uf2_path.name} -> {dest}")

    if args.no_wait:
        return 0

    time.sleep(0.6)
    with wait_for_link(args.port, timeout=args.timeout) as link:
        print(f"PONG on {link.port}")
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
            "  g7p.py bootsel --uf2 tools/pico-br23-flasher/build/g7p_br23_flasher.uf2\n"
            "  g7p.py stage --image impl/g7pro-fw/build/g7pro-slot.bin\n"
            "  g7p.py info --console-log /tmp/g7p-console.log\n"
            "  g7p.py flash --loader <br23loader.bin> --image <g7pro-slot.bin>\n"
            "  g7p.py flash --timeout 300 --console-log /tmp/g7p-console.log\n"
        ),
    )
    sub = parser.add_subparsers(dest="command", required=True)

    def add_console_args(p: argparse.ArgumentParser) -> None:
        p.add_argument(
            "--console-port",
            help="Pico CDC0 console port (default: sibling of the data port)",
        )
        p.add_argument(
            "--no-console",
            action="store_true",
            help="do not open/tap the Pico CDC0 log console",
        )
        p.add_argument(
            "--console-log",
            help="tee full CDC0 console output to this file",
        )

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
    add_console_args(p)
    p.set_defaults(func=cmd_flash)

    p = sub.add_parser(
        "info",
        parents=[common],
        help="upload loader and query BR23 chip key / flash ID (no controller writes)",
    )
    p.add_argument(
        "--timeout",
        type=float,
        default=45.0,
        help="seconds to wait for loader upload and info reply (default: 45)",
    )
    p.add_argument(
        "--force",
        action="store_true",
        help="allow info while storage is PENDING (attaching UBOOT may auto-flash)",
    )
    add_console_args(p)
    p.set_defaults(func=cmd_info)

    p = sub.add_parser("clear", parents=[common], help="erase Pico storage header")
    p.set_defaults(func=cmd_clear)

    p = sub.add_parser(
        "rekey", parents=[common], help="reboot Pico into forced USB_KEY mode"
    )
    p.add_argument(
        "--watch",
        action="store_true",
        help="keep CDC0 console open after rekey for --timeout seconds",
    )
    p.add_argument(
        "--timeout",
        type=float,
        default=30.0,
        help="seconds to watch console when --watch is set (default: 30)",
    )
    add_console_args(p)
    p.set_defaults(func=cmd_rekey)

    p = sub.add_parser(
        "bootsel",
        parents=[common],
        help="enter Pico BOOTSEL (1200-baud touch on CDC0), copy UF2, wait for PONG",
    )
    p.add_argument(
        "--uf2",
        default=str(DEFAULT_UF2),
        help=f"UF2 firmware to copy to RPI-RP2 (default: {DEFAULT_UF2})",
    )
    p.add_argument(
        "--mount",
        default=str(DEFAULT_BOOTSEL_MOUNT),
        help=f"BOOTSEL volume mount point (default: {DEFAULT_BOOTSEL_MOUNT})",
    )
    p.add_argument(
        "--console-port",
        help="Pico CDC0 console port for 1200-baud touch (default: auto-detect)",
    )
    p.add_argument(
        "--no-copy",
        action="store_true",
        help="enter BOOTSEL and verify mount without copying a UF2",
    )
    p.add_argument(
        "--no-wait",
        action="store_true",
        help="do not wait for PONG after copying the UF2",
    )
    p.add_argument(
        "--timeout",
        type=float,
        default=20.0,
        help="seconds to wait for RPI-RP2 mount and PONG reconnect (default: 20)",
    )
    p.set_defaults(func=cmd_bootsel)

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
