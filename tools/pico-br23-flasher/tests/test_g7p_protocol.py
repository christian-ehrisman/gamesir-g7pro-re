import struct
import sys
import tempfile
import unittest
from pathlib import Path

TOOLS_DIR = Path(__file__).resolve().parents[1] / "tools"
sys.path.insert(0, str(TOOLS_DIR))

import g7p  # noqa: E402


class TestCrcAndHeader(unittest.TestCase):
    def test_crc32_vectors(self):
        self.assertEqual(g7p.crc32(b""), 0)
        self.assertEqual(g7p.crc32(b"123456789"), 0xCBF43926)
        self.assertEqual(g7p.crc32(b"\x00" * 4096), g7p.crc32(bytes(4096)))

    def test_header_layout_offsets_and_roundtrip(self):
        hdr = g7p.build_storage_header(
            loader_len=g7p.G7P_BR23_LOADER_LEN,
            loader_crc=0x11223344,
            image_len=427959,
            image_crc=0xAABBCCDD,
            app_addr=g7p.G7P_APP_FLASH_ADDR,
            state=g7p.STATE_PENDING,
        )
        self.assertEqual(len(hdr), 64)
        self.assertEqual(hdr[0:4], b"G7PF")
        self.assertEqual(struct.unpack_from("<H", hdr, 4)[0], 1)
        self.assertEqual(struct.unpack_from("<H", hdr, 6)[0], 1)
        self.assertEqual(struct.unpack_from("<I", hdr, 8)[0], 0x2C00)
        self.assertEqual(struct.unpack_from("<I", hdr, 12)[0], 0x11223344)
        self.assertEqual(struct.unpack_from("<I", hdr, 16)[0], 427959)
        self.assertEqual(struct.unpack_from("<I", hdr, 20)[0], 0xAABBCCDD)
        self.assertEqual(struct.unpack_from("<I", hdr, 24)[0], 0x86000)
        self.assertEqual(
            struct.unpack_from("<I", hdr, 28)[0], g7p.crc32(hdr[:28])
        )
        self.assertEqual(hdr[32:], b"\x00" * 32)

        parsed = g7p.parse_storage_header(hdr)
        self.assertEqual(parsed["state"], g7p.STATE_PENDING)
        self.assertEqual(parsed["state_name"], "PENDING")
        self.assertEqual(parsed["loader_len"], 0x2C00)
        self.assertEqual(parsed["loader_crc"], 0x11223344)
        self.assertEqual(parsed["image_len"], 427959)
        self.assertEqual(parsed["image_crc"], 0xAABBCCDD)
        self.assertEqual(parsed["app_addr"], 0x86000)

    def test_header_rejects_bad_crc_and_magic(self):
        hdr = bytearray(
            g7p.build_storage_header(
                loader_len=0x2C00,
                loader_crc=1,
                image_len=1,
                image_crc=2,
                app_addr=0x86000,
                state=g7p.STATE_DONE,
            )
        )
        bad_crc = bytearray(hdr)
        bad_crc[0] ^= 1
        with self.assertRaises(ValueError):
            g7p.parse_storage_header(bytes(bad_crc))
        bad_magic = bytearray(hdr)
        bad_magic[0:4] = b"XXXX"
        with self.assertRaises(ValueError):
            g7p.parse_storage_header(bytes(bad_magic))
        with self.assertRaises(ValueError):
            g7p.parse_storage_header(bytes(hdr[:32]))


