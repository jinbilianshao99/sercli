#pragma once
#include "common.hpp"
Bytes unhex(const std::string &);
Bytes escaped(const std::string &);
std::string hex(const Bytes &, bool spaces = false);
unsigned checksum(const Bytes &, size_t begin, size_t end, const std::string &);
int check_width(const std::string &);
void print_hex_rows(std::ostream &, const Bytes &, bool ascii);
std::string display_byte(uint8_t);
