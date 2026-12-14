"""Offline tests for sercli: CLI surface, exit codes and the protocol engine.

No PTY and no hardware: every check here runs the built binary against files.
Run directly or via CTest (registered in CMakeLists.txt).
"""
import json
import subprocess
import sys
import tempfile
from pathlib import Path

exe = sys.argv[1]
examples = Path(__file__).resolve().parents[1] / "examples"
passed = []


def run(args, **kw):
    return subprocess.run([exe, *args], capture_output=True, timeout=15, **kw)


def expect(name, args, code, **kw):
    r = run(args, **kw)
    assert r.returncode == code, (name, args, r.returncode,
                                  r.stdout[:300], r.stderr[:300])
    passed.append(name)


def records(name, args, code):
    r = run(args)
    assert r.returncode == code, (name, args, r.returncode,
                                  r.stdout[:300], r.stderr[:300])
    out = [json.loads(s) for s in r.stdout.splitlines()]
    passed.append(name)
    return out


def text(name, args, code, *must):
    r = run(args)
    assert r.returncode == code, (name, args, r.returncode, r.stderr[:300])
    view = r.stdout.decode()
    for token in must:
        assert token in view, (name, token, view[:400])
    passed.append(name)
    return view


def writeProto(dirpath, spec):
    path = dirpath / "proto.json"
    path.write_text(json.dumps(spec))
    return str(path)


def spo2():
    return json.loads((examples / "proto_spo2.json").read_text())


frame = bytes.fromhex((examples / "capture.hex").read_text())

# ---------------------------------------------------------------- help surface
expect("no args prints help", [], 0)
expect("--help prints help", ["--help"], 0)
expect("send --help", ["send", "--help"], 0)
expect("listen --help", ["listen", "--help"], 0)
expect("decode --help", ["decode", "--help"], 0)
r = run(["send", "--help"])
assert b"--expect-hex" in r.stdout and b"Common options" in r.stdout
r = run(["listen", "--help"])
assert b"--read-hex" in r.stdout
r = run(["decode", "--help"])
assert b"--from-bin-file" in r.stdout

# ------------------------------------------------------------- CLI validation
expect("unknown command", ["frobnicate"], 1)
expect("invalid option for send", ["send", "--bogus"], 1)
expect("invalid option for decode", ["decode", "--bogus"], 1)
expect("missing option value", ["send", "-t"], 1)
expect("unknown short flag", ["send", "-x", "y"], 1)
expect("baud not numeric", ["send", "-t", "x", "-b", "fast"], 1)
expect("timeout not numeric", ["send", "-t", "x", "--timeout", "soon"], 1)
expect("incomplete hex payload", ["send", "--hex", "A"], 1)
expect("two payload sources rejected", ["send", "-t", "a", "--hex", "41"], 1)
expect("no payload source rejected", ["send"], 1)
expect("missing device is a config error", ["send", "-t", "x"], 1)
expect("missing device via alias", ["send", "-d", "/no/such/port", "-t", "x"], 2)
expect("stdin payload reaches port open", ["send", "--stdin", "-d", "/no/such"],
       2, input=b"\x00\xFF")
expect("missing payload file", ["send", "--file", "/no/file.bin"], 2)
expect("timeout 0互斥 with expect", ["send", "-t", "x", "--expect", "OK",
                                      "--timeout", "0"], 1)
expect("invalid text escape rejected",
       ["send", "-t", "x\\q"], 1)

# ------------------------------------------------------------ proto loading
with tempfile.TemporaryDirectory() as tmp:
    tmp = Path(tmp)
    expect("missing proto file", ["decode", "--proto", "/no/proto.json",
                                  "--from-hex-file",
                                  str(examples / "capture.hex")], 1)
    bad = tmp / "bad.json"
    bad.write_text("[1,2]")
    expect("proto not an object", ["decode", "--proto", str(bad),
                                   "--from-hex-file",
                                   str(examples / "capture.hex")], 1)
    bad.write_text("{oops")
    expect("proto malformed json", ["decode", "--proto", str(bad),
                                    "--from-hex-file",
                                    str(examples / "capture.hex")], 1)
    expect("two replay sources rejected",
           ["decode", "--proto", str(examples / "proto_spo2.json"),
            "--from-hex-file", str(examples / "capture.hex"),
            "--from-bin-file", str(examples / "capture.hex")], 1)
    odd = tmp / "odd.hex"
    odd.write_text("55 AA 81 07 62 4B 00 23 00 00 5")
    expect("odd hex digit at EOF", ["decode", "--proto",
                                    str(examples / "proto_spo2.json"),
                                    "--from-hex-file", str(odd)], 1)

