"""Linux PTY and offline integration checks. No hardware or third-party packages."""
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
examples = Path(__file__).resolve().parents[1] / 'examples'
proto = examples / 'proto_spo2.json'
frame = bytes.fromhex((examples / 'capture.hex').read_text())

no_args = subprocess.run([exe], capture_output=True, timeout=4)
help_result = subprocess.run([exe, '--help'], capture_output=True, timeout=4)
assert no_args.returncode == help_result.returncode == 0
assert no_args.stdout == help_result.stdout and b'Quick start' in no_args.stdout
assert not no_args.stderr

for command, option in [('send', b'--expect-hex'), ('listen', b'--read-hex'),
                        ('decode', b'--from-bin-file')]:
    help_text = subprocess.check_output([exe, command, '--help'], timeout=4)
    assert option in help_text and b'Common options' in help_text



def check(args, code):
    r = subprocess.run([exe, *args], capture_output=True, timeout=4)
    assert r.returncode == code, (args, r, code)
    return [json.loads(s) for s in r.stdout.splitlines()]


def serial(args, action, code, stop=False, json_output=True):
    master, slave = pty.openpty()
    initial = termios.tcgetattr(slave)
    options = ['--json'] if json_output else ['--no-timestamp']
    p = subprocess.Popen([exe, *args, '-d', os.ttyname(slave), *options],
                         stdout=subprocess.PIPE, stderr=subprocess.PIPE)
    try:
        deadline = time.monotonic() + 2
        while termios.tcgetattr(slave)[3] & termios.ICANON:
            assert time.monotonic() < deadline and p.poll() is None
            time.sleep(.002)
        action(master)
        if stop:
            assert select.select([p.stdout], [], [], 2)[0]
            p.terminate()
        out, err = p.communicate(timeout=3)
        assert p.returncode == code, (args, out, err)
        assert termios.tcgetattr(slave) == initial
        if json_output:
            return [json.loads(s) for s in out.splitlines()]
        return out.decode()
    finally:
        if p.poll() is None:
            p.kill()
            p.wait()
        os.close(master)
        os.close(slave)


def quoted_echo(master):
    assert select.select([master], [], [], 2)[0]
    body = b'"A"\\\r\n'
    assert os.read(master, 32) == body
    os.write(master, body)


quoted = r'\"A\"\\\r\n'
reply = serial(['send', '-t', quoted, '--expect', quoted], quoted_echo, 0,
               json_output=False)
assert '"' + quoted + '"' in reply


def exchange(master):
    assert select.select([master], [], [], 2)[0]
    assert os.read(master, 32) == bytes.fromhex('010300000002C40B')
    os.write(master, b'\x11O')
    time.sleep(.01)
    os.write(master, b'K\r\nextra')


records = serial(['--hex', '010300000002', '--crc', 'crc16-modbus', '--until', 'hex:0d0a',
                  '--expect', 'OK', '--expect-hex', '114F', '--timeout', '500'], exchange, 0)
assert records[-1]['raw_hex'] == '114F4B0D0A'
serial(['send', '-t', 'AT', '--expect', 'OK', '--timeout', '80'],
       lambda m: os.write(m, b'NO'), 4)
serial(['send', '-t', 'AT', '--timeout', '80'], lambda m: None, 3)
serial(['decode', '--proto', proto, '--once', '--timeout', '80'],
       lambda m: os.write(m, frame[:4]), 3)
records = serial(['listen'], lambda m: os.write(m, b'\r\x11\x13'), 0, stop=True)
assert records[0]['raw_hex'] == '0D1113'

with tempfile.TemporaryDirectory() as tmp:
    log = Path(tmp) / 'uart.log'
    view = serial(['listen', '--log', log, '--log-format', 'text'],
                  lambda m: os.write(m, b'ABC' + bytes(14)),
                  0, stop=True, json_output=False)
    assert 'RX  |  17 B  |  HEX / ASCII' in view
    assert '00000000  41 42 43' in view and '00000010  00' in view
    assert '|ABC.............|' in view
    assert log.read_text() == view



def fragments(m):
    os.write(m, b'\x55\xAA\x81\xff\x55' + frame[:3])
    time.sleep(.015)
    os.write(m, frame[3:] + frame)


records = serial(['decode', '--proto', proto, '--once', '--raw-hex'], fragments, 0)
assert len(records) == 1 and records[0]['raw_hex'] == frame.hex().upper()
assert records[0]['fields'] == dict(spo2=98, heart_rate=75, pi_index=3.5, sensor_status='NORMAL')
view = subprocess.check_output([exe, 'decode', '--proto', proto, '--from-hex-file',
                                examples / 'capture.hex', '--once', '--raw-hex',
                                '--no-timestamp'], text=True, timeout=4)
assert 'FRAME  |  11 B  |  VITALS_REPORT (0x81)  |  Checksum OK' in view
assert '00000000  55 AA' in view
assert '  spo2           98 %' in view
assert '  sensor_status  NORMAL (0)' in view

check(['send', '-t', 'x', '-d', '/missing/sercli'], 2)
check(['send', '--hex', 'A'], 1)
with tempfile.TemporaryDirectory() as tmp:
    path, capture = Path(tmp)/'proto.json', Path(tmp)/'dump.bin'
    spec = json.loads(proto.read_text())
    bad = frame[:-1] + b'\x72'
    capture.write_bytes(bad + frame + frame)
    args = ['decode', '--proto', path, '--from-bin-file', capture, '--json']
    for policy, code, count in [('err', 4, 0), ('drop', 0, 2), ('warn', 0, 3)]:
        spec['checksum']['on_fail'] = policy
        path.write_text(json.dumps(spec))
        assert len(check(args, code)) == count
    path.write_text(json.dumps(dict(endian='big', framing=dict(fixed_length=4),
                                    fields=[dict(name='v', type='i32', offset=0)])))
    capture.write_bytes(bytes.fromhex('fffffffe'))
    assert check(args, 0)[0]['fields']['v'] == -2
