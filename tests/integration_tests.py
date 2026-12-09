"""Extended PTY integration tests for sercli: real serial I/O, signals,
profiles, CRC append and online decode timing. No hardware required."""
import json
import os
import pty
import select
import subprocess
import sys
import tempfile
import termios
import time
from pathlib import Path

exe = sys.argv[1]
examples = Path(__file__).resolve().parents[1] / "examples"
proto = str(examples / "proto_spo2.json")
frame = bytes.fromhex((examples / "capture.hex").read_text())
passed = []


def spawn(args, slave_fd):
    return subprocess.Popen([exe, *args, "-d", os.ttyname(slave_fd)],
                           stdout=subprocess.PIPE, stderr=subprocess.PIPE)


def wait_raw(slave_fd, timeout=2.0):
    deadline = time.monotonic() + timeout
    while termios.tcgetattr(slave_fd)[3] & termios.ICANON:
        assert time.monotonic() < deadline
        time.sleep(0.002)


def serial(args, action, code, stop=False, json_output=True, timeout=3,
           wait=True):
    master, slave = pty.openpty()
    initial = termios.tcgetattr(slave)
    options = ["--json"] if json_output else ["--no-timestamp"]
    p = spawn(args + options, slave)
    try:
        if wait:
            wait_raw(slave)
        action(master)
        if stop:
            assert select.select([p.stdout], [], [], 2)[0]
            p.terminate()
        out, err = p.communicate(timeout=timeout)
        assert p.returncode == code, (args, p.returncode, out[:300], err[:300])
        assert termios.tcgetattr(slave) == initial, "termios not restored"
        if json_output:
            return [json.loads(s) for s in out.splitlines()]
        return out.decode()
    finally:
        if p.poll() is None:
            p.kill()
            p.wait()
        os.close(master)
        os.close(slave)


def read_tx(master, expect, timeout=2.0):
    deadline = time.monotonic() + timeout
    data = bytearray()
    while len(data) < len(expect):
        remaining = deadline - time.monotonic()
        if remaining <= 0 or not select.select([master], [], [], remaining)[0]:
            break
        data.extend(os.read(master, 4096))
    assert data == expect, (bytes(data), expect)
    return True


# 1. full exchange: until-delimiter truncates, expectations satisfied
def exchange(master):
    assert read_tx(master, bytes.fromhex("010300000002C40B"))
    os.write(master, b"\x11O")
    time.sleep(0.01)
    os.write(master, b"K\r\nextra")


records = serial(["send", "--hex", "010300000002", "--crc", "crc16-modbus",
                  "--until", "hex:0d0a", "--expect", "OK", "--expect-hex", "114F",
                  "--timeout", "500"], exchange, 0)
assert records[-1]["raw_hex"] == "114F4B0D0A"
assert records[-1]["event"] == "RX"
passed.append("send exchange with until and expectations")

# 2. expect failure: reply received but missing needle -> exit 4
def no_ok(master):
    assert read_tx(master, bytes.fromhex("4154"))
    os.write(master, b"ERROR")


serial(["send", "-t", "AT", "--expect", "OK", "--timeout", "80"], no_ok, 4)
passed.append("send expect failure exits 4")

# 3. no reply at all -> exit 3
serial(["send", "-t", "AT", "--timeout", "80"], lambda m: None, 3)
passed.append("send no reply exits 3")

# 4. fire and forget: timeout 0 sends and leaves immediately
master_records = serial(["send", "-t", "AT", "--timeout", "0"], lambda m: None, 0,
                        wait=False)
assert len(master_records) == 1 and master_records[0]["event"] == "TX"
assert master_records[0]["raw_hex"] == "4154"
passed.append("send timeout 0 fire and forget")

# 5. eol and crc are appended to TX (sum8 over 'AT\r')
master_records = serial(["send", "-t", "AT", "--eol", "crlf", "--crc", "sum8",
                         "--timeout", "0"], lambda m: None, 0, wait=False)