# ------------------------------------------------------- checksum algorithms
def crc8(data):
    v = 0
    for b in data:
        v ^= b
        for _ in range(8):
            v = ((v << 1) ^ 0x07) & 0xFF if v & 0x80 else (v << 1) & 0xFF
    return v


def crc16(data):
    v = 0xFFFF
    for b in data:
        v ^= b
        for _ in range(8):
            v = (v >> 1) ^ 0xA001 if v & 1 else v >> 1
    return v


with tempfile.TemporaryDirectory() as tmp:
    tmp = Path(tmp)

    def checksumProto(alg, **kw):
        spec = spo2()
        # end_offset is -w-1 so the range stops before the checksum bytes
        spec["checksum"] = {"type": alg, "start_offset": 2,
                            "end_offset": -(alg == "crc16-modbus" and 3 or 2),
                            "check_offset": -2 if alg == "crc16-modbus" else -1,
                            "on_fail": "warn"}
        spec["checksum"].update(kw)
        return writeProto(tmp, spec)

    # sum8 over [CMD..payload] == last byte
    recs = records("sum8 valid frame", ["decode", "--proto",
                                        checksumProto("sum8"),
                                        "--from-hex-file",
                                        str(examples / "capture.hex"),
                                        "--json"], 0)
    assert recs[0]["checksum_ok"] is True and recs[0]["msg"] == "VITALS_REPORT"

    bad = tmp / "bad.bin"
    bad.write_bytes(frame[:-1] + bytes([frame[-1] ^ 0xFF]))
    for alg, fn in [("sum8", lambda d: sum(d) & 0xFF),
                    ("xor", lambda d: __import__("functools").reduce(
                        __import__("operator").ixor, d, 0)),
                    ("crc8", crc8),
                    ("crc16-modbus", crc16)]:
        spec = checksumProto(alg)
        # rewrite the frame with a correct checksum for this algorithm;
        # crc16 occupies two bytes so the length field must say 8
        if alg == "crc16-modbus":
            # checksum covers [2, len-2): CMD, LEN and the six payload bytes
            body = bytes([0x81, 0x08]) + frame[4:10]
            c = crc16(body)
            fixed = bytes([0x55, 0xAA]) + body + bytes([c & 0xFF, c >> 8])
        else:
            body = frame[:2] + frame[2:-1]
            # checksum covers [2, size-1): CMD through the last payload byte
            c = fn(body[2:])
            fixed = body + bytes([c])
        bad.write_bytes(fixed + fixed)
        recs = records(alg + " valid frame", ["decode", "--proto", spec,
                                              "--from-bin-file", str(bad),
                                              "--json"], 0)
        assert len(recs) == 2 and all(r["checksum_ok"] for r in recs)

    # warn: bad frame still emitted with checksum_ok false
    bad.write_bytes(frame[:-1] + bytes([frame[-1] ^ 0x01]) + frame + frame)
    recs = records("warn emits failed frame", ["decode", "--proto",
                                               checksumProto("sum8"),
                                               "--from-bin-file", str(bad),
                                               "--json"], 0)
    assert len(recs) == 3 and recs[0]["checksum_ok"] is False
    assert recs[0]["msg"] == "VITALS_REPORT"

    # drop: failed frame silently removed
    spec = checksumProto("sum8", on_fail="drop")
    recs = records("drop removes failed frame", ["decode", "--proto", spec,
                                                 "--from-bin-file",
                                                 str(bad), "--json"], 0)
    assert len(recs) == 2 and all(r["checksum_ok"] for r in recs)

    # err: aborts with exit code 4, nothing emitted
    spec = checksumProto("sum8", on_fail="err")
    recs = records("err aborts on mismatch", ["decode", "--proto", spec,
                                              "--from-bin-file",
                                              str(bad), "--json"], 4)
    assert recs == []

    # checksum size must match algorithm width
    expect("checksum size mismatch", ["decode", "--proto",
                                     checksumProto("sum8", size=2),
                                     "--from-hex-file",
                                     str(examples / "capture.hex")], 1)
    expect("unknown checksum policy",
           ["decode", "--proto", checksumProto("sum8", on_fail="explode"),
            "--from-hex-file", str(examples / "capture.hex")], 1)

