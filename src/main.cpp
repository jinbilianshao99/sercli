#include "help.hpp"
#include "runner.hpp"
#include "self_test.hpp"
volatile sig_atomic_t stopped = 0;
static void stop(int) { stopped = 1; }
int main(int argc, char **argv) {
  if (argc == 1) {
    print_help({});
    return 0;
  }
  if (argc == 2 && std::string(argv[1]) == "--version") {
    std::cout << "sercli " << SERCLI_VERSION << '\n';
    return 0;
  }
  const std::string first = argv[1];
  const std::string last = argv[argc - 1];
  if ((argc == 2 || argc == 3) &&
      (first == "help" || last == "--help" || last == "-h")) {
    const std::string command = argc == 2 ? "" : first == "help" ? last : first;
    if (command.empty() || command == "send" || command == "listen" ||
        command == "decode" || command == "self-test" || command == "ports") {
      print_help(command);
      return 0;
    }
  }
  struct sigaction sa{};
  sa.sa_handler = stop;
  sigemptyset(&sa.sa_mask);
  sigaction(SIGINT, &sa, nullptr);
  sigaction(SIGTERM, &sa, nullptr);
  signal(SIGPIPE, SIG_IGN);
  try {
    if (first == "ports") {
      need(argc == 2 || (argc == 3 && last == "--json"),
           "usage: sercli ports [--json]");
      print_ports(argc == 3);
      return 0;
    }
    if (first == "self-test") {
      need(argc == 2, "usage: sercli self-test");
      return self_test();
    }
    return run(parse(argc, argv));
  } catch (const Error &e) {
    std::cerr << "sercli: " << e.what() << '\n';
    return e.code;
  } catch (const std::exception &e) {
    std::cerr << "sercli: " << e.what() << '\n';
    return 1;
  }
}
