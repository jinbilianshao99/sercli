#include "codec.hpp"
#include <cctype>
#include <iomanip>
static int nibble(char c) {
  if (c >= '0' && c <= '9')
    return c - '0';
  if (c >= 'A' && c <= 'F')
    return c - 'A' + 10;
  if (c >= 'a' && c <= 'f')
    return c - 'a' + 10;
  throw Error(1, "invalid hexadecimal digit");
}
Bytes unhex(const std::string &s) {
  Bytes out;
  int high = -1;
  for (unsigned char c : s) {
    if (std::isspace(c))
      continue;
    int n = nibble(c);
    if (high < 0)
      high = n;
    else {
      out.push_back(high * 16 + n);
      high = -1;
    }
  }
  need(high < 0, "incomplete hex byte");
  return out;
}
Bytes escaped(const std::string &s) {
  Bytes out;
  for (size_t i = 0; i < s.size(); ++i) {
    if (s[i] != '\\') {
      out.push_back(s[i]);
      continue;
    }
    need(++i < s.size(), "unfinished escape");
    switch (s[i]) {
    case 'n':
      out.push_back(10);
      break;
    case 'r':
      out.push_back(13);
      break;
    case 't':
      out.push_back(9);
      break;
    case '"':
    case '\\':
      out.push_back(s[i]);
      break;
    case 'x':
      need(s.size() - i > 2, "short hex escape");
      out.push_back(nibble(s[i + 1]) * 16 + nibble(s[i + 2]));
      i += 2;
      break;
    default:
      throw Error(1, "unknown escape");
    }
  }
  return out;
}
std::string hex(const Bytes &b, bool spaces) {
  static constexpr char digits[] = "0123456789ABCDEF";
  std::string s;
  for (auto v : b) {
    if (spaces && !s.empty())
      s += ' ';
    s += digits[v >> 4];
    s += digits[v & 15];
  }
  return s;
}
int check_width(const std::string &t) {
  if (t == "none")
    return 0;
  if (t == "crc16-modbus")
    return 2;
  need(t == "crc8" || t == "sum8" || t == "xor", "unknown checksum: " + t);
  return 1;
}
unsigned checksum(const Bytes &b, size_t begin, size_t end,
                  const std::string &t) {
  need(begin <= end && end <= b.size(), "invalid checksum range");
  unsigned v = t == "crc16-modbus" ? 65535 : 0;
  for (size_t i = begin; i < end; ++i) {
    if (t == "sum8")
      v = (v + b[i]) & 255;
    else {
      v ^= b[i];
      if (t == "crc8")
        for (int k = 0; k < 8; ++k)
          v = ((v << 1) ^ ((v & 128) ? 7 : 0)) & 255;
      if (t == "crc16-modbus")
        for (int k = 0; k < 8; ++k)
          v = (v >> 1) ^ ((v & 1) ? 0xa001 : 0);
    }
  }
  return v;
}

void print_hex_rows(std::ostream &out, const Bytes &bytes, bool ascii) {
  constexpr size_t row_width = 16;
  for (size_t offset = 0; offset < bytes.size(); offset += row_width) {
    auto count = std::min(row_width, bytes.size() - offset);
    Bytes row(bytes.begin() + offset, bytes.begin() + offset + count);
    out << "\n  " << std::hex << std::uppercase << std::setw(8)
        << std::setfill('0') << offset << std::dec << std::setfill(' ') << "  ";
    const auto columns = hex(row, true);
    out << columns;
    if (ascii) {
      out << std::string(row_width * 3 - 1 - columns.size(), ' ') << "  |";
      for (auto c : row)
        out << (c >= 32 && c < 127 ? char(c) : '.');
      out << '|';
    }
  }
}

std::string display_byte(uint8_t byte) {
  switch (byte) {
  case '\r':
    return "\\r";
  case '\n':
    return "\\n";
  case '\t':
    return "\\t";
  case '\\':
    return "\\\\";
  case '"':
    return "\\\"";
  default:
    return byte >= 32 && byte < 127 ? std::string(1, char(byte))
                                    : "\\x" + hex(Bytes{byte});
  }
}
