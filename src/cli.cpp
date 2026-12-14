#include "cli.hpp"
#include <cerrno>
#include <cstring>
#include <dirent.h>
#include <map>
#include <memory>
#include <set>
#include <sys/stat.h>

namespace {
const std::map<std::string, std::string> aliases = {
    {"-d", "device"}, {"-b", "baud"}, {"-f", "format"}, {"-t", "text"}};

bool serial_name(const std::string &name) {
  for (const char *prefix : {"ttyUSB", "ttyACM", "ttyS", "ttyAMA", "ttyTHS",
                             "ttyO", "ttyPS", "ttyGS", "ttymxc", "ttyLP",
                             "ttySTM", "rfcomm"}) {
    const auto n = std::strlen(prefix);
    if (name.size() > n && name.compare(0, n, prefix) == 0 &&
        name.find_first_not_of("0123456789", n) == std::string::npos)
      return true;
  }
  return false;
}

std::string device_path(const std::string &arg) {
  if (serial_name(arg))
    return "/dev/" + arg;
  need(!arg.empty() && arg.front() == '/',
       "use a device path or a name like ttyUSB0; see sercli ports");
  return arg;
}

// Only explicit subcommands accept positional shortcuts. Never infer a port
// from the machine's current device list or interpret a bare payload as Hex.
void positionals(const std::string &mode, Json &cli, int &i, int argc,
                 char **argv) {
  auto next = [&] { return i < argc && argv[i][0] != '-'; };
  if (!next())
    return;
  if (mode == "decode") {
    cli["proto"] = argv[i++];
    if (next()) {
      std::string path = argv[i++];
      const auto dot = path.rfind('.');
      const auto suffix = dot == std::string::npos ? "" : path.substr(dot);
      need(suffix == ".hex" || suffix == ".bin",
           "use a .hex or .bin capture, or specify --from-hex-file / --from-bin-file");
      cli[suffix == ".hex" ? "from-hex-file" : "from-bin-file"] = path;
    }
  } else {
    cli["device"] = device_path(argv[i++]);
    if (mode == "send" && next())
      cli["text"] = argv[i++];
  }
}

int decimal(const std::string &s, const std::string &name) {
  int n = 0;
  need(!s.empty(), "missing value for --" + name);
  for (auto c : s) {
    need('0' <= c && c <= '9', "invalid --" + name + ": expected digits");
    int digit = c - '0';
    need(n <= (INT32_MAX - digit) / 10, "--" + name + " exceeds 2147483647");
    n = n * 10 + digit;
  }
  return n;
}

bool looks_like_option(const std::string &s) {
  return s.rfind("--", 0) == 0 || s == "-h" ||
         aliases.count(s.substr(0, s.find('=')));
}
} // namespace

