#include "runner.hpp"
#include "decoder.hpp"
#include "serial_port.hpp"
#include <ctime>
#include <iomanip>
#include <sstream>
class Output {
  bool json, timestamp;
  bool text_log;
  std::ofstream log;
  static std::string stamp() {
    auto now = std::chrono::system_clock::now();
    auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                  now.time_since_epoch())
                  .count();
    time_t sec = ms / 1000;
    tm local{};
    localtime_r(&sec, &local);
    std::ostringstream s;
    s << std::put_time(&local, "%Y-%m-%dT%H:%M:%S") << '.' << std::setfill('0')
      << std::setw(3) << ms % 1000;
    return s.str();
  }

public:
  explicit Output(const Json &v)
      : json(v.at("json")), timestamp(v.at("timestamp")) {
    auto format = v.value("log-format", "json");
    need(format == "json" || format == "text",
         "use json or text for --log-format");
    need(!v.contains("log-format") || v.contains("log"),
         "--log-format requires --log");
    text_log = format == "text";
    if (v.contains("log")) {
      log.open(v.at("log").get<std::string>(), std::ios::app);
      if (!log)
        throw Error(2, "cannot open log");
    }
  }
  bool logging() const { return log.is_open(); }
  void emit(Record r, bool visible = true) {
    if (timestamp) {
      auto s = stamp();
      r.data["ts"] = s;
      s[10] = ' ';
      r.human = "[" + s + "] " + r.human;
    }
    auto line = r.data.dump(-1, ' ', false, Json::error_handler_t::replace);
    if (visible) {
      std::cout << (json ? line : r.human) << std::endl;
      if (!std::cout)
        throw Error(2, "stdout write failed");
    }
    if (logging()) {
      log << (text_log ? r.human : line) << std::endl;
      if (!log)
        throw Error(2, "log write failed");
    }
  }
  void bytes(const std::string &event, const Bytes &b, bool showhex, bool ascii,
             bool visible = true) {
    std::ostringstream human;
    human << event << "  |  " << b.size() << " B  |  "
          << (ascii     ? "HEX / ASCII"
              : showhex ? "HEX"
                        : "TEXT");
    if (showhex) {
      print_hex_rows(human, b, ascii);
    } else {
      std::string row;
      for (auto byte : b) {
        auto token = display_byte(byte);
        if (row.size() + token.size() > 72) {
          human << "\n  \"" << row << '"';
          row.clear();
        }
        row += token;
      }
      if (!row.empty())
        human << "\n  \"" << row << '"';
    }
    emit({{{"event", event}, {"raw_hex", hex(b)}}, human.str()}, visible);
  }
};
static std::ifstream file(const std::string &path) {
  std::ifstream f(path, std::ios::binary);
  if (!f)
    throw Error(2, "cannot open " + path);
  return f;
}
static Bytes load(std::istream &in) {
  Bytes bytes;
  char block[4096];
  while (!stopped && in.read(block, sizeof block).gcount() > 0)
    bytes.insert(bytes.end(), block, block + in.gcount());
  if (in.bad())
    throw Error(2, "payload read failed");
  return bytes;
}
static int send(const Options &o, Output &out) {
  const auto &v = o.v;
  Bytes tx;
  int sources = 0;
  for (auto k : {"hex", "text", "stdin", "file"})
    sources += v.contains(k);
  need(sources == 1, "choose exactly one payload source");
  if (v.contains("hex"))
    tx = unhex(v.at("hex"));
  if (v.contains("text"))
    tx = escaped(v.at("text"));
  if (v.contains("file")) {
    auto f = file(v.at("file"));
    tx = load(f);
  }
  if (v.contains("stdin"))
    tx = load(std::cin);
  const std::map<std::string, std::string> endings = {
      {"none", ""}, {"cr", "\r"}, {"lf", "\n"}, {"crlf", "\r\n"}};
  auto e = endings.at(v.at("eol").get<std::string>());
  tx.insert(tx.end(), e.begin(), e.end());
  std::string alg = v.at("crc");
  int w = check_width(alg);
  if (w) {
    auto c = checksum(tx, 0, tx.size(), alg);
    tx.push_back(c & 255);
    if (w == 2)
      tx.push_back(c >> 8);
  }
  Bytes until;
  std::vector<Bytes> expects;
  if (v.contains("until")) {
    std::string s = v.at("until");
    until = s.rfind("hex:", 0) == 0 ? unhex(s.substr(4)) : escaped(s);
    need(!until.empty(), "empty delimiter");
  }
  if (v.contains("expect"))
    expects.push_back(escaped(v.at("expect")));
  if (v.contains("expect-hex"))
    expects.push_back(unhex(v.at("expect-hex")));
  int ms = number(v.at("timeout"));
  need(ms || (expects.empty() && until.empty()),
       "assertions and delimiter require positive timeout");
  Port port(v);
  port.send(tx);
  out.bytes("TX", tx, true, false);
  if (!o.wait || !ms || stopped)
    return 0;
  auto end = Clock::now() + std::chrono::milliseconds(ms);
  Bytes rx, chunk;
  bool terminated = false;
  auto matched = [&]() {
    return std::all_of(
        expects.begin(), expects.end(), [&](const Bytes &needle) {
          return needle.empty() ||
                 std::search(rx.begin(), rx.end(), needle.begin(),
                             needle.end()) != rx.end();
        });
  };
  while (port.receive(chunk, end)) {
    size_t old = rx.size();
    rx.insert(rx.end(), chunk.begin(), chunk.end());
    if (!until.empty()) {
      auto start =
          rx.begin() + (old >= until.size() ? old - until.size() + 1 : 0);
      auto it = std::search(start, rx.end(), until.begin(), until.end());
      if (it != rx.end()) {
        rx.erase(it + until.size(), rx.end());
        terminated = true;
        break;
      }
    } else if (!expects.empty() && matched())
      break;
  }
  if (!rx.empty())
    out.bytes("RX", rx, v.at("read-hex"), false);
  if (stopped)
    return 0;
  if (rx.empty())
    return 3;
  if (!matched())
    return 4;
  return until.empty() || terminated ? 0 : 3;
}
static int decode(const Options &o, Output &out) {
  const auto &v = o.v;
  Protocol proto(config(v.at("proto")));
  bool once = v.at("once"), raw = v.at("raw-hex"), got = false;
  int ms = number(v.at("timeout"));
  bool offline = v.contains("from-hex-file") || v.contains("from-bin-file");
  auto end = Clock::now() + std::chrono::milliseconds(ms);
  auto consume = [&](const Bytes &bytes) {
    proto.append(bytes);
    while (!stopped) {
      auto frame = proto.next();
      if (!frame)
        break;
      auto r = proto.decode(*frame, raw);
      if (!r)
        continue;
      bool valid = r->data.at("checksum_ok");
      if (!raw && out.logging()) {
        out.bytes("FRAME", *frame, true, false, false);
      }
      out.emit(*r);
      if (valid) {
        got = true;
        end = Clock::now() + std::chrono::milliseconds(ms);
        if (once)
          return true;
      }
    }
    return false;
  };
  if (offline) {
    bool txt = v.contains("from-hex-file");
    need(!(txt && v.contains("from-bin-file")), "choose one replay file");
    auto f = file(v.at(txt ? "from-hex-file" : "from-bin-file"));
    char buf[4096];
    std::string digits;
    while (!stopped && f.read(buf, sizeof buf).gcount() > 0) {
      Bytes chunk;
      if (txt) {
        for (int i = 0; i < f.gcount(); ++i)
          if (!std::isspace(static_cast<unsigned char>(buf[i])))
            digits += buf[i];
        size_t n = digits.size() / 2 * 2;
        chunk = unhex(digits.substr(0, n));
        digits.erase(0, n);
      } else
        chunk.assign(buf, buf + f.gcount());
      if (consume(chunk))
        return 0;
    }
    if (f.bad())
      throw Error(2, "capture read failed");
    need(digits.empty(), "incomplete hex byte at EOF");
    return !stopped && once && !got ? 3 : 0;
  }
  Port port(v);
  Bytes chunk;
  end = Clock::now() + std::chrono::milliseconds(ms);
  while (!stopped) {
    Deadline deadline = (once || o.wait) ? Deadline(end) : Deadline{};
    if (!port.receive(chunk, deadline))
      return stopped ? 0 : 3;
    if (consume(chunk))
      break;
  }
  return 0;
}
int run(const Options &o) {
  Output out(o.v);
  if (o.mode == "send")
    return send(o, out);
  if (o.mode == "decode")
    return decode(o, out);
  Port port(o.v);
  Bytes b;
  while (port.receive(b, {}))
    out.bytes("RX", b, true, !o.v.at("read-hex").get<bool>());
  return 0;
}
