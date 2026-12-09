#include "cli.hpp"
#include <set>
Options parse(int argc, char **argv) {
  const std::set<std::string> flags = {"stdin",    "once",      "raw-hex",
                                       "read-hex", "timestamp", "no-timestamp",
                                       "json"};
  const std::set<std::string> common = {
      "device",    "baud",         "format", "flow", "profile",
      "timestamp", "no-timestamp", "json",   "log",  "log-format"};
  const std::map<std::string, std::set<std::string>> specific = {
      {"send",
       {"text", "hex", "file", "stdin", "cmd", "crc", "eol", "timeout", "until",
        "expect", "expect-hex", "read-hex"}},
      {"listen", {"read-hex"}},
      {"decode",
       {"proto", "once", "raw-hex", "from-hex-file", "from-bin-file",
        "timeout"}}};
  const std::map<std::string, std::string> aliases = {
      {"-d", "device"}, {"-b", "baud"}, {"-f", "format"}, {"-t", "text"}};
  Json cli = Json::object();
  int i = 1;
  std::string mode = "send";
  if (i < argc && argv[i][0] != '-')
    mode = argv[i++];
  need(specific.count(mode), "unknown command: " + mode);
  for (; i < argc; ++i) {
    std::string k = argv[i];
    if (aliases.count(k))
      k = aliases.at(k);
    else {
      need(k.rfind("--", 0) == 0, "expected option: " + k);
      k.erase(0, 2);
    }
    need(common.count(k) || specific.at(mode).count(k),
         "invalid option for " + mode + ": " + k);
    if (flags.count(k)) {
      cli[k == "no-timestamp" ? "timestamp" : k] = k != "no-timestamp";
      continue;
    }
    need(++i < argc, "missing value for " + k);
    std::string s = argv[i];
    if (k == "baud" || k == "timeout") {
      need(!s.empty() && s.find_first_not_of("0123456789") == std::string::npos,
           "invalid " + k);
      cli[k] = std::stoi(s);
    } else
      cli[k] = s;
  }
  Json v = {{"baud", 115200},    {"format", "8N1"},   {"flow", "none"},
            {"timeout", 1000},   {"timestamp", true}, {"json", false},
            {"read-hex", false}, {"raw-hex", false},  {"once", false},
            {"eol", "none"},     {"crc", "none"}};
  Json p = Json::object();
  if (cli.contains("profile"))
    p = config(cli.at("profile"));
  for (auto k :
       {"device", "baud", "format", "flow", "log", "timestamp", "json"})
    if (p.contains(k))
      v[k] = p[k];
  if (p.contains("default_timeout_ms"))
    v["timeout"] = p["default_timeout_ms"];
  if (cli.contains("cmd")) {
    const Json &c = p.at("commands").at(cli.at("cmd").get<std::string>());
    need(c.is_object(), "command must be an object");
    for (auto it = c.begin(); it != c.end(); ++it) {
      auto k = it.key();
      if (k == "expect_hex")
        k = "expect-hex";
      need(specific.at("send").count(k), "unknown command setting: " + k);
      v[k] = it.value();
    }
    for (auto k : {"text", "hex", "stdin", "file"})
      if (cli.contains(k)) {
        for (auto old : {"text", "hex", "stdin", "file"})
          v.erase(old);
        break;
      }
  }
  v.update(cli);
  need(number(v.at("timeout")) >= 0, "negative timeout");
  bool wait = cli.contains("timeout") || p.contains("default_timeout_ms") ||
              v.contains("expect") || v.contains("expect-hex") ||
              v.contains("until") || v.at("read-hex").get<bool>() ||
              (cli.contains("cmd") && p.at("commands")
                                          .at(cli.at("cmd").get<std::string>())
                                          .contains("timeout"));
  return {mode, v, wait};
}