assert master_records[0]["raw_hex"] == "41540D0A" + "%02X" % (0x41 + 0x54 + 0x0D + 0x0A)
passed.append("send appends eol and sum8 crc")

# 6. text escapes \xHH and \n are expanded
master_records = serial(["send", "-t", "A\\x01B\\n", "--timeout", "0"],
                        lambda m: None, 0, wait=False)
assert master_records[0]["raw_hex"] == "4101420A"
passed.append("send expands text escapes")

# 7. hex payload with spaces
master_records = serial(["send", "--hex", "01 03 00 00 00 02", "--timeout", "0"],
                        lambda m: None, 0, wait=False)
assert master_records[0]["raw_hex"] == "010300000002"
passed.append("send accepts spaced hex")

# 8. until text delimiter stops collection
def until_text(master):
    assert read_tx(master, bytes.fromhex("4154"))
    os.write(master, b"ready\nignored")


master_records = serial(["send", "-t", "AT", "--until", "ready\n",
                         "--timeout", "300"], until_text, 0)
assert master_records[-1]["raw_hex"] == "72656164790A"  # 'ready\n'
passed.append("send until text delimiter")

# 9. all expectations must match; the hex one missing -> exit 4
def partial(master):
    assert read_tx(master, bytes.fromhex("4154"))
    os.write(master, b"OK")


serial(["send", "-t", "AT", "--expect", "OK", "--expect-hex", "4E4F",
         "--timeout", "80"], partial, 4)
passed.append("send requires every expectation")

# 10. read-hex shows RX as hex record (already json) - verify event fields
def reply_ok(master):
    assert read_tx(master, bytes.fromhex("4154"))
    os.write(master, b"OK\r\n")


records = serial(["send", "-t", "AT", "--expect", "OK", "--read-hex",
                  "--timeout", "300"], reply_ok, 0)
assert records[-1]["event"] == "RX" and records[-1]["raw_hex"] == "4F4B0D0A"
passed.append("send read-hex records reply")

# 11. listen dumps RX in hex+ascii and restores termios on SIGTERM
records = serial(["listen"], lambda m: os.write(m, b"\r\x11\x13"), 0, stop=True)
assert records[0]["raw_hex"] == "0D1113"
passed.append("listen dumps raw bytes")

# 12. listen with read-hex only still emits records
records = serial(["listen", "--read-hex"], lambda m: os.write(m, b"AB"), 0,
                 stop=True)
assert records[0]["raw_hex"] == "4142"
passed.append("listen read-hex mode")

# 13. SIGINT during listen exits cleanly with code 0
master, slave = pty.openpty()
initial = termios.tcgetattr(slave)
p = spawn(["listen"], slave)
try:
    wait_raw(slave)
    os.write(master, b"data")
    time.sleep(0.1)
    p.send_signal(2)  # SIGINT
    out, err = p.communicate(timeout=3)
    assert p.returncode == 0, (p.returncode, err[:200])
    assert termios.tcgetattr(slave) == initial
    passed.append("listen survives SIGINT")
finally:
    if p.poll() is None:
        p.kill()
        p.wait()
    os.close(master)
    os.close(slave)

# 14. online decode --once decodes a fragmented stream
def fragments(m):
    os.write(m, b"\x55\xAA\x81\xff\x55" + frame[:3])
    time.sleep(0.015)
    os.write(m, frame[3:] + frame)


records = serial(["decode", "--proto", proto, "--once", "--raw-hex"], fragments, 0)
assert len(records) == 1
assert records[0]["raw_hex"] == frame.hex().upper()
assert records[0]["fields"]["spo2"] == 98
passed.append("online decode resyncs across fragments")

# 15. online decode without --once streams every frame
def two_frames(m):
    os.write(m, frame)
    time.sleep(0.05)
    os.write(m, frame)


records = serial(["decode", "--proto", proto, "--raw-hex", "--timeout", "400"],
                  two_frames, 3)
