#include "self_test.hpp"
#include "cli.hpp"
#include "decoder.hpp"
#include "runner.hpp"
#include "serial_port.hpp"
#include <cstdlib>
#include <fcntl.h>
#include <future>
#include <poll.h>
#include <sstream>
#include <unistd.h>

namespace {
constexpr auto io_timeout = std::chrono::seconds(1);

class PseudoTerminal {
  int master = posix_openpt(O_RDWR | O_NOCTTY | O_CLOEXEC);
  int slave = -1;

public:
  PseudoTerminal() = default;
  PseudoTerminal(const PseudoTerminal &) = delete;
  ~PseudoTerminal() {
    if (slave >= 0)
      close(slave);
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

  std::string keep_slave_open() {
    auto path = device();
    slave = open(path.c_str(), O_RDWR | O_NOCTTY | O_CLOEXEC);
    if (slave < 0)
      throw Error(2, "cannot keep pseudo-terminal slave open");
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

class TemporaryFile {
  std::string path;

public:
  explicit TemporaryFile(const std::string &contents) {
    const char *tmpdir = std::getenv("TMPDIR");
    path = std::string(tmpdir && *tmpdir ? tmpdir : "/tmp") +
           "/sercli-self-test-XXXXXX";
    const int fd = mkstemp(path.data());
    require(fd >= 0, "cannot create temporary file");
    const auto written = write(fd, contents.data(), contents.size());
    const int closed = close(fd);
    if (written != ssize_t(contents.size()) || closed != 0) {
      unlink(path.c_str());
      throw Error(2, "cannot write temporary file");
    }
  }
  TemporaryFile(const TemporaryFile &) = delete;
  ~TemporaryFile() { unlink(path.c_str()); }
  const std::string &name() const { return path; }

  std::string read_all() const {
    std::ifstream in(path, std::ios::binary);
    require(in.good(), "cannot open self-test output file");
    std::ostringstream output;
    output << in.rdbuf();
    return output.str();
  }
};

Options parse_command(std::vector<std::string> args) {
  std::vector<char *> argv;
  for (auto &arg : args)
    argv.push_back(arg.data());
  return parse(static_cast<int>(argv.size()), argv.data());
}

struct CommandResult {
  int code;
  std::string output;
};

CommandResult execute(std::vector<std::string> args) {
  std::ostringstream output;
  struct RestoreOutput {
    std::streambuf *previous;
    ~RestoreOutput() { std::cout.rdbuf(previous); }
  } restore{std::cout.rdbuf(output.rdbuf())};
  int code;
  try {
    code = run(parse_command(std::move(args)));
  } catch (const Error &error) {
    code = error.code;
  }
  return {code, output.str()};
}

std::vector<Json> json_lines(const std::string &output) {
  std::istringstream input(output);
  std::vector<Json> records;
  std::string line;
  while (std::getline(input, line))
    records.push_back(Json::parse(line));
  return records;
}

void check_profile() {
  const TemporaryFile profile(R"({
    "baud":9600,"default_timeout_ms":500,
    "commands":{"ping":{"text":"PING","crc":"sum8","expect_hex":"AA 55"}}
  })");
  const auto options =
      parse_command({"sercli", "send", "--profile", profile.name(), "--cmd",
                     "ping", "-b", "19200", "--hex", "01 02"});
  const auto &settings = options.v;
  require(options.mode == "send" && options.wait, "named command mode or wait");
  require(settings.at("timeout") == 500, "profile timeout was not inherited");
  require(settings.at("baud") == 19200, "CLI baud did not override profile");
  require(!settings.contains("text") && settings.at("hex") == "01 02",
          "CLI payload did not replace named payload");
  require(settings.at("crc") == "sum8" && settings.at("expect-hex") == "AA 55",
          "named command settings were not inherited");
}
void check_send_reply() {
  PseudoTerminal terminal;
  const auto device = terminal.keep_slave_open();
  auto peer = std::async(std::launch::async, [&] {
    const auto request = unhex("01 03 00 00 00 02 C4 0B");
    require(terminal.read_bytes(request.size()) == request,
            "wrong request or CRC");
    terminal.write_bytes({'O', 'K', 13, 10, 'x'});
  });
  const auto result = execute(
      {"sercli", "send", "-d", device, "--hex", "01 03 00 00 00 02", "--crc",
       "crc16-modbus", "--expect", "OK", "--expect-hex", "4F 4B", "--until",
       "hex:0D0A", "--timeout", "500", "--json", "--no-timestamp"});
  peer.get();
  require(result.code == 0, "send with expected reply should exit 0");
  const auto records = json_lines(result.output);
  require(records.size() == 2 && records[0].at("event") == "TX" &&
              records[1].at("event") == "RX" &&
              records[1].at("raw_hex") == "4F4B0D0A",
          "TX/RX JSON or delimiter mismatch");
}

void check_send_failures() {
  PseudoTerminal terminal;
  const auto device = terminal.keep_slave_open();
  auto result = execute(
      {"sercli", "send", "-d", device, "-t", "Q", "--timeout", "30", "--json"});
  require(result.code == 3, "send without a reply should exit 3");
  require(terminal.read_bytes(1) == Bytes{'Q'}, "timeout request mismatch");

  auto peer = std::async(std::launch::async, [&] {
    require(terminal.read_bytes(1) == Bytes{'Q'}, "assertion request mismatch");
    terminal.write_bytes({'N', 'O'});
  });
  result = execute({"sercli", "send", "-d", device, "-t", "Q", "--expect", "OK",
                    "--timeout", "300", "--json"});
  peer.get();
  require(result.code == 4, "unmatched reply should exit 4");
}

constexpr auto replay_protocol = R"({
  "framing":{"sync_bytes":["A5"],
             "length_field":{"offset":1,"size":1,"add_bytes":2},
             "max_frame_len":16},
  "endian":"big",
  "checksum":{"type":"sum8","start_offset":2,"on_fail":"warn"},
  "dispatch":{"offset":2,"size":1},
  "messages":{"0x81":{"name":"MEASUREMENT","fields":[
    {"name":"reading","type":"i16","offset":3,"scale":0.5,"bias":1},
    {"name":"status","type":"u8","offset":5,"enum":{"2":"READY"}}
  ]}}
})";

void check_replay() {
  const TemporaryFile proto(replay_protocol);
  const TemporaryFile text("00 A5 FF\n A5 05 81 FF FC 02 7E");
  const auto frame = unhex("A5 05 81 FF FC 02 7E");
  const TemporaryFile binary(std::string(frame.begin(), frame.end()));
  for (const auto &input : {std::make_pair("--from-hex-file", text.name()),
                            std::make_pair("--from-bin-file", binary.name())}) {
    const auto result = execute({"sercli", "decode", "--proto", proto.name(),
                                 input.first, input.second, "--once", "--json",
                                 "--raw-hex", "--no-timestamp"});
    require(result.code == 0, "valid replay should exit 0");
    const auto records = json_lines(result.output);
    require(records.size() == 1, "expected one replay record");
    const auto &record = records.front();
    require(record.at("cmd") == "0x81" && record.at("checksum_ok") == true &&
                record.at("raw_hex") == hex(frame) &&
                record.at("fields").at("reading") == -1.0 &&
                record.at("fields").at("status") == "READY",
            "decoded command, fields or checksum mismatch");
  }
}

void check_checksum_policies() {
  const TemporaryFile capture("A5 05 81 FF FC 02 00");
  for (const auto *policy : {"warn", "drop", "err"}) {
    auto spec = Json::parse(replay_protocol);
    spec["checksum"]["on_fail"] = policy;
    const TemporaryFile proto(spec.dump());
    const auto result =
        execute({"sercli", "decode", "--proto", proto.name(), "--from-hex-file",
                 capture.name(), "--once", "--json"});
    const std::string strategy(policy);
    require(result.code == (strategy == "err" ? 4 : 3),
            "invalid checksum produced the wrong exit code");
    const auto records = json_lines(result.output);
    if (strategy == "warn") {
      require(records.size() == 1 && records.front().at("checksum_ok") == false,
              "warn should output the failed frame");
    } else {
      require(records.empty(), "drop or err should suppress the failed frame");
    }
  }
}

void check_logs() {
  const TemporaryFile proto(replay_protocol);
  const TemporaryFile capture("A5 05 81 FF FC 02 7E");
  const TemporaryFile json_log("");
  const TemporaryFile text_log("");
  std::vector<std::string> args = {
      "sercli",       "decode", "--proto",   proto.name(),    "--from-hex-file",
      capture.name(), "--once", "--raw-hex", "--no-timestamp"};

  auto json_args = args;
  json_args.insert(json_args.end(), {"--json", "--log", json_log.name()});
  auto result = execute(json_args);
  require(result.code == 0 && json_lines(result.output).size() == 1,
          "JSON log run failed");
  auto again = execute(json_args);
  require(again.code == 0 &&
              json_log.read_all() == result.output + again.output,
          "JSON Lines log did not append both records");

  args.insert(args.end(), {"--log", text_log.name(), "--log-format", "text"});
  result = execute(args);
  require(result.code == 0 &&
              result.output.find("Checksum OK") != std::string::npos &&
              result.output.find("00000000  A5 05") != std::string::npos &&
              text_log.read_all() == result.output,
          "text log or terminal layout mismatch");
}

void check_invalid_input() {
  const TemporaryFile proto(replay_protocol);
  const TemporaryFile incomplete_frame("A5 05 81");
  const TemporaryFile malformed_hex("A5 0");
  const TemporaryFile malformed_proto("{bad json");
  auto replay = [&](const TemporaryFile &config, const TemporaryFile &capture) {
    return execute({"sercli", "decode", "--proto", config.name(),
                    "--from-hex-file", capture.name(), "--once", "--json"});
  };
  require(replay(proto, incomplete_frame).code == 3,
          "partial frame should exit 3");
  require(replay(proto, malformed_hex).code == 1,
          "malformed hex should exit 1");
  // JSON parse errors are mapped to 1 at the executable entry point.
  bool rejected = false;
  try {
    replay(malformed_proto, incomplete_frame);
  } catch (const Json::parse_error &) {
    rejected = true;
  }
  require(rejected, "malformed protocol JSON was accepted");
  require(execute({"sercli", "send", "-t", "x", "--hex", "00"}).code == 1,
          "conflicting payloads should exit 1");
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
  const std::pair<const char *, void (*)()> tests[] = {
      {"Byte codecs and CRC reference vectors", check_codecs},
      {"PTY TX/RX, frame parsing, checksum and timeout", check_serial_protocol},
      {"Profile defaults, named command and CLI overrides", check_profile},
      {"Send: Modbus request, reply assertions and delimiter",
       check_send_reply},
      {"Send: no response and unmatched response", check_send_failures},
      {"Replay: Hex and binary, variable length and field decoding",
       check_replay},
      {"Replay: warn, drop and error checksum policies",
       check_checksum_policies},
      {"Output: JSON Lines append and text log layout", check_logs},
      {"Input: malformed files, incomplete frames and conflicting flags",
       check_invalid_input}};
  for (const auto &[name, test] : tests)
    check(name, test);
  const auto total = sizeof(tests) / sizeof(tests[0]);
  std::cout << total - failures << '/' << total << " checks passed\n";
  return failures ? 1 : 0;
}
