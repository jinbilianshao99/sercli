#pragma once
#include "common.hpp"
struct Options {
  std::string mode;
  Json v;
  bool wait;
};
Options parse(int, char **);
void print_ports(bool json);
