#pragma once
#include "common.hpp"
#include <termios.h>
class Port {
  int fd = -1;
  termios saved{};
  bool restore = false, locked = false;
  void close_port();

public:
  explicit Port(const Json &);
  ~Port() { close_port(); }
  Port(const Port &) = delete;
  bool receive(Bytes &, Deadline);
  void send(const Bytes &);
};
