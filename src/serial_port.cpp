#include "serial_port.hpp"
#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <poll.h>
#include <sys/ioctl.h>
#include <unistd.h>
static void ioerror(const char *msg) {
  throw Error(2, std::string(msg) + ": " + strerror(errno));
}
static speed_t speed(int b) {
  switch (b) {
#ifdef B50
  case 50:
    return B50;
#endif
#ifdef B75
  case 75:
    return B75;
#endif
#ifdef B110
  case 110:
    return B110;
#endif
#ifdef B134
  case 134:
    return B134;
#endif
#ifdef B150
  case 150:
    return B150;
#endif
#ifdef B200
  case 200:
    return B200;
#endif
#ifdef B300
  case 300:
    return B300;
#endif
#ifdef B600
  case 600:
    return B600;
#endif
#ifdef B1200
  case 1200:
    return B1200;
#endif
#ifdef B1800
  case 1800:
    return B1800;
#endif
#ifdef B2400
  case 2400:
    return B2400;
#endif
#ifdef B4800
  case 4800:
    return B4800;
#endif
#ifdef B9600
  case 9600:
    return B9600;
#endif
#ifdef B19200
  case 19200:
    return B19200;
#endif
#ifdef B38400
  case 38400:
    return B38400;
#endif
#ifdef B57600
  case 57600:
    return B57600;
#endif
#ifdef B115200
  case 115200:
    return B115200;
#endif
#ifdef B230400
  case 230400:
    return B230400;
#endif
#ifdef B460800
  case 460800:
    return B460800;
#endif
#ifdef B500000
  case 500000:
    return B500000;
#endif
#ifdef B576000
  case 576000:
    return B576000;
#endif
#ifdef B921600
  case 921600:
    return B921600;
#endif
#ifdef B1000000
  case 1000000:
    return B1000000;
#endif
#ifdef B1152000
  case 1152000:
    return B1152000;
#endif
#ifdef B1500000
  case 1500000:
    return B1500000;
#endif
#ifdef B2000000
  case 2000000:
    return B2000000;
#endif
#ifdef B2500000
  case 2500000:
    return B2500000;
#endif
#ifdef B3000000
  case 3000000:
    return B3000000;
#endif
#ifdef B3500000
  case 3500000:
    return B3500000;
#endif
#ifdef B4000000
  case 4000000:
    return B4000000;
#endif
  default:
    throw Error(1, "unsupported baud rate");
  }
}
Port::Port(const Json &v) {
  need(v.contains("device"),
       "specify a serial device with -d PATH or --profile; see sercli ports");
  auto rate = speed(number(v.at("baud")));
  std::string fmt = v.at("format"), flow = v.at("flow"), path = v.at("device");
  need(!path.empty() && path.find('\0') == std::string::npos,
       "invalid serial device path");
  need(fmt.size() == 3 && fmt[0] >= '5' && fmt[0] <= '8' &&
           (fmt[1] == 'N' || fmt[1] == 'E' || fmt[1] == 'O') &&
           (fmt[2] == '1' || fmt[2] == '2'),
       "invalid serial format");
  need(flow == "none" || flow == "xonxoff" || flow == "rtscts",
       "invalid flow control");
  fd = open(path.c_str(), O_RDWR | O_NOCTTY | O_NONBLOCK | O_CLOEXEC);
  if (fd < 0)
    ioerror(path.c_str());
  try {
    if (ioctl(fd, TIOCEXCL) < 0)
      ioerror("TIOCEXCL");
    locked = true;
    if (tcgetattr(fd, &saved) < 0)
      ioerror("tcgetattr");
    auto t = saved;
    cfmakeraw(&t);
    t.c_iflag &= ~(IXON | IXOFF | IXANY | INPCK | IGNPAR);
    t.c_cflag &= ~(CSIZE | PARENB | PARODD | CSTOPB | CRTSCTS);
#ifdef CMSPAR
    t.c_cflag &= ~CMSPAR;
#endif
    const tcflag_t sizes[] = {CS5, CS6, CS7, CS8};
    t.c_cflag |= CLOCAL | CREAD | sizes[fmt[0] - '5'];
    if (fmt[1] != 'N') {
      t.c_cflag |= PARENB;
      t.c_iflag |= INPCK;
    }
    if (fmt[1] == 'O')
      t.c_cflag |= PARODD;
    if (fmt[2] == '2')
      t.c_cflag |= CSTOPB;
    if (flow == "xonxoff") {
      // cfmakeraw leaves inherited (possibly disabled) controls in c_cc.
      t.c_cc[VSTART] = 0x11;
      t.c_cc[VSTOP] = 0x13;
      t.c_iflag |= IXON | IXOFF;
    }
    if (flow == "rtscts")
      t.c_cflag |= CRTSCTS;
    t.c_cc[VMIN] = 1;
    t.c_cc[VTIME] = 0;
    if (cfsetispeed(&t, rate) || cfsetospeed(&t, rate) ||
        tcsetattr(fd, TCSANOW, &t))
      ioerror("configure port");
    restore = true;
  } catch (...) {
    close_port();
    throw;
  }
}
void Port::close_port() {
  if (fd < 0)
    return;
  if (restore)
    tcsetattr(fd, TCSANOW, &saved);
  if (locked)
    ioctl(fd, TIOCNXCL);
  close(fd);
  fd = -1;
}
static bool ready(int fd, short events, Deadline end) {
  while (!stopped) {
    int ms = 100;
    if (end) {
      auto left =
          std::chrono::ceil<std::chrono::milliseconds>(*end - Clock::now())
              .count();
      if (left <= 0)
        return false;
      ms = std::min<long long>(left, ms);
    }
    pollfd p{fd, events, 0};
    int r = poll(&p, 1, ms);
    if (r < 0 && errno != EINTR)
      ioerror("poll");
    if (r <= 0)
      continue;
    if (p.revents & events)
      return true;
    throw Error(2, "serial device disconnected");
  }
  return false;
}
bool Port::receive(Bytes &b, Deadline end) {
  while (ready(fd, POLLIN, end)) {
    uint8_t buf[4096];
    auto n = read(fd, buf, sizeof(buf));
    if (n > 0) {
      b.assign(buf, buf + n);
      return true;
    }
    if (n == 0)
      throw Error(2, "serial EOF");
    if (errno != EAGAIN && errno != EINTR)
      ioerror("read");
  }
  return false;
}
void Port::send(const Bytes &b) {
  size_t pos = 0;
  while (pos < b.size() && ready(fd, POLLOUT, {})) {
    auto n = write(fd, b.data() + pos, b.size() - pos);
    if (n > 0)
      pos += n;
    else if (n == 0)
      throw Error(2, "serial write made no progress");
    else if (errno != EINTR && errno != EAGAIN)
      ioerror("write");
  }
  while (!stopped) {
    if (tcdrain(fd) == 0)
      return;
    if (errno != EINTR)
      ioerror("drain");
  }
  // A write can be partial; never report a completed TX record for it.
  throw Error(2, "serial send interrupted; driver accepted " +
                     std::to_string(pos) + "/" + std::to_string(b.size()) +
                     " bytes, delivery unconfirmed");
}