assert len(records) == 2
passed.append("online decode streams all frames")

# 16. explicit timeout resets after each valid frame
t0 = time.monotonic()
def slow_frames(m):
    os.write(m, frame)
    time.sleep(0.25)
    os.write(m, frame)


records = serial(["decode", "--proto", proto, "--timeout", "300"], slow_frames, 3)
elapsed = time.monotonic() - t0
assert elapsed >= 0.5, "deadline was not reset after the second frame: %.2f" % elapsed
passed.append("decode timeout resets on valid frame")

# 17. online decode with no valid frame and --once -> exit 3
serial(["decode", "--proto", proto, "--once", "--timeout", "80"],
       lambda m: os.write(m, b"\x00\x01\x02"), 3)
passed.append("online decode once without valid frame exits 3")

# 18. profile named command drives the exchange
def version_exchange(master):
    assert read_tx(master, b"AT+GMR\r\n")
    os.write(master, b"OK\r\n")


with tempfile.TemporaryDirectory() as tmp:
    prof = Path(tmp) / "profile_tmp.json"
    prof.write_text(json.dumps({
        "device": "", "baud": 115200,
        "commands": {"get_version": {"text": "AT+GMR", "eol": "crlf", "expect": "OK"}}}))
    records = serial(["send", "--profile", str(prof), "--cmd", "get_version",
                      "--timeout", "300"], version_exchange, 0)
    assert records[-1]["raw_hex"] == "4F4B0D0A"
    passed.append("profile named command")

    # 19. CLI payload overrides profile command payload
    prof3 = Path(tmp) / "profile_tmp3.json"
    prof3.write_text(json.dumps({
        "commands": {"raw": {"hex": "55AA0100", "crc": "sum8"}}}))
    master_records = serial(["send", "--profile", str(prof3), "--cmd", "raw",
                             "--hex", "99", "--timeout", "0"], lambda m: None, 0,
                            wait=False)
    # profile command crc still applies: payload plus its sum8 byte
    assert master_records[0]["raw_hex"] == "99" + "%02X" % 0x99
    passed.append("CLI payload overrides profile command")

    # 20. profile project defaults fill baud and device
    prof2 = Path(tmp) / "profile_tmp2.json"
    prof2.write_text(json.dumps({"device": "/no/such/port", "baud": 9600,
                                "format": "8N1"}))
    # no CLI -d: profile device must be used -> open fails with exit 2
    r = subprocess.run([exe, "send", "--profile", str(prof2), "-t", "x"],
                       capture_output=True, timeout=10)
    assert r.returncode == 2, r.returncode
    passed.append("profile project device used without CLI")

# 21. invalid serial format is a config error (exit 1), not an open failure
master, slave = pty.openpty()
p = spawn(["send", "-t", "AT", "-f", "9N1"], slave)
try:
    out, err = p.communicate(timeout=5)
    assert p.returncode == 1, (p.returncode, out[:200], err[:200])
    passed.append("invalid format rejected")
finally:
    if p.poll() is None:
        p.kill()
        p.wait()
    os.close(master)
    os.close(slave)

# 22. Exercise the 7E2 configuration path accepted by the PTY driver.
# A PTY does not verify parity, word size or stop bits on a physical line.
def x(master):
    assert read_tx(master, b"AT")
    os.write(master, b"z")


serial(["send", "-t", "AT", "-f", "7E2", "--timeout", "200"], x, 0)
passed.append("PTY accepts 7E2 configuration request")

# 23. unsupported baud is a config error
master, slave = pty.openpty()
p = spawn(["send", "-t", "AT", "-b", "1337"], slave)
try:
    out, err = p.communicate(timeout=5)
    assert p.returncode == 1, (p.returncode, err[:200])
    passed.append("unsupported baud rejected")
finally:
    if p.poll() is None:
        p.kill()
        p.wait()
    os.close(master)
    os.close(slave)

print("integration_tests: %d checks passed" % len(passed))
