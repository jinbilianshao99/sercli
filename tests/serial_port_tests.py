"""Real Linux PTYs, ordinary files only. No physical serial port is opened."""
import json
import os
import pty
import select
import signal
import subprocess
import sys
import tempfile
import termios
import time
import unittest
from pathlib import Path

EXE = sys.argv.pop(1)
EXAMPLES = Path(__file__).resolve().parents[1] / "examples"


class SerialRegressionTests(unittest.TestCase):
    def setUp(self):
        self.master, self.slave = pty.openpty()
        self.addCleanup(os.close, self.master)
        self.addCleanup(os.close, self.slave)
        self.path = os.ttyname(self.slave)

    def launch(self, *args):
        self.saved = termios.tcgetattr(self.slave)
        self.proc = subprocess.Popen(
            [EXE, *args, "-d", self.path, "--json"],
            stdout=subprocess.PIPE, stderr=subprocess.PIPE)
        self.addCleanup(self.finish)
        deadline = time.monotonic() + 3
        while termios.tcgetattr(self.slave)[3] & termios.ICANON:
            if self.proc.poll() is not None or time.monotonic() >= deadline:
                self.fail("serial session did not enter raw mode")
            time.sleep(0.002)

    def finish(self):
        if self.proc.poll() is None:
            self.proc.kill()
            self.proc.communicate(timeout=3)

    def ready(self):
        self.assertTrue(select.select([self.master], [], [], 3)[0])

    def result(self, code):
        out, err = self.proc.communicate(timeout=4)
        self.assertEqual(termios.tcgetattr(self.slave), self.saved)
        self.assertEqual(self.proc.returncode, code, (err[:160], out[:120]))
        # TIOCEXCL must not remain set when a command exits.
        os.close(os.open(self.path, os.O_RDWR | os.O_NOCTTY | os.O_NONBLOCK))
        return [json.loads(line) for line in out.splitlines()], err

    def test_partial_write_is_not_full_tx(self):
        # Hold off reading: the finite PTY buffer cannot accept the whole file.
        with tempfile.TemporaryDirectory() as tmp:
            payload = Path(tmp) / "payload.bin"
            payload.write_bytes(b"T" * (256 * 1024))
            log = Path(tmp) / "log.jsonl"
            self.launch("send", "--file", payload, "--log", log)
            self.ready()
            self.proc.terminate()
            records, err = self.result(2)
            self.assertEqual(records, [])
            self.assertEqual(log.read_bytes(), b"")
            self.assertIn(b"interrupt", err.lower())

    def test_signal_during_assertion_does_not_pass(self):
        self.launch("send", "-t", "Q", "--timeout", "5000", "--expect", "OK")
        self.ready()
        self.assertEqual(os.read(self.master, 1), b"Q")
        self.assertTrue(select.select([self.proc.stdout], [], [], 3)[0])
        self.assertEqual(json.loads(self.proc.stdout.readline())["event"], "TX")
        self.proc.send_signal(signal.SIGINT)
        records, err = self.result(2)
        self.assertIn(b"interrupt", err.lower())
        self.assertNotIn("RX", [r["event"] for r in records])

    def test_signal_during_once_needs_valid_frame(self):
        self.launch("decode", "--proto", EXAMPLES / "proto_spo2.json",
                    "--once", "--timeout", "5000")
        self.proc.terminate()
        records, err = self.result(2)
        self.assertEqual(records, [])
        self.assertIn(b"interrupt", err.lower())

    def test_xonxoff_does_not_inherit_custom_terminal_controls(self):
        custom = termios.tcgetattr(self.slave)
        custom[6][termios.VSTART] = b"a"
        custom[6][termios.VSTOP] = b"b"
        termios.tcsetattr(self.slave, termios.TCSANOW, custom)
        self.launch("listen", "--flow", "xonxoff")
        attrs = termios.tcgetattr(self.slave)
        self.assertEqual(attrs[6][termios.VSTART], b"\x11")
        self.assertEqual(attrs[6][termios.VSTOP], b"\x13")
        os.write(self.master, b"ab")
        self.assertTrue(select.select([self.proc.stdout], [], [], 3)[0])
        self.proc.terminate()
        records, _ = self.result(0)
        self.assertEqual("".join(r["raw_hex"] for r in records), "6162")

    def test_log_never_overwrites_an_input_capture(self):
        with tempfile.TemporaryDirectory() as tmp:
            capture = Path(tmp) / "in.hex"
            expected = (EXAMPLES / "capture.hex").read_bytes()
            capture.write_bytes(expected)
            alias = Path(tmp) / "log"
            os.link(capture, alias)
            run = subprocess.run([EXE, "decode", "--from-hex-file", capture,
                                  "--proto", EXAMPLES / "proto_spo2.json",
                                  "--once", "--log", alias],
                                 timeout=3, capture_output=True)
            self.assertEqual(run.returncode, 1, run.stderr[:120])
            self.assertIn(b"--log", run.stderr)
            self.assertEqual(capture.read_bytes(), expected)

    def test_mixed_log_formats(self):
        with tempfile.TemporaryDirectory() as tmp:
            for terminal, log_format in (("json", "text"), ("text", "json")):
                log = Path(tmp) / log_format
                args = [EXE, "send", "-d", self.path, "-t", "ab",
                        "--no-timestamp", "--log", log, "--log-format", log_format]
                if terminal == "json":
                    args.append("--json")
                run = subprocess.run(args, timeout=3, capture_output=True)
                self.assertEqual(run.returncode, 0, run.stderr)
                results = {terminal: run.stdout, log_format: log.read_bytes()}
                self.assertEqual(json.loads(results["json"]),
                                 {"event": "TX", "raw_hex": "6162"})
                self.assertIn(b"61 62", results["text"])
                self.ready()
                self.assertEqual(os.read(self.master, 2), b"ab")

    def test_split_assertion_with_other_already_matched(self):
        self.launch("send", "-t", "Q", "--expect", "START", "--expect-hex",
                    "414243", "--timeout", "1000")
        self.ready()
        self.assertEqual(os.read(self.master, 1), b"Q")
        for part in (b"ST", b"ART", b"AB", b"C"):
            os.write(self.master, part)
            time.sleep(.015)
        records, _ = self.result(0)
        self.assertEqual(records[-1]["raw_hex"], b"STARTABC".hex().upper())

    def test_until_excludes_matches_after_delimiter(self):
        self.launch("send", "-t", "Q", "--expect", "OK", "--until", "!",
                    "--timeout", "1000")
        self.ready()
        self.assertEqual(os.read(self.master, 1), b"Q")
        os.write(self.master, b"NO!OK")
        records, _ = self.result(4)
        self.assertEqual(records[-1]["raw_hex"], "4E4F21")


if __name__ == "__main__":
    unittest.main()