# ------------------------------------------------------------------- framing
with tempfile.TemporaryDirectory() as tmp:
    tmp = Path(tmp)

    def framingProto(framing, fields, **kw):
        spec = {"name": "F", "framing": framing, "fields": fields}
        spec.update(kw)
        return writeProto(tmp, spec)

    def binFile(name, data):
        p = tmp / name
        p.write_bytes(data)
        return str(p)

    # fixed length, little endian i32
    p = framingProto({"sync_bytes": ["A5"], "fixed_length": 5},
                      [{"name": "v", "type": "i32", "offset": 1}])
    recs = records("fixed length i32", ["decode", "--proto", p,
                                        "--from-bin-file",
                                        binFile("f1.bin", b"\xA5\x02\x00\x00\x00"),
                                        "--json"], 0)
    assert recs[0]["fields"]["v"] == 2

    # fixed length without sync, back-to-back frames
    p = framingProto({"fixed_length": 4}, [{"name": "v", "type": "u8", "offset": 0}])
    recs = records("no sync back-to-back frames",
                   ["decode", "--proto", p, "--from-bin-file",
                    binFile("f2.bin", b"\xAA\xBB\xCC\xDD" * 2), "--json"], 0)
    assert [r["fields"]["v"] for r in recs] == [0xAA, 0xAA] and len(recs) == 2

    # variable length little endian with add_bytes
    p = framingProto({"sync_bytes": ["99"],
                       "length_field": {"offset": 1, "size": 1, "add_bytes": 2},
                       "max_frame_len": 64},
                      [{"name": "v", "type": "u8", "offset": 2}])
    recs = records("variable length add_bytes",
                   ["decode", "--proto", p, "--from-bin-file",
                    binFile("f3.bin", bytes([0x99, 0x05, 0x11, 0x22, 0x33, 0x44, 0x55])),
                    "--json"], 0)
    assert recs[0]["fields"]["v"] == 0x11

    # variable length big endian
    p = framingProto({"sync_bytes": ["99"],
                       "length_field": {"offset": 1, "size": 2, "endian": "big",
                                        "add_bytes": 1},
                       "max_frame_len": 64},
                      [{"name": "v", "type": "u8", "offset": 3}])
    recs = records("variable length big endian",
                   ["decode", "--proto", p, "--from-bin-file",
                    binFile("f4.bin", bytes([0x99, 0x00, 0x03, 0xAA])), "--json"], 0)
    assert recs[0]["fields"]["v"] == 0xAA

    # length beyond max_frame_len slides one byte and resyncs on next frame
    p = framingProto({"sync_bytes": ["99"],
                       "length_field": {"offset": 1, "size": 1, "add_bytes": 0},
                       "max_frame_len": 8},
                      [{"name": "v", "type": "u8", "offset": 2}])
    recs = records("oversized length slides and resyncs",
                   ["decode", "--proto", p, "--from-bin-file",
                    binFile("f5.bin", bytes([0x99, 0xC8, 0x99, 0x03, 0x77])),
                    "--json"], 0)
    assert len(recs) == 1 and recs[0]["fields"]["v"] == 0x77

    # noise byte before sync still decodes
    recs = records("junk byte before sync",
                   ["decode", "--proto", p, "--from-bin-file",
                    binFile("f6.bin", b"\x00" + bytes([0x99, 0x03, 0x77])),
                    "--json"], 0)
    assert recs[0]["fields"]["v"] == 0x77

    # framing must choose exactly one of fixed/length
    expect("fixed and length_field both set",
           ["decode", "--proto", framingProto(
               {"fixed_length": 4, "length_field": {"offset": 0, "size": 1}},
               [{"name": "v", "type": "u8", "offset": 0}]),
               "--from-bin-file", binFile("x.bin", b"\x00")], 1)
    expect("neither fixed nor length_field",
           ["decode", "--proto", framingProto({}, [{"name": "v", "type": "u8",
                                                     "offset": 0}]),
               "--from-bin-file", binFile("x.bin", b"\x00")], 1)

