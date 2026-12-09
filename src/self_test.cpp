#include "self_test.hpp"
#include "decoder.hpp"
#include "serial_port.hpp"
#include <fcntl.h>
#include <poll.h>
#include <unistd.h>

namespace {
constexpr auto io_timeout = std::chrono::seconds(1);

class PseudoTerminal {
  int master = posix_openpt(O_RDWR | O_NOCTTY | O_CLOEXEC);

public:
  PseudoTerminal() = default;
  PseudoTerminal(const PseudoTerminal &) = delete;
  ~PseudoTerminal() {
    if (master >= 0)
      close(master);
  }

  std::string device() const {
    char path[256];
    if (master < 0 || grantpt(master) || unlockpt(master) ||
        ptsname_r(master, path, sizeof(path)))
      throw Error(2, "cannot open a Linux pseudo-terminal");
    return path;
  }

  void write_bytes(const Bytes &bytes) const {
    if (write(master, bytes.data(), bytes.size()) != ssize_t(bytes.size()))
      throw Error(2, "cannot write pseudo-terminal bytes");
  }

  Bytes read_bytes(size_t size) const {
    Bytes result(size);
    size_t offset = 0;
    const auto deadline = Clock::now() + io_timeout;
    while (offset < size) {
      const auto remaining =
          std::chrono::ceil<std::chrono::milliseconds>(deadline - Clock::now());
      pollfd fd{master, POLLIN, 0};
      if (remaining.count() <= 0 || poll(&fd, 1, remaining.count()) <= 0)
        throw Error(2, "pseudo-terminal read timed out");
      auto count = read(master, result.data() + offset, size - offset);
      if (count <= 0)
        throw Error(2, "cannot read pseudo-terminal bytes");
      offset += count;
    }
    return result;
  }
};

void require(bool result, const char *message) {
  if (!result)
    throw std::runtime_error(message);
}

void check_codecs() {
  auto bytes = escaped(R"(123456789)");
  require(hex(unhex("00 0d ff")) == "000DFF", "hex conversion");
  require(escaped(R"(A\x00\r\n)") == Bytes({'A', 0, 13, 10}), "text escapes");
  require(checksum(bytes, 0, bytes.size(), "crc8") == 0xF4, "CRC-8 vector");
  require(checksum(bytes, 0, bytes.size(), "crc16-modbus") == 0x4B37,
          "CRC-16/Modbus vector");
}

void check_serial_protocol() {
  PseudoTerminal terminal;
  Port port({{"device", terminal.device()},
             {"baud", 115200},
             {"format", "8N1"},
             {"flow", "none"}});
  const Bytes request = {0x41, 0x0D, 0x0A, 0x11, 0x13};
  port.send(request);
  require(terminal.read_bytes(request.size()) == request, "serial TX mismatch");

  Protocol protocol(Json::parse(R"({
    "name":"TEST_FRAME",
    "framing":{"sync_bytes":["55","AA"],"fixed_length":4},
    "checksum":{"type":"sum8","start_offset":2,"on_fail":"err"},
    "fields":[{"name":"value","offset":2,"type":"u8"}]
  })"));
  auto ingest = [&](const Bytes &input) {
    terminal.write_bytes(input);
    Bytes bytes;
    auto deadline = Clock::now() + io_timeout;
    while (bytes.size() < input.size()) {
      Bytes chunk;
      require(port.receive(chunk, deadline), "serial RX timed out");
      bytes.insert(bytes.end(), chunk.begin(), chunk.end());
    }
    require(bytes == input, "serial RX mismatch");
    protocol.append(bytes);
  };
  ingest({0x00, 0x55, 0x55, 0xAA, 0x0D});
  require(!protocol.next(), "partial frame emitted");
  ingest({0x0D, 0x55, 0xAA, 0x13, 0x13});
  for (const auto expected : {0x0D, 0x13}) {
    auto frame = protocol.next();
    require(frame.has_value(), "expected a complete frame");
    auto record = protocol.decode(*frame, true);
    require(record && record->data.at("checksum_ok") == true &&
                record->data.at("fields").at("value") == expected,
            "decoded record mismatch");
  }
  require(!protocol.next(), "extra frame emitted");
  ingest({0x55, 0xAA, 0x13, 0x00});
  auto bad = protocol.next();
  require(bad.has_value(), "expected a frame with a bad checksum");
  bool rejected = false;
  try {
    protocol.decode(*bad, false);
  } catch (const Error &e) {
    if (e.code != 4)
      throw;
    rejected = true;
  }
  require(rejected, "invalid checksum accepted");

  Bytes extra;
  require(!port.receive(extra, Clock::now() + std::chrono::milliseconds(25)),
          "expected serial receive timeout");
  require(!stopped, "self-test interrupted");
}
} // namespace

int self_test() {
  int failures = 0;
  auto check = [&](const char *name, void (*test)()) {
    try {
      test();
      std::cout << "PASS  " << name << std::endl;
    } catch (const std::exception &e) {
      ++failures;
      std::cerr << "FAIL  " << name << "  |  " << e.what() << std::endl;
    }
  };
  check("Byte codecs and CRC reference vectors", check_codecs);
  check("PTY TX/RX, frame parsing, checksum and timeout",
        check_serial_protocol);
  std::cout << 2 - failures << "/2 checks passed\n";
  return failures ? 1 : 0;
}
