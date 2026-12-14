"""Entry-point checks using a private pseudo-terminal and temporary files only."""
import json
import os
import pty
import select
import subprocess
import sys
import tempfile
import termios
import time
import unittest
from pathlib import Path

EXE = sys.argv.pop(1)
EXAMPLES = Path(__file__).resolve().parents[1] / "examples"
PROTO = str(EXAMPLES / "proto_spo2.json")
CAPTURE = str(EXAMPLES / "capture.hex")


def cli(*args, stdin=b""):
    return subprocess.run([EXE, *args], input=stdin, capture_output=True, timeout=4)


class CommandTests(unittest.TestCase):
    def invalid(self, *args, token=None):
        result = cli(*args)
        self.assertEqual(result.returncode, 1, result)
        self.assertEqual(result.stdout, b"")
        if token:
            self.assertIn(token, result.stderr)

    def test_help(self):
        self.assertIn(b"ports", cli().stdout)
        for name in ("ports", "send", "listen", "decode", "self-test"):
            a, b = cli("help", name), cli(name, "-h")
            self.assertEqual((a.returncode, b.returncode), (0, 0))
            self.assertTrue(a.stdout)
            self.assertEqual(a.stdout, b.stdout)
        self.invalid("help", "unknown")

    def test_ports(self):
        ports = cli("ports", "--json")
        self.assertEqual(ports.returncode, 0, ports)
        paths = []
        for line in ports.stdout.splitlines():
            entry = json.loads(line)
            self.assertEqual(set(entry), {"device"})
            self.assertTrue(entry["device"].startswith("/dev/"))
            paths.append(entry["device"])
        self.assertEqual(paths, sorted(set(paths)))
        self.assertTrue(cli("ports").stdout)
        self.invalid("ports", "--stdin")

    def test_capture_paths(self):
        options = ("--json", "--once", "--raw-hex", "--no-timestamp")
        expected = cli("decode", "--proto", PROTO, "--from-hex-file", CAPTURE, *options)
        self.assertEqual(expected.returncode, 0)
        with tempfile.TemporaryDirectory() as d:
            raw = Path(d) / "raw capture.bin"
            raw.write_bytes(bytes.fromhex(Path(CAPTURE).read_text()))
            for args in ((PROTO, CAPTURE), (PROTO, str(raw)),
                         (PROTO, "--from-hex-file", CAPTURE),
                         ("--proto=" + PROTO, "--from-hex-file=" + CAPTURE)):
                result = cli("decode", *args, *options)
                self.assertEqual((result.returncode, result.stdout), (0, expected.stdout))
            self.invalid("decode", PROTO, "capture.txt", token=b"--from-hex-file")
            self.invalid("decode", PROTO, CAPTURE, "--proto", PROTO)
            self.invalid("decode", PROTO, CAPTURE, "--from-bin-file", str(raw))

    def test_explicit_replay_cannot_ignore_explicit_device(self):
        self.invalid("decode", "--proto", PROTO, "--from-hex-file", CAPTURE,
                     "--device", "/no/such/port", token=b"device")

    def test_replay_overrides_implicit_profile_device(self):
        profile = str(EXAMPLES / "profile_health.json")
        result = cli("decode", "--proto", PROTO, "--from-hex-file", CAPTURE,
                     "--profile", profile, "--once")
        self.assertEqual(result.returncode, 0, result)

    def test_bad_values(self):
        self.invalid("send", "--cmd", "ping", token=b"--profile")
        self.invalid("send", "--profile", str(EXAMPLES / "profile_health.json"),
                     "--cmd", "typo", token=b"unknown")
        self.invalid("send", "--text", "AT", "--timeout", "999999999999", token=b"timeout")
        self.invalid("listen", "--device", "--json", token=b"device")
        self.invalid("decode", "--from-hex-file", CAPTURE, token=b"--proto")
        self.invalid("send", "no-device-name", "AT", token=b"ports")
        self.invalid("listen", "ttyUSB0", "--device", "/no/such/port")
        self.invalid("send", "/no/such/port", "AT", "--hex", "FF")
        self.invalid("send", "/no/such/port", "AT", "--text", "WRONG")
        self.invalid("send", "/no/such/port", "AT", "--json=false")