# ------------------------------------------------------------------- dispatch
with tempfile.TemporaryDirectory() as tmp:
    tmp = Path(tmp)

    def dispatchProto(messages, **kw):
        spec = spo2()
        spec["dispatch"] = {"offset": 2, "size": 1}
        spec["messages"] = messages
        spec.pop("checksum", None)
        spec.update(kw)
        return writeProto(tmp, spec)

    def msgFile(name, cmd, payload=b"\x07\x62\x4B\x00\x23\x00\x00\x58"):
        return binFile(name, bytes([0x55, 0xAA, cmd]) + payload)

    # hex key matches, default catches unknown command
    spec = dispatchProto({"0x81": spo2()["messages"]["0x81"],
                          "default": {"name": "UNKNOWN_FRAME",
                                      "fields": [{"name": "raw", "type": "bytes",
                                                  "offset": 4, "length": -1}]}})
    recs = records("default message fallback",
                   ["decode", "--proto", spec, "--from-bin-file",
                    msgFile("d1.bin", 0x82), "--json"], 0)
    assert recs[0]["msg"] == "UNKNOWN_FRAME" and recs[0]["cmd"] == "0x82"

    # decimal key normalizes to the same id
    spec = dispatchProto({"130": {"name": "OTHER", "fields": [
        {"name": "v", "type": "u8", "offset": 4}]}})
    recs = records("decimal message key",
                   ["decode", "--proto", spec, "--from-bin-file",
                    msgFile("d2.bin", 0x82), "--json"], 0)
    assert recs[0]["msg"] == "OTHER" and recs[0]["cmd"] == "0x82"

    # no default and unmatched command: frame skipped
    spec = dispatchProto({"0x81": spo2()["messages"]["0x81"]})
    recs = records("no default skips unknown frame",
                   ["decode", "--proto", spec, "--from-bin-file",
                    msgFile("d3.bin", 0x82), "--json"], 0)
    assert recs == []

    # Uppercase hex prefix is equivalent to lowercase; leading zeroes still
    # mean decimal for keys that have neither prefix.
    spec = dispatchProto({"0X82": {"name": "OTHER", "fields": []},
                          "010": {"name": "DECIMAL", "fields": []}})
    for cmd, name in [(0x82, "OTHER"), (10, "DECIMAL")]:
        recs = records("dispatch " + name,
                       ["decode", "--proto", spec, "--from-bin-file",
                        msgFile("prefix.bin", cmd), "--json"], 0)
        assert [r["msg"] for r in recs] == [name]

    # duplicate keys after normalization rejected
    expect("duplicate normalized message keys",
           ["decode", "--proto", dispatchProto({"0x11": {"name": "A", "fields": [
               {"name": "v", "type": "u8", "offset": 0}]},
               "17": {"name": "B", "fields": [{"name": "v", "type": "u8",
                                               "offset": 0}]}}),
               "--from-bin-file", binFile("x.bin", b"\x00")], 1)
    expect("dispatch size out of range",
           ["decode", "--proto", writeProto(tmp, dict(spo2(),
                                                      dispatch={"offset": 2, "size": 5})),
            "--from-bin-file", msgFile("x.bin", 0x81)], 1)