void print_ports(bool json) {
  // stat metadata only: opening a real serial device could toggle modem lines.
  struct Close {
    void operator()(DIR *dir) const { closedir(dir); }
  };
  std::unique_ptr<DIR, Close> dir(opendir("/dev"));
  if (!dir)
    throw Error(2, "cannot list /dev");
  std::set<std::string> paths;
  for (;;) {
    errno = 0;
    const auto *entry = readdir(dir.get());
    if (!entry) {
      if (errno)
        throw Error(2, "error listing /dev");
      break;
    }
    if (!serial_name(entry->d_name))
      continue;
    struct stat st{};
    if (fstatat(dirfd(dir.get()), entry->d_name, &st, 0) == 0 &&
        S_ISCHR(st.st_mode))
      paths.insert(std::string("/dev/") + entry->d_name);
  }

  if (!json && paths.empty())
    std::cout << "No common serial devices found in /dev. Check the adapter or "
                 "use -d PATH.\n";
  for (const auto &path : paths)
    std::cout << (json ? Json{{"device", path}}.dump() : path) << '\n';
  if (!std::cout.flush())
    throw Error(2, "stdout write failed");
}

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
  Json cli = Json::object();
  int i = 1;
  std::string mode = "send";
  if (i < argc && argv[i][0] != '-') {
    mode = argv[i++];
    need(specific.count(mode), "unknown command: " + mode + "; see sercli help");
    positionals(mode, cli, i, argc, argv);
  }
  for (; i < argc; ++i) {
    const std::string arg = argv[i];
    const auto eq = arg.find('=');
    auto k = arg.substr(0, eq);
    if (aliases.count(k))
      k = aliases.at(k);
    else {
      need(k.rfind("--", 0) == 0, "expected option: " + k);
      k.erase(0, 2);
    }
    need(common.count(k) || specific.at(mode).count(k),
         "invalid option for " + mode + ": " + k);
    if (flags.count(k)) {
      need(eq == std::string::npos, "--" + k + " takes no value");
      cli[k == "no-timestamp" ? "timestamp" : k] = k != "no-timestamp";
      continue;
    }
    std::string s;
    if (eq != std::string::npos) {
      s = arg.substr(eq + 1);
    } else {
      need(++i < argc && !looks_like_option(argv[i]),
           "missing value for --" + k + "; for option-like values use --" +
               k + "=VALUE");
      s = argv[i];
    }
    if (k == "expect" || k == "expect-hex") {
      if (!cli.contains(k))
        cli[k] = s;
      else {
        if (!cli[k].is_array())
          cli[k] = Json::array({cli[k]});
        cli[k].push_back(s);
      }
      continue;
    }
    if (k == "device" || k == "proto" || k == "from-hex-file" ||
        k == "from-bin-file" || k == "text" || k == "hex" || k == "file" ||
        k == "cmd" || k == "profile")
      need(!cli.contains(k), "specify --" + k + " only once");
    if (k == "baud" || k == "timeout")
      cli[k] = decimal(s, k);
    else
      cli[k] = s;
  }
  if (mode == "decode") {
    need(cli.contains("proto"), "decode requires --proto PATH or a protocol file");
    need(!(cli.contains("from-hex-file") && cli.contains("from-bin-file")),
         "choose one replay file");
    need(!cli.contains("device") ||
             !(cli.contains("from-hex-file") || cli.contains("from-bin-file")),
         "choose --device or an offline capture, not both");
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
  bool command_timeout = false;
  if (cli.contains("cmd")) {
    need(cli.contains("profile"), "--cmd requires --profile PATH");
    const auto name = cli.at("cmd").get<std::string>();
    need(p.contains("commands") && p.at("commands").is_object() &&
             p.at("commands").contains(name),
         "unknown command in profile: " + name);
    const Json &c = p.at("commands").at(name);
    need(c.is_object(), "command must be an object");
    command_timeout = c.contains("timeout");
    need(!(c.contains("expect_hex") && c.contains("expect-hex")),
         "use only one of expect_hex and expect-hex");
    for (auto it = c.begin(); it != c.end(); ++it) {
      auto k = it.key();
      if (k == "expect_hex")
        k = "expect-hex";
      need(k != "cmd" && specific.at("send").count(k),
           "unknown command setting: " + k);
      if (k == "stdin") {
        need(it->is_boolean(), "profile stdin must be true or false");
        if (!it->get<bool>())
          continue;
      }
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
  if (mode == "send") {
    const auto &eol = v.at("eol");
    need(eol == "none" || eol == "lf" || eol == "cr" || eol == "crlf",
         "use none, lf, cr or crlf for --eol");
  }
  if (mode == "listen" || v.contains("stdin"))
    need(v.contains("device"), "choose a device; see sercli ports");
  need(number(v.at("timeout")) >= 0, "negative timeout");
  bool wait = cli.contains("timeout") || p.contains("default_timeout_ms") ||
              v.contains("expect") || v.contains("expect-hex") ||
              v.contains("until") || v.at("read-hex").get<bool>() ||
              command_timeout;
  return {mode, v, wait};
}