class TestSectorPlanning(unittest.TestCase):
    def test_padding_and_loader_sector_plan(self):
        data = bytes((i * 17) & 0xFF for i in range(g7p.G7P_BR23_LOADER_LEN))
        padded = g7p.pad_to_sector(data)
        self.assertEqual(len(padded), 3 * 4096)
        self.assertEqual(padded[: len(data)], data)
        self.assertEqual(padded[len(data) :], b"\xFF" * (3 * 4096 - len(data)))

        plan = g7p.plan_sector_uploads(data, g7p.PICO_STORAGE_LOADER_AREA_SIZE)
        self.assertEqual(len(plan), 3)
        self.assertEqual([off for off, _, _ in plan], [0, 4096, 8192])
        rebuilt = b"".join(sec for _, sec, _ in plan)
        self.assertEqual(rebuilt[: len(data)], data)
        for _off, sector, crc in plan:
            self.assertEqual(len(sector), 4096)
            self.assertEqual(crc, g7p.crc32(sector))

    def test_exact_sector_multiple_no_extra_sector(self):
        data = b"\xAA" * 4096
        plan = g7p.plan_sector_uploads(data, g7p.PICO_STORAGE_LOADER_AREA_SIZE)
        self.assertEqual(len(plan), 1)
        self.assertEqual(plan[0][0], 0)
        self.assertEqual(plan[0][1], data)

    def test_image_bounds_and_plan(self):
        max_len = g7p.G7P_APP_MAX_LEN
        self.assertEqual(max_len % 4096, 0)
        self.assertEqual(max_len // 4096, 118)
        plan = g7p.plan_sector_uploads(b"\x5A" * max_len, max_len)
        self.assertEqual(len(plan), 118)
        with self.assertRaises(g7p.ToolError):
            g7p.plan_sector_uploads(b"\x5A" * (max_len + 1), max_len)

        # Typical slot image size (391,684 app + header = 427,959 bytes).
        plan = g7p.plan_sector_uploads(b"\x00" * 427959, g7p.G7P_APP_MAX_LEN)
        self.assertEqual(len(plan), (427959 + 4095) // 4096)
        self.assertEqual(len(plan) * 4096, 430080)

    def test_loader_and_image_validation(self):
        g7p.validate_image(b"x")
        g7p.validate_image(b"x" * g7p.G7P_APP_MAX_LEN)
        with self.assertRaises(g7p.ToolError):
            g7p.validate_image(b"")
        with self.assertRaises(g7p.ToolError):
            g7p.validate_image(b"x" * (g7p.G7P_APP_MAX_LEN + 1))

        with self.assertRaises(g7p.ToolError):
            g7p.validate_loader(b"x" * (g7p.G7P_BR23_LOADER_LEN - 1))
        with self.assertRaises(g7p.ToolError):
            g7p.validate_loader(b"x" * g7p.G7P_BR23_LOADER_LEN)

        if g7p.DEFAULT_LOADER.is_file():
            g7p.validate_loader(g7p.DEFAULT_LOADER.read_bytes())


class TestProtocolFormattingAndParsing(unittest.TestCase):
    def test_sector_command_format(self):
        sector = b"\x00" * 4096
        crc = g7p.crc32(sector)
        line = g7p.format_sector_command("simage", 8192, sector)
        self.assertEqual(line, f"simage 8192 4096 {crc:08X}")
        self.assertEqual(g7p.format_sector_command("sloader", 0, sector),
                         f"sloader 0 4096 {crc:08X}")
        with self.assertRaises(ValueError):
            g7p.format_sector_command("bogus", 0, sector)
        with self.assertRaises(ValueError):
            g7p.format_sector_command("sloader", 0, b"x")

    def test_commit_command_and_reply(self):
        self.assertEqual(
            g7p.format_commit_command(0x2C00, 427959),
            "scommit 11264 427959 0x86000",
        )
        line = "OK state=PENDING loader_crc=DEADBEEF image_crc=01F18DB5"
        self.assertEqual(g7p.parse_commit_ok(line), (0xDEADBEEF, 0x01F18DB5))
        with self.assertRaises(g7p.ToolError):
            g7p.parse_commit_ok("ERR commit")
        with self.assertRaises(g7p.ToolError):
            g7p.parse_commit_ok("OK state=DONE loader_crc=DEADBEEF image_crc=01F18DB5")

    def test_status_parse(self):
        line = (
            "OK uboot=0 mounted=0 hdr=1 state=PENDING loader_len=11264 "
            "image_len=427959 app_addr=086000 loader_crc=7384429E "
            "image_crc=01F18DB5 phase=WAIT_KEY done=0 total=0 err=0 current=086000"
        )
        st = g7p.parse_status(line)
        self.assertEqual(st["uboot"], 0)
        self.assertEqual(st["mounted"], 0)
        self.assertEqual(st["hdr"], 1)
        self.assertEqual(st["state"], "PENDING")
        self.assertEqual(st["loader_len"], 11264)
        self.assertEqual(st["image_len"], 427959)
        self.assertEqual(st["app_addr"], 0x86000)
        self.assertEqual(st["loader_crc"], 0x7384429E)
        self.assertEqual(st["image_crc"], 0x01F18DB5)
        self.assertEqual(st["phase"], "WAIT_KEY")
        self.assertEqual(st["done"], 0)
        self.assertEqual(st["total"], 0)
        self.assertEqual(st["err"], 0)
        self.assertEqual(st["current"], 0x86000)

        with self.assertRaises(g7p.ToolError):
            g7p.parse_status("ERR busy")
        with self.assertRaises(g7p.ToolError):
            g7p.parse_status("OK state=EMPTY")

class TestSflashHandling(unittest.TestCase):
    class FakeLink:
        def __init__(self, behavior):
            self.behavior = behavior

        def command(self, line, timeout=5.0):
            if line != "sflash":
                raise AssertionError(f"unexpected command {line!r}")
            if isinstance(self.behavior, Exception):
                raise self.behavior
            return self.behavior

    def test_sflash_reboot_and_busy(self):
        self.assertEqual(
            g7p.send_sflash(self.FakeLink("OK rekey")), "reboot"
        )
        self.assertEqual(
            g7p.send_sflash(self.FakeLink("ERR busy-flash")), "active"
        )
        self.assertEqual(
            g7p.send_sflash(self.FakeLink(TimeoutError("gone"))), "reboot"
        )
        self.assertEqual(
            g7p.send_sflash(self.FakeLink(g7p.LinkError("port vanished"))), "reboot"
        )
        with self.assertRaises(g7p.ToolError):
            g7p.send_sflash(self.FakeLink("ERR not-committed"))

    def test_expect_ok(self):
        self.assertEqual(g7p.expect_ok("OK", "clear"), "OK")
        self.assertEqual(g7p.expect_ok("OK rekey", "sflash"), "OK rekey")
        with self.assertRaises(g7p.ToolError):
            g7p.expect_ok("ERR busy-flash", "clear")
        with self.assertRaises(g7p.ToolError):
            g7p.expect_ok("", "clear")


class TestBackupVerification(unittest.TestCase):
    def test_missing_and_wrong_backup_rejected(self):
        with tempfile.TemporaryDirectory() as td:
            missing = Path(td) / "missing.bin"
            with self.assertRaises(g7p.ToolError):
                g7p.verify_backup(missing)
            wrong = Path(td) / "wrong.bin"
            wrong.write_bytes(b"\x00" * 4096)
            with self.assertRaises(g7p.ToolError):
                g7p.verify_backup(wrong)

    @unittest.skipUnless(
        g7p.DEFAULT_BACKUP.is_file(), "full stock backup not present locally"
    )
    def test_local_backup_hash(self):
        self.assertEqual(g7p.verify_backup(g7p.DEFAULT_BACKUP), g7p.BACKUP_SHA256)


class TestInfoAndConsoleHelpers(unittest.TestCase):
    def test_parse_and_validate_info(self):
        info = g7p.parse_info_ok("OK key=4317 type=3 id=CD7114")
        self.assertEqual(info["key"], 0x4317)
        self.assertEqual(info["type"], 3)
        self.assertEqual(info["id"], 0xCD7114)
        g7p.validate_info(info)

        with self.assertRaises(g7p.ToolError):
            g7p.parse_info_ok("ERR info")
        with self.assertRaises(g7p.ToolError):
            g7p.parse_info_ok("OK key=4317 type=3")
        for bad in (
            "OK key=1234 type=3 id=CD7114",
            "OK key=4317 type=2 id=CD7114",
            "OK key=4317 type=3 id=CD7115",
        ):
            with self.assertRaises(g7p.ToolError):
                g7p.validate_info(g7p.parse_info_ok(bad))

    def test_choose_console_port(self):
        data = "/dev/cu.usbmodem2103"
        console = "/dev/cu.usbmodem2101"
        self.assertEqual(
            g7p.choose_console_port([console, data], data), console
        )
        self.assertEqual(
            g7p.choose_console_port([console, data], data, console), console
        )
        # A preferred port equal to the data port must never be chosen.
        self.assertEqual(g7p.choose_console_port([console, data], data, data), console)
        self.assertIsNone(g7p.choose_console_port([data], data))
        self.assertIsNone(g7p.choose_console_port([], data))
        # Explicit preferred port is kept when no sibling exists yet.
        self.assertEqual(g7p.choose_console_port([], data, console), console)

    def test_console_line_filter(self):
        self.assertTrue(g7p.console_line_is_important("[  1234 us] AUTO FLASH: DONE"))
        self.assertTrue(g7p.console_line_is_important("on EP 01 with 448 bytes: FAILED"))
        self.assertTrue(g7p.console_line_is_important("G7 Pro BR23 flasher"))
        self.assertTrue(g7p.console_line_is_important("CORE1: auto-flash succeeded"))
        self.assertFalse(
            g7p.console_line_is_important("  Queue EP 01 with 512 bytes ... ")
        )
        self.assertFalse(g7p.console_line_is_important("some unrelated chatter"))


class TestInfoWaitHelpers(unittest.TestCase):
    @staticmethod
    def _status(
        *,
        uboot=0,
        mounted=0,
        state="EMPTY",
        phase="WAIT_KEY",
    ):
        return (
            f"OK uboot={uboot} mounted={mounted} hdr=1 state={state} "
            "loader_len=11264 image_len=427959 app_addr=086000 "
            "loader_crc=7384429E image_crc=01F18DB5 "
            f"phase={phase} done=0 total=0 err=0 current=086000"
        )

    def test_uboot_is_ready(self):
        self.assertTrue(
            g7p.uboot_is_ready(g7p.parse_status(self._status(uboot=1, mounted=1)))
        )
        self.assertFalse(
            g7p.uboot_is_ready(g7p.parse_status(self._status(uboot=1, mounted=0)))
        )
        self.assertFalse(
            g7p.uboot_is_ready(g7p.parse_status(self._status(uboot=0, mounted=1)))
        )
        self.assertFalse(g7p.uboot_is_ready({}))

    class FakeLink:
        def __init__(self, replies):
            # replies maps command -> value, Exception, or list of values
            self.replies = {
                cmd: list(val) if isinstance(val, list) else val
                for cmd, val in replies.items()
            }
            self.commands = []

        def command(self, line, timeout=5.0):
            self.commands.append((line, timeout))
            val = self.replies.get(line)
            if isinstance(val, list):
                if not val:
                    raise AssertionError(f"no more replies for {line!r}")
                val = val.pop(0)
            if val is None:
                raise AssertionError(f"unexpected command {line!r}")
            if isinstance(val, Exception):
                raise val
            return val

    def test_wait_for_uboot_ready_and_logging(self):
        link = self.FakeLink(
            {
                "status": [
                    self._status(uboot=0, mounted=0, phase="WAIT_UBOOT"),
                    self._status(uboot=0, mounted=0, phase="WAIT_UBOOT"),
                    self._status(uboot=1, mounted=1, phase="IDLE"),
                ]
            }
        )
        seen = []
        st = g7p.wait_for_uboot(
            link,
            timeout=1.0,
            interval=0.001,
            poll_timeout=0.5,
            log_status=seen.append,
        )
        self.assertTrue(g7p.uboot_is_ready(st))
        self.assertEqual(len(link.commands), 3)
        self.assertEqual(link.commands[0], ("status", 0.5))
        # Status only logged when the key tuple changes.
        self.assertEqual([s["phase"] for s in seen], ["WAIT_UBOOT", "IDLE"])

    def test_wait_for_uboot_rejects_active_phase(self):
        link = self.FakeLink(
            {"status": self._status(uboot=1, mounted=1, phase="FLASH")}
        )
        with self.assertRaises(g7p.ToolError) as ctx:
            g7p.wait_for_uboot(link, timeout=1.0, interval=0.001)
        self.assertIn("already auto-flashing", str(ctx.exception))
        self.assertEqual(len(link.commands), 1)

    def test_wait_for_uboot_timeout(self):
        link = self.FakeLink(
            {"status": self._status(uboot=0, mounted=0, phase="WAIT_KEY")}
        )
        with self.assertRaises(g7p.ToolError) as ctx:
            g7p.wait_for_uboot(link, timeout=0.02, interval=0.005)
        self.assertIn("power-cycle", str(ctx.exception))
        self.assertGreaterEqual(len(link.commands), 2)

    def test_wait_for_uboot_wraps_status_timeout(self):
        link = self.FakeLink({"status": TimeoutError("no reply")})
        with self.assertRaises(g7p.ToolError) as ctx:
            g7p.wait_for_uboot(link, timeout=1.0, interval=0.001)
        self.assertIn("timed out waiting for Pico status", str(ctx.exception))

    def test_query_info_ok_immediate(self):
        link = self.FakeLink({"info": "OK key=4317 type=3 id=CD7114\n"})
        reply = g7p.query_info(link, timeout=1.0)
        self.assertEqual(reply, "OK key=4317 type=3 id=CD7114\n")
        self.assertEqual(len(link.commands), 1)

    def test_query_info_retries_no_uboot_then_succeeds(self):
        link = self.FakeLink(
            {
                "info": [
                    "ERR no-uboot",
                    "OK key=4317 type=3 id=CD7114",
                ],
                "status": [
                    self._status(uboot=0, mounted=0, phase="WAIT_UBOOT"),
                    self._status(uboot=1, mounted=1, phase="IDLE"),
                ],
            }
        )
        seen = []
        reply = g7p.query_info(
            link, timeout=1.0, interval=0.001, log_status=seen.append
        )
        self.assertEqual(reply, "OK key=4317 type=3 id=CD7114")
        self.assertEqual(
            [cmd for cmd, _ in link.commands], ["info", "status", "status", "info"]
        )
        self.assertEqual([s["phase"] for s in seen], ["WAIT_UBOOT", "IDLE"])

    def test_query_info_non_retryable_error(self):
        link = self.FakeLink({"info": "ERR info failed"})
        with self.assertRaises(g7p.ToolError) as ctx:
            g7p.query_info(link, timeout=1.0, interval=0.001)
        self.assertIn("info failed", str(ctx.exception))
        self.assertEqual(len(link.commands), 1)

    def test_query_info_timeout_on_repeated_no_uboot(self):
        link = self.FakeLink(
            {
                "info": ["ERR no-uboot", "ERR no-uboot", "ERR no-uboot"],
                "status": self._status(uboot=0, mounted=0, phase="WAIT_KEY"),
            }
        )
        with self.assertRaises(g7p.ToolError) as ctx:
            g7p.query_info(link, timeout=0.05, interval=0.005)
        msg = str(ctx.exception)
        self.assertTrue(
            "timed out" in msg or "no-uboot" in msg, msg
        )

    def test_query_info_wraps_command_timeout(self):
        link = self.FakeLink({"info": TimeoutError("late")})
        with self.assertRaises(g7p.ToolError) as ctx:
            g7p.query_info(link, timeout=1.0)
        self.assertIn("timed out waiting for info reply", str(ctx.exception))


class TestCliParser(unittest.TestCase):
    def test_flash_and_stage_args(self):
        parser = g7p.build_parser()
        args = parser.parse_args(
            ["flash", "--loader", "l.bin", "--image", "i.bin", "--timeout", "12"]
        )
        self.assertEqual(args.command, "flash")
        self.assertEqual(args.loader, "l.bin")
        self.assertEqual(args.image, "i.bin")
        self.assertEqual(args.timeout, 12.0)
        self.assertFalse(args.no_backup_check)
        self.assertFalse(args.no_console)
        self.assertIsNone(args.console_log)
        self.assertIsNone(args.console_port)

        args = parser.parse_args(["stage", "--image", "i.bin", "--no-backup-check"])
        self.assertEqual(args.command, "stage")
        self.assertEqual(args.loader, str(g7p.DEFAULT_LOADER))
        self.assertTrue(args.no_backup_check)

    def test_info_and_console_args(self):
        parser = g7p.build_parser()
        args = parser.parse_args(
            [
                "info",
                "--force",
                "--timeout",
                "9",
                "--console-port",
                "/dev/cu.usbmodem2101",
                "--console-log",
                "c.log",
            ]
        )
        self.assertEqual(args.command, "info")
        self.assertTrue(args.force)
        self.assertEqual(args.timeout, 9.0)
        self.assertEqual(args.console_port, "/dev/cu.usbmodem2101")
        self.assertEqual(args.console_log, "c.log")
        self.assertFalse(args.no_console)

        args = parser.parse_args(["flash", "--no-console"])
        self.assertEqual(args.command, "flash")
        self.assertTrue(args.no_console)
        self.assertIsNone(args.loader)
        self.assertIsNone(args.image)

        args = parser.parse_args(
            [
                "bootsel",
                "--uf2",
                "custom.uf2",
                "--mount",
                "/tmp/RPI-RP2",
                "--console-port",
                "/dev/cu.usbmodem2101",
                "--no-wait",
                "--timeout",
                "7",
            ]
        )
        self.assertEqual(args.command, "bootsel")
        self.assertEqual(args.uf2, "custom.uf2")
        self.assertEqual(args.mount, "/tmp/RPI-RP2")
        self.assertEqual(args.console_port, "/dev/cu.usbmodem2101")
        self.assertTrue(args.no_wait)
        self.assertFalse(args.no_copy)
        self.assertEqual(args.timeout, 7.0)

        args = parser.parse_args(["rekey", "--watch", "--console-log", "r.log"])
        self.assertEqual(args.command, "rekey")
        self.assertTrue(args.watch)
        self.assertEqual(args.console_log, "r.log")


class TestBootselAndUf2(unittest.TestCase):
    @staticmethod
    def _make_uf2_block() -> bytes:
        buf = bytearray(512)
        struct.pack_into("<II", buf, 0, g7p.UF2_MAGIC_START0, g7p.UF2_MAGIC_START1)
        struct.pack_into("<I", buf, 508, g7p.UF2_MAGIC_END)
        return bytes(buf)

    def test_validate_uf2(self):
        good = self._make_uf2_block() * 2
        g7p.validate_uf2(good)

        with self.assertRaises(g7p.ToolError):
            g7p.validate_uf2(b"")
        with self.assertRaises(g7p.ToolError):
            g7p.validate_uf2(good + b"\x00")

        bad = bytearray(good)
        bad[512] ^= 0xFF
        with self.assertRaises(g7p.ToolError):
            g7p.validate_uf2(bytes(bad))

    def test_bootsel_mount_detection_and_wait(self):
        with tempfile.TemporaryDirectory() as tmp:
            mnt = Path(tmp) / "RPI-RP2"
            self.assertFalse(g7p.is_bootsel_mount(mnt))
            with self.assertRaises(g7p.ToolError):
                g7p.wait_for_bootsel_mount(mnt, timeout=0.02, interval=0.005)

            mnt.mkdir()
            self.assertFalse(g7p.is_bootsel_mount(mnt))
            (mnt / "INFO_UF2.TXT").write_text("UF2 Bootloader v3.0\n", encoding="utf-8")
            self.assertTrue(g7p.is_bootsel_mount(mnt))
            self.assertEqual(g7p.wait_for_bootsel_mount(mnt, timeout=0.1), mnt)

    def test_trigger_1200_baud_tolerates_disconnect(self):
        events = []

        class FakeSerial:
            def __init__(self, port, baudrate, timeout):
                events.append(("open", port, baudrate, timeout))

            def close(self):
                events.append(("close",))

        g7p.trigger_1200_baud_bootsel("/dev/cu.usbmodem2101", open_serial=FakeSerial)
        self.assertEqual(events[0], ("open", "/dev/cu.usbmodem2101", 1200, 0.2))
        self.assertEqual(events[1], ("close",))

        def raising_serial(port, baudrate, timeout):
            raise OSError("device disconnected during 1200-baud touch")

        g7p.trigger_1200_baud_bootsel("/dev/cu.usbmodem2101", open_serial=raising_serial)


if __name__ == "__main__":
    unittest.main()