# -------------------------------------------------------------------- fields
with tempfile.TemporaryDirectory() as tmp:
    tmp = Path(tmp)

    def fieldProto(fields, framing={"sync_bytes": ["A5"], "fixed_length": 8}):
        return writeProto(tmp, {"name": "F", "framing": framing, "fields": fields})

    def fieldFile(name, body):
        return binFile(name, body)

    # signed 16 bit little endian
    p = fieldProto([{"name": "v", "type": "i16", "offset": 1}])
    recs = records("i16 negative value",
                   ["decode", "--proto", p, "--from-bin-file",
                    fieldFile("i1.bin", b"\xA5\xFE\xFF\x00\x00\x00\x00\x00"), "--json"], 0)
    assert recs[0]["fields"]["v"] == -2

    # big endian field overrides global little endian
    p = fieldProto([{"name": "v", "type": "u16", "offset": 1, "endian": "big"}])
    recs = records("field endian override",
                   ["decode", "--proto", p, "--from-bin-file",
                    fieldFile("i2.bin", b"\xA5\x01\x00\x00\x00\x00\x00\x00"), "--json"], 0)
    assert recs[0]["fields"]["v"] == 0x0100

    # scale and bias
    p = fieldProto([{"name": "v", "type": "u16", "offset": 1, "scale": 0.1,
                     "bias": 2.5}])
    recs = records("scale and bias",
                   ["decode", "--proto", p, "--from-bin-file",
                    fieldFile("i3.bin", b"\xA5\x64\x00\x00\x00\x00\x00\x00"), "--json"], 0)
    assert abs(recs[0]["fields"]["v"] - 12.5) < 1e-9

    # f32 IEEE 754 little endian: 00 00 80 40 == 4.0
    p = fieldProto([{"name": "v", "type": "f32", "offset": 1}])
    recs = records("f32 value",
                   ["decode", "--proto", p, "--from-bin-file",
                    fieldFile("i4.bin", b"\xA5\x00\x00\x80\x40\x00\x00\x00"), "--json"], 0)
    assert abs(recs[0]["fields"]["v"] - 4.0) < 1e-6

    # The terminal distinguishes IEEE markers. JSON uses null for non-finite
    # values, but the sign of a finite -0.0 must survive replay.
    p = fieldProto([{"name": "v", "type": "f32", "offset": 0, "endian": "big"}],
                   {"fixed_length": 4})
    samples = fieldFile("float.bin", bytes.fromhex(
        "80000000 7FC00000 7F800000 FF800000"))
    args = ["decode", "--proto", p, "--from-bin-file", samples, "--no-timestamp"]
    text("IEEE human markers", args, 0, "v  -0.0", "v  NaN", "v  +Inf", "v  -Inf")
    recs = records("IEEE finite and non-finite JSON", args + ["--json"], 0)
    assert str(recs[0]["fields"]["v"]) == "-0.0"
    assert [r["fields"]["v"] for r in recs[1:]] == [None, None, None]

    # Explicit bit display complements, not replaces, the scaled reading.
    p = fieldProto([{"name": "i", "type": "i16", "offset": 0,
                     "scale": 0.5, "unit": "mV", "format": "hex"},
                    {"name": "b", "type": "i8", "offset": 1,
                     "bias": 9, "format": "bin"}], {"fixed_length": 2})
    args = ["decode", "--proto", p, "--from-bin-file",
            fieldFile("scaled.bin", bytes.fromhex("FE FF")), "--no-timestamp"]
    text("scaled signed field bit patterns", args, 0,
         "i  -1.0 mV (raw: 0xFFFE)", "b  8.0 (raw: 0b11111111)")
    recs = records("scaled bit display is human-only", args + ["--json"], 0)
    assert recs[0]["fields"] == {"i": -1, "b": 8}

    # bytes field emits uppercase hex without spaces
    p = fieldProto([{"name": "v", "type": "bytes", "offset": 1, "length": 4}])
    recs = records("bytes field hex output",
                   ["decode", "--proto", p, "--from-bin-file",
                    fieldFile("i5.bin", b"\xA5DEADBEEF0000"), "--json"], 0)
    assert recs[0]["fields"]["v"] == "44454144"  # ASCII "DEAD"

    # ascii field with display escaping
    p = fieldProto([{"name": "v", "type": "ascii", "offset": 1, "length": 2}])
    view = text("ascii field json value",
                ["decode", "--proto", p, "--from-bin-file",
                 fieldFile("i6.bin", b"\xA5OK\x00\x00\x00\x00\x00"), "--json"], 0)
    recs = view and [json.loads(s) for s in view.splitlines()]
    assert recs[0]["fields"]["v"] == "OK"
    view = text("ascii field human escaping",
                ["decode", "--proto", p, "--from-bin-file",
                 fieldFile("i7.bin", b"\xA5O\x01K\x00\x00\x00\x00"), "--no-timestamp"], 0,
                '"O\\x01"')
    assert True

    # negative length: end = frame size + length (exclusive)
    p = fieldProto([{"name": "v", "type": "bytes", "offset": 1, "length": -2}])
    recs = records("negative field length",
                   ["decode", "--proto", p, "--from-bin-file",
                    fieldFile("i8.bin", b"\xA5AABBCCDDEEFF"), "--json"], 0)
    assert recs[0]["fields"]["v"] == "4141424243"  # hex of AABBCC

    # enum label in json, raw value kept in display
    p = fieldProto([{"name": "s", "type": "u8", "offset": 1,
                     "enum": {"0": "NORMAL", "1": "FINGER_OUT"}}])
    recs = records("enum label json",
                   ["decode", "--proto", p, "--from-bin-file",
                    fieldFile("i9.bin", b"\xA5\x01\x00\x00\x00\x00\x00\x00"), "--json"], 0)
    assert recs[0]["fields"]["s"] == "FINGER_OUT"
    text("enum label human",
         ["decode", "--proto", p, "--from-bin-file",
          fieldFile("i10.bin", b"\xA5\x01\x00\x00\x00\x00\x00\x00"), "--no-timestamp"],
         0, "FINGER_OUT (1)")

    # hex/bin display formats keep bit patterns in human view
    p = fieldProto([{"name": "v", "type": "u16", "offset": 1, "format": "hex"}])
    text("hex display format",
         ["decode", "--proto", p, "--from-bin-file",
          fieldFile("i11.bin", b"\xA5\x64\x00\x00\x00\x00\x00\x00"), "--no-timestamp"],
         0, "0x64")
    p = fieldProto([{"name": "v", "type": "u16", "offset": 1, "format": "bin"}])
    text("bin display format",
         ["decode", "--proto", p, "--from-bin-file",
          fieldFile("i12.bin", b"\xA5\x64\x00\x00\x00\x00\x00\x00"), "--no-timestamp"],
         0, "0b0000000001100100")

    # field beyond frame boundary is an error, not a crash
    p = fieldProto([{"name": "v", "type": "u8", "offset": 9}])
    expect("field outside frame", ["decode", "--proto", p,
                                   "--from-bin-file",
                                   fieldFile("i13.bin", b"\xA5\x01\x00\x00\x00\x00\x00\x00")], 1)

    # duplicate field names rejected at load time
    expect("duplicate field name",
           ["decode", "--proto", fieldProto(
               [{"name": "v", "type": "u8", "offset": 0},
                {"name": "v", "type": "u8", "offset": 1}]),
               "--from-bin-file", fieldFile("x.bin", b"\xA5\x01")], 1)
    expect("unknown field type",
           ["decode", "--proto", fieldProto(
               [{"name": "v", "type": "u64", "offset": 0}]),
               "--from-bin-file", fieldFile("x.bin", b"\xA5\x01")], 1)