class PtyTests(unittest.TestCase):
    def setUp(self):
        self.master, slave = pty.openpty()
        self.addCleanup(os.close, self.master)
        self.addCleanup(os.close, slave)
        self.slave = slave
        self.device = os.ttyname(slave)
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)

    def profile(self, command):
        path = Path(self.temp.name) / "settings.json"
        path.write_text(json.dumps({"device": self.device, "commands": {"test": command}}))
        return ["--profile", str(path), "--cmd", "test"]

    def wire(self, expected):
        self.assertTrue(select.select([self.master], [], [], 2)[0])
        self.assertEqual(os.read(self.master, 4096), expected)

    def test_missing_value_never_transmits_an_option(self):
        for flag in ("--json", "--timestamp", "-h", "--bad-option"):
            result = cli("-d", self.device, "-t", flag)
            self.assertEqual(result.returncode, 1, result)
            self.assertIn(b"text", result.stderr)
            self.assertFalse(select.select([self.master], [], [], 0)[0])

    def test_literal_option_as_payload(self):
        for value in ("--text=--json", "-t=--json"):
            result = cli("-d", self.device, value)
            self.assertEqual(result.returncode, 0, result)
            self.wire(b"--json")

    def test_positional_send(self):
        for args, expected in ((("AT",), b"AT"), (("AT", "--eol", "crlf"), b"AT\r\n"),
                               (("--hex", "40 00 41"), b"@\x00A")):
            result = cli("send", self.device, *args, "--json", "--no-timestamp")
            self.assertEqual(result.returncode, 0, result)
            self.wire(expected)
            self.assertEqual(json.loads(result.stdout),
                             {"event": "TX", "raw_hex": expected.hex().upper()})

    def test_positional_listen(self):
        before = termios.tcgetattr(self.slave)
        with subprocess.Popen([EXE, "listen", self.device, "--json"], stdout=subprocess.PIPE,
                              stderr=subprocess.PIPE) as proc:
            try:
                end = time.monotonic() + 2
                while termios.tcgetattr(self.slave)[3] & termios.ICANON:
                    self.assertIsNone(proc.poll())
                    self.assertLess(time.monotonic(), end)
                    time.sleep(0.005)
                os.write(self.master, b"T")
                self.assertTrue(select.select([proc.stdout], [], [], 2)[0])
                proc.terminate()
                out, err = proc.communicate(timeout=2)
                self.assertEqual(proc.returncode, 0, err)
                self.assertEqual(json.loads(out)["raw_hex"], "54")
            finally:
                if proc.poll() is None:
                    proc.kill()
        self.assertEqual(before, termios.tcgetattr(self.slave))

    def test_profile_stdin_false_is_not_a_payload(self):
        for value in (False, "false"):
            result = cli(*self.profile({"stdin": value}), stdin=b"do not send")
            self.assertEqual(result.returncode, 1, result)
            self.assertFalse(select.select([self.master], [], [], 0)[0])
        result = cli(*self.profile({"text": "OK", "stdin": False}))
        self.assertEqual(result.returncode, 0, result)
        self.wire(b"OK")

    def exchange(self, args, expected_code):
        with subprocess.Popen([EXE, *args, "--timeout", "500", "--until", r"\n"],
                              stdout=subprocess.PIPE, stderr=subprocess.PIPE) as proc:
            try:
                self.wire(b"Q")
                os.write(self.master, b"OK\n")
                out, err = proc.communicate(timeout=2)
                self.assertEqual(proc.returncode, expected_code, (args, out, err))
            finally:
                if proc.poll() is None:
                    proc.kill()

    def test_repeated_text_assertions_require_all(self):
        args = ["-d", self.device, "-t", "Q"]
        self.exchange(args + ["--expect", "NO", "--expect", "OK"], 4)
        self.exchange(args + ["--expect", "O", "--expect", "K"], 0)

    def test_repeated_hex_assertions_require_all(self):
        args = ["-d", self.device, "-t", "Q"]
        self.exchange(args + ["--expect-hex", "01", "--expect-hex", "4B"], 4)
        self.exchange(args + ["--expect-hex", "4F", "--expect-hex", "4B"], 0)

    def test_profile_assertion_lists_and_overrides(self):
        args = self.profile({"text": "Q", "expect": ["O", "K"], "expect_hex": ["4B", "02"]})
        self.exchange(args, 4)
        self.exchange(args + ["--expect-hex", "4F", "--expect-hex", "4B"], 0)


if __name__ == "__main__":
    unittest.main()
