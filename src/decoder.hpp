#pragma once
#include "codec.hpp"
struct Record {
  Json data;
  std::string human;
};
class Protocol {
  Json spec, framing, check, messages = Json::object();
  Bytes sync, buffer;
  size_t cursor = 0;
  int maximum, fixed = 0, len_offset = 0, len_size = 0, addition = 0;
  std::string endian, len_endian, algorithm, policy;

public:
  explicit Protocol(Json);
  void append(const Bytes &);
  std::optional<Bytes> next();
  std::optional<Record> decode(const Bytes &, bool raw) const;
};