# ------------------------------------------------------- output & timestamps
with tempfile.TemporaryDirectory() as tmp:
    tmp = Path(tmp)
    p = str(examples / "proto_spo2.json")

    recs = records("timestamp present by default",
                   ["decode", "--proto", p, "--from-hex-file",
                    str(examples / "capture.hex"), "--json"], 0)
    import re
    assert re.match(r"^\d{4}-\d{2}-\d{2}T\d{2}:\d{2}:\d{2}\.\d{3}$", recs[0]["ts"])

    recs = records("no timestamp when asked",
                   ["decode", "--proto", p, "--from-hex-file",
                    str(examples / "capture.hex"), "--json", "--no-timestamp"], 0)
    assert "ts" not in recs[0]

    recs = records("raw-hex attaches full frame",
                   ["decode", "--proto", p, "--from-hex-file",
                    str(examples / "capture.hex"), "--json", "--raw-hex"], 0)
    assert recs[0]["raw_hex"] == frame.hex().upper()
    recs = records("raw-hex absent by default",
                   ["decode", "--proto", p, "--from-hex-file",
                    str(examples / "capture.hex"), "--json"], 0)
    assert "raw_hex" not in recs[0]

    # two frames in one capture both decode
    cap = tmp / "two.hex"
    cap.write_text((examples / "capture.hex").read_text() + "\n" +
                   (examples / "capture.hex").read_text())
    recs = records("two frames one capture",
                   ["decode", "--proto", p, "--from-hex-file", str(cap),
                    "--json"], 0)
    assert len(recs) == 2 and all(r["checksum_ok"] for r in recs)

    # --once exits after first valid frame
    recs = records("once stops at first valid frame",
                   ["decode", "--proto", p, "--from-hex-file", str(cap),
                    "--once", "--json"], 0)
    assert len(recs) == 1

    # --once with no valid frame anywhere exits 3
    empty = tmp / "empty.hex"
    empty.write_text("00 00 00")
    expect("once without valid frame exits 3",
           ["decode", "--proto", p, "--from-hex-file", str(empty),
            "--once"], 3)
    expect("without once empty capture exits 0",
           ["decode", "--proto", p, "--from-hex-file", str(empty)], 0)

    # json log mirrors stdout
    log = tmp / "out.jsonl"
    r = run(["decode", "--proto", p, "--from-hex-file",
             str(examples / "capture.hex"), "--json", "--log", str(log)])
    assert r.returncode == 0
    # the log also carries a hidden FRAME event record before the decoded record
    assert log.read_text().splitlines()[1:] == r.stdout.decode().splitlines()
    assert '"event":"FRAME"' in log.read_text()

    # text log keeps the human layout
    log = tmp / "out.txt"
    r = run(["decode", "--proto", p, "--from-hex-file",
             str(examples / "capture.hex"), "--log", str(log),
             "--log-format", "text"])
    assert r.returncode == 0
    view = log.read_text()
    assert "FRAME" in view and "Checksum OK" in view and "spo2" in view

    # log-format without log is rejected
    expect("log-format requires log",
           ["decode", "--proto", p, "--from-hex-file",
            str(examples / "capture.hex"), "--log-format", "text"], 1)

    # human view layout for the reference frame
    text("human frame layout",
         ["decode", "--proto", p, "--from-hex-file",
          str(examples / "capture.hex"), "--raw-hex", "--no-timestamp"], 0,
         "FRAME  |  11 B  |  VITALS_REPORT (0x81)  |  Checksum OK",
         "00000000  55 AA",
         "  spo2           98 %",
         "  sensor_status  NORMAL (0)")

# --------------------------------------------------------------------- profile
with tempfile.TemporaryDirectory() as tmp:
    tmp = Path(tmp)
    prof = tmp / "p.json"
    prof.write_text(json.dumps({
        "project": "t", "device": "/no/such/port", "baud": 9600,
        "default_timeout_ms": 400,
        "commands": {"beep": {"text": "ATZ", "eol": "crlf", "expect": "OK"},
                     "raw": {"hex": "55AA0100", "crc": "sum8"}}}))
    expect("profile missing named command",
           ["send", "--profile", str(prof), "--cmd", "nope"], 1)
    bad = tmp / "badprof.json"
    bad.write_text("[1]")
    expect("profile not an object", ["send", "--profile", str(bad)], 1)
    # project device from profile is used when CLI omits -d
    expect("profile project device used",
           ["send", "--profile", str(prof), "-t", "x"], 2)
    # project default_timeout_ms applies to send waiting
    r = run(["send", "--profile", str(prof), "--cmd", "raw",
             "-d", "/no/such/port"])
    assert r.returncode == 2  # device error wins; timeout path covered in PTY test

print("unit_tests: %d checks passed" % len(passed))
