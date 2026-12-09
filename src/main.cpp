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
  if (argc == 2 || argc == 3) {
    std::string flag = argv[argc - 1];
    std::string command = argc == 3 ? argv[1] : "";
    if ((flag == "--help" || flag == "-h") &&
        (command.empty() || command == "send" || command == "listen" ||
         command == "decode" || command == "self-test")) {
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
    if (std::string(argv[1]) == "self-test") {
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
