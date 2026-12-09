#pragma once
#include "json.hpp"
#include <algorithm>
#include <chrono>
#include <csignal>
#include <cstdint>
#include <fstream>
#include <iostream>
#include <limits>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>
using Json = nlohmann::ordered_json;
using Bytes = std::vector<uint8_t>;
using Clock = std::chrono::steady_clock;
using Deadline = std::optional<Clock::time_point>;
extern volatile sig_atomic_t stopped;
struct Error : std::runtime_error {
  int code;
  Error(int c, const std::string &text) : std::runtime_error(text), code(c) {}
};
inline void need(bool ok, const std::string &why) {
  if (!ok)
    throw Error(1, why);
}
inline int number(const Json &j) {
  need(j.is_number_integer() && j >= INT32_MIN && j <= INT32_MAX,
       "expected 32-bit integer");
  return j.get<int>();
}
inline Json config(const std::string &path) {
  std::ifstream in(path);
  need(in.good(), "cannot open configuration: " + path);
  auto j = Json::parse(in);
  need(j.is_object(), "expected object: " + path);
  return j;
}
