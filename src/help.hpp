#pragma once
#include <iostream>
#include <string>

inline void print_help(const std::string &command) {
  if (command.empty()) {
    std::cout << R"(sercli  |  Linux serial testing and protocol decoding

Usage
  sercli <command> [options]
  sercli -d DEVICE -t TEXT
  sercli -d DEVICE --hex HEX
  sercli help [command]
  sercli --version

Commands
  ports    List candidate serial devices without opening them
  send     Send bytes, optionally wait for and check a reply
  listen   Monitor incoming bytes in Hex and ASCII
  decode   Decode protocol frames from a port or a capture file
  self-test  Run built-in checks without hardware

Quick start
  sercli ports
  sercli listen ttyUSB0
  sercli send ttyUSB0 AT --eol crlf --expect OK
  sercli decode examples/proto_spo2.json examples/capture.hex --once

No hardware? Run sercli self-test. No port is selected automatically.
Run sercli <command> --help for command options.
)";
    return;
  }
  if (command == "ports") {
    std::cout << R"(sercli ports  |  List common serial devices without opening them

Usage
  sercli ports [--json]

One device path per line, or JSON Lines with a "device" field.
A listed port may be busy or unavailable. For custom ports use -d PATH.
No matches: exit 0, no JSON records.
)";
    return;
  }
  if (command == "self-test") {
    std::cout << R"(sercli self-test  |  Run built-in integration checks

Usage
  sercli self-test

Checks codecs, PTY send and receive, Profile settings, capture replay and logs.
Needs /dev/ptmx and a writable temporary directory. Exits 0 if all checks pass, or 1 on failure.
)";
    return;
  }
  if (command == "send") {
    std::cout
        << R"(sercli send  |  Send a payload and optionally check the reply

Usage
  sercli send PORT TEXT [options]       Text only; no implicit line ending
  sercli send PORT --hex HEX [options]
  sercli send -d DEVICE [options] <payload>
  sercli send --profile PATH --cmd NAME [options]

PORT: use a name from sercli ports (ttyUSB0) or an absolute device path.
For text beginning with a flag, use --text=--json to send literal --json.

Payload (choose one)
  -t, --text TEXT      Text with \r, \n, \t, \\, \" and \xHH escapes
      --hex HEX        Hex bytes, with optional spaces
      --file PATH      Read payload bytes from a file
      --stdin          Read payload bytes from standard input
      --cmd NAME       Use a named command from --profile

Reply (repeat --expect and --expect-hex to require ALL matches)
      --timeout MS     Wait up to MS (default 1000 when waiting, 0 to skip)
      --expect TEXT    Require the reply to contain this text
      --expect-hex HEX Require the reply to contain these bytes
      --until DELIM    Stop at text or a hex: delimiter
      --read-hex       Display the reply in Hex

Send options
      --eol TYPE       none (default), lf, cr or crlf
      --crc TYPE       none (default), sum8, xor, crc8 or crc16-modbus

Example
  sercli send -d /dev/ttyUSB0 -t 'AT' --eol crlf --expect OK
)";
  } else if (command == "listen") {
    std::cout << R"(sercli listen  |  Monitor incoming bytes until Ctrl-C

Usage
  sercli listen PORT [options]   e.g. ttyUSB0 or /dev/ttyUSB0
  sercli listen -d DEVICE [options]

Listen options
      --read-hex       Show Hex only (default shows Hex and ASCII)

Example
  sercli listen -d /dev/ttyUSB0 --log uart.log --log-format text
)";
  } else {
    std::cout << R"(sercli decode  |  Parse frames using a JSON protocol

Usage
  sercli decode PROTO.json CAPTURE.hex [options]
  sercli decode PROTO.json CAPTURE.bin [options]
  sercli decode PROTO.json -d DEVICE [options]
  sercli decode --proto PATH -d DEVICE [options]
  sercli decode --proto PATH --from-hex-file PATH [options]
  sercli decode --proto PATH --from-bin-file PATH [options]

Decode options
      --proto PATH     Protocol JSON file (or first argument)
      --from-hex-file PATH   Replay Hex text
      --from-bin-file PATH   Replay raw binary
      --once           Exit after the first valid frame
      --timeout MS     Online timeout (default 1000 with --once)
      --raw-hex        Include the full frame in Hex

Example
  sercli decode --proto examples/proto_spo2.json \
    --from-hex-file examples/capture.hex --once --raw-hex
)";
  }
  std::cout << R"(
Common options (use --name=value for option-like values)
  -d, --device PATH    Serial device (can be set in the profile)
  -b, --baud RATE      Baud rate (default 115200)
  -f, --format FORMAT  Serial format (default 8N1)
      --flow MODE      none (default), rtscts or xonxoff
      --profile PATH   Project defaults and named commands
      --json           Write JSON Lines to standard output
      --log PATH       Append records to a file
      --log-format FMT json (default) or text
      --timestamp      Include millisecond timestamps (default)
      --no-timestamp   Omit timestamps
  -h, --help           Show help
)";
}
