#include "decoder.hpp"
#include <bitset>
#include <cmath>
#include <cstring>
#include <iomanip>
#include <set>
#include <sstream>
static std::string order(std::string s) {
  need(s == "little" || s == "big", "invalid endian");
  return s;
}
static int integer(const Json &j, const char *k, int fallback) {
  return j.contains(k) ? number(j.at(k)) : fallback;
}
static std::string id(uint32_t v) {
  std::ostringstream s;
  s << "0x" << std::uppercase << std::hex << v;
  return s.str();
}
static uint32_t readnum(const Bytes &b, size_t offset, int width,
                        const std::string &endian) {
  need(offset <= b.size() && size_t(width) <= b.size() - offset,
       "field outside frame");
  uint32_t v = 0;
  for (int i = 0; i < width; ++i)
    v = (v << 8) | b[offset + (endian == "big" ? i : width - 1 - i)];
  return v;
}
static const std::map<std::string, int> widths = {
    {"u8", 1},  {"i8", 1},  {"u16", 2},   {"i16", 2},  {"u32", 4},
    {"i32", 4}, {"f32", 4}, {"ascii", 0}, {"bytes", 0}};
static void fields_ok(const Json &fields) {
  need(fields.is_array(), "fields must be an array");
  std::set<std::string> names;
  for (const auto &f : fields) {
    auto type = f.at("type").get<std::string>();
    need(names.insert(f.at("name").get<std::string>()).second,
         "duplicate field");
    need(widths.count(type) && number(f.at("offset")) >= 0, "invalid field");
    if (!widths.at(type))
      number(f.at("length"));
    order(f.value("endian", "little"));
    auto fmt = f.value("format", "dec");
    need(fmt == "dec" || fmt == "hex" || fmt == "bin", "invalid field format");
    for (auto k : {"bias", "scale"})
      if (f.contains(k))
        need(f[k].is_number(), "invalid scale/bias");
    if (f.contains("enum")) {
      need(f["enum"].is_object(), "invalid enum");
      for (const auto &val : f["enum"])
        need(val.is_string(), "invalid enum label");
    }
  }
}
Protocol::Protocol(Json j) : spec(std::move(j)), framing(spec.at("framing")) {
  endian = order(spec.value("endian", "little"));
  maximum = integer(framing, "max_frame_len", 4096);
  need(maximum > 0, "invalid maximum frame size");
  if (framing.contains("sync_bytes")) {
    const auto &a = framing.at("sync_bytes");
    need(a.is_array(), "sync_bytes must be array");
    for (const auto &token : a) {
      auto b = unhex(token.get<std::string>());
      need(b.size() == 1, "invalid sync byte");
      sync.push_back(b[0]);
    }
  }
  need(sync.size() <= size_t(maximum), "sync exceeds maximum");
  need(framing.contains("fixed_length") != framing.contains("length_field"),
       "choose fixed_length or length_field");
  if (framing.contains("fixed_length")) {
    fixed = number(framing.at("fixed_length"));
    need(fixed > 0 && fixed <= maximum && size_t(fixed) >= sync.size(),
         "invalid fixed length");
  } else {
    auto l = framing.at("length_field");
    len_offset = number(l.at("offset"));
    len_size = number(l.at("size"));
    addition = integer(l, "add_bytes", 0);
    len_endian = order(l.value("endian", endian));
    need(len_offset >= 0 && len_size >= 1 && len_size <= 4 &&
             len_offset <= maximum - len_size,
         "invalid length field");
  }
  check = spec.value("checksum", Json::object());
  algorithm = check.value("type", "none");
  int w = check_width(algorithm);
  need(integer(check, "size", w) == w, "checksum size mismatch");
  policy = check.value("on_fail", "warn");
  need(policy == "warn" || policy == "err" || policy == "drop",
       "invalid checksum policy");
  order(check.value("endian", endian));
  for (auto k : {"start_offset", "end_offset", "check_offset"})
    if (check.contains(k))
      number(check.at(k));
  if (spec.contains("dispatch")) {
    const auto &d = spec.at("dispatch");
    int n = number(d.at("size"));
    need(n >= 1 && n <= 4 && number(d.at("offset")) >= 0, "invalid dispatch");
    order(d.value("endian", endian));
    const auto &m = spec.at("messages");
    need(m.is_object(), "messages must be object");
    for (auto it = m.begin(); it != m.end(); ++it) {
      auto k = it.key();
      if (k != "default") {
        size_t end;
        bool is_hex = k.rfind("0x", 0) == 0 || k.rfind("0X", 0) == 0;
        auto val = std::stoull(k, &end, is_hex ? 16 : 10);
        need(end == k.size() && val <= UINT32_MAX, "invalid message key");
        k = id(val);
      }
      need(!messages.contains(k), "duplicate message key");
      messages[k] = it.value();
      fields_ok(it.value().at("fields"));
      it.value().at("name").get<std::string>();
    }
  } else
    fields_ok(spec.at("fields"));
}
void Protocol::append(const Bytes &b) {
  buffer.erase(buffer.begin(), buffer.begin() + cursor);
  cursor = 0;
  buffer.insert(buffer.end(), b.begin(), b.end());
}
std::optional<Bytes> Protocol::next() {
  while (cursor < buffer.size()) {
    auto start = buffer.begin() + cursor;
    size_t avail = buffer.size() - cursor;
    size_t prefix = std::min(avail, sync.size());
    if (!std::equal(sync.begin(), sync.begin() + prefix, start)) {
      ++cursor;
      continue;
    }
    if (avail < sync.size())
      break;
    int64_t length = fixed;
    if (!fixed) {
      if (avail < size_t(len_offset + len_size))
        break;
      length =
          int64_t(readnum(buffer, cursor + len_offset, len_size, len_endian)) +
          addition;
      if (length < len_offset + len_size || length < int64_t(sync.size()) ||
          length > maximum) {
        ++cursor;
        continue;
      }
    }
    if (avail < size_t(length))
      break;
    cursor += length;
    return Bytes(start, start + length);
  }
  return {};
}
std::optional<Record> Protocol::decode(const Bytes &b, bool raw) const {
  auto index = [&](int pos) {
    return pos < 0 ? int64_t(b.size()) + pos : int64_t(pos);
  };
  bool ok = true;
  int w = check_width(algorithm);
  if (w) {
    auto first = index(integer(check, "start_offset", 0)),
         last = index(integer(check, "end_offset", -w - 1));
    auto pos = index(integer(check, "check_offset", -w));
    need(first >= 0 && last >= first && last < int64_t(b.size()) && pos >= 0,
         "checksum outside frame");
    ok = checksum(b, first, last + 1, algorithm) ==
         readnum(b, pos, w, check.value("endian", endian));
    if (!ok && policy == "err")
      throw Error(4, "checksum mismatch: " + hex(b, true));
    if (!ok && policy == "drop")
      return {};
  }
  const Json *msg = &spec;
  Json out = Json::object();
  std::ostringstream human;
  if (spec.contains("dispatch")) {
    auto &d = spec.at("dispatch");
    auto cmd = id(readnum(b, number(d.at("offset")), number(d.at("size")),
                          d.value("endian", endian)));
    out["cmd"] = cmd;
    if (messages.contains(cmd))
      msg = &messages.at(cmd);
    else if (messages.contains("default"))
      msg = &messages.at("default");
    else
      return {};
  }
  std::string name = msg->value("name", "FRAME");
  out["msg"] = name;
  out["checksum_ok"] = ok;
  human << "FRAME  |  " << b.size() << " B  |  " << name;
  if (out.contains("cmd"))
    human << " (" << out["cmd"].get<std::string>() << ")";
  human << "  |  Checksum " << (w ? (ok ? "OK" : "FAILED") : "n/a");
  if (raw) {
    out["raw_hex"] = hex(b);
    human << "\n  HEX";
    print_hex_rows(human, b, false);
  }
  size_t label_width = 0;
  for (const auto &f : msg->at("fields"))
    label_width = std::max(label_width,
                           f.at("name").get_ref<const std::string &>().size());
  auto &values = out["fields"] = Json::object();
  for (const auto &f : msg->at("fields")) {
    std::string key = f.at("name"), type = f.at("type");
    size_t pos = number(f.at("offset"));
    int width = widths.at(type);
    Json value;
    std::string display, raw_bits;
    if (!width) {
      int n = number(f.at("length"));
      int64_t end = n < 0 ? index(n) : int64_t(pos) + n;
      need(end >= int64_t(pos) && end <= int64_t(b.size()),
           "invalid field span: " + key);
      Bytes bytes(b.begin() + pos, b.begin() + end);
      value = type == "bytes" ? hex(bytes)
                              : std::string(bytes.begin(), bytes.end());
    } else {
      auto bits = readnum(b, pos, width, f.value("endian", endian));
      int64_t integer_value = bits;
      if (type[0] == 'i' && (bits & (1u << (width * 8 - 1))))
        integer_value -= int64_t(1) << (width * 8);
      double n = integer_value;
      if (type == "f32") {
        float x;
        std::memcpy(&x, &bits, 4);
        n = x;
      }
      auto idx = std::to_string(integer_value);
      if (f.contains("enum") && f["enum"].contains(idx)) {
        value = f["enum"][idx];
        display = value.get<std::string>() + " (" + idx + ")";
      } else {
        bool scaled = f.contains("scale") || f.contains("bias");
        if (type == "f32" || scaled) {
          // An implicit +0 would turn an IEEE negative zero into positive zero.
          if (f.contains("scale"))
            n *= f.at("scale").get<double>();
          if (f.contains("bias"))
            n += f.at("bias").get<double>();
          value = n;
          // JSON has no non-finite numbers; retain null on the wire but
          // distinguish the three common sensor markers in the terminal.
          if (!std::isfinite(n))
            display = std::isnan(n) ? "NaN" : (n < 0 ? "-Inf" : "+Inf");
        } else {
          value = integer_value;
        }
        if (type != "f32") {
          auto fmt = f.value("format", "dec");
          auto &pattern = scaled ? raw_bits : display;
          if (fmt == "hex")
            pattern = id(bits);
          if (fmt == "bin")
            pattern =
                "0b" + std::bitset<32>(bits).to_string().substr(32 - width * 8);
        }
      }
    }
    values[key] = value;
    if (type == "ascii") {
      display = '"';
      for (unsigned char c : value.get_ref<const std::string &>())
        display += display_byte(c);
      display += '"';
    }
    if (display.empty())
      display = value.is_string() ? value.get<std::string>() : value.dump();
    human << "\n  " << key << std::string(label_width - key.size(), ' ') << "  "
          << display;
    if (f.contains("unit"))
      human << " " << f.at("unit").get<std::string>();
    if (!raw_bits.empty())
      human << " (raw: " << raw_bits << ")";
  }
  return Record{out, human.str()};
}
