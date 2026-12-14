// SPDX-License-Identifier: GPL-3.0-or-later
// KISS TNC over TCP or a serial port (src/transport/kiss_host.h). A worker
// thread owns the socket or tty; the main loop exchanges frames with it
// through two small queues, as with the BLE link. Linux, and ESP32 boards
// with HAS_KISS_HOST (TCP only, over lwIP).
#include "hal/board_pins.h"
#if HAS_KISS_HOST
#include "transport/kiss_host.h"

#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#if PLATY_LINUX
#include <poll.h>
#else
#include <sys/poll.h>
#endif
#include <sys/socket.h>
#include <unistd.h>
#if HAS_KISS_SERIAL
#include <termios.h>
#endif
#if !PLATY_LINUX
#include <esp_pthread.h>
#endif
#if !PLATY_LINUX
static String gai_strerror(int rc) { return String("error ") + rc; }   // lwIP has no gai_strerror
#endif
#ifndef SOCK_CLOEXEC
#define SOCK_CLOEXEC 0
#endif

#include <algorithm>
#include <atomic>
#include <deque>
#include <mutex>
#include <thread>

#include "config/config.h"
#include "kiss/kiss.h"

KissHostTransport g_kissHost;

namespace {

constexpr uint32_t kBackoffMinS = 3;
constexpr uint32_t kBackoffMaxS = 60;
constexpr size_t kRxQueueMax = 16;
constexpr size_t kTxQueueMax = 8;

struct Target {
    RfLink link = RfLink::Off;
    String host, device;
    uint16_t port = 0;
    uint32_t baud = 0;
    bool operator==(const Target &o) const {
        return link == o.link && host == o.host && device == o.device && port == o.port && baud == o.baud;
    }
};

std::mutex s_mtx;
std::deque<RxFrame> s_rxQ, s_txQ;
KissHostStatus s_status;
Target s_published;
std::atomic<bool> s_changed{false};
std::atomic<bool> s_connectNow{false};
bool s_started = false;

// Worker-private.
int s_fd = -1;
uint32_t s_backoffS = kBackoffMinS;
uint32_t s_nextAttemptMs;

kiss::Decoder s_decoder([](uint8_t port, uint8_t cmd, const uint8_t *data, size_t len) {
    std::lock_guard<std::mutex> g(s_mtx);
    // Port 0 only: multi-port TNCs (Direwolf with two channels) send the rest elsewhere.
    if (cmd != kiss::CMD_DATA || port != 0 || len < 16 || len > sizeof(RxFrame::data) ||
        s_rxQ.size() >= kRxQueueMax) {
        s_status.rxDropped++;
        return;
    }
    RxFrame f;
    f.len = len;
    memcpy(f.data, data, len);
    s_rxQ.push_back(f);
    s_status.rxFrames++;
});

void setState(KissHostState st, const String &err = String()) {
    std::lock_guard<std::mutex> g(s_mtx);
    s_status.state = st;
    if (err.length() || st == KissHostState::Connected) s_status.lastError = err;
}

#if HAS_KISS_SERIAL
speed_t baudConst(uint32_t b) {
    switch (b) {
        case 1200: return B1200;
        case 2400: return B2400;
        case 4800: return B4800;
        case 9600: return B9600;
        case 19200: return B19200;
        case 38400: return B38400;
        case 57600: return B57600;
        case 115200: return B115200;
        case 230400: return B230400;
        default: return B9600;
    }
}
#endif

int openTcp(const Target &t, String &err) {
    addrinfo hints{}, *res = nullptr;
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    char port[8];
    snprintf(port, sizeof port, "%u", t.port);
    const int rc = getaddrinfo(t.host.c_str(), port, &hints, &res);
    if (rc != 0) {
        err = String("cannot resolve ") + t.host + ": " + gai_strerror(rc);
        return -1;
    }
    int fd = -1;
    for (addrinfo *a = res; a; a = a->ai_next) {
        fd = socket(a->ai_family, a->ai_socktype | SOCK_CLOEXEC, a->ai_protocol);
        if (fd < 0) continue;
        // Bounded connect: non-blocking, then wait up to 5 s.
        fcntl(fd, F_SETFL, O_NONBLOCK);
        if (connect(fd, a->ai_addr, a->ai_addrlen) == 0) break;
        if (errno == EINPROGRESS) {
            pollfd p{fd, POLLOUT, 0};
            int soErr = 0;
            socklen_t len = sizeof soErr;
            if (poll(&p, 1, 5000) == 1 && getsockopt(fd, SOL_SOCKET, SO_ERROR, &soErr, &len) == 0 && soErr == 0)
                break;
            err = soErr ? strerror(soErr) : "timed out";
        } else {
            err = strerror(errno);
        }
        close(fd);
        fd = -1;
    }
    freeaddrinfo(res);
    if (fd >= 0) {
        const int one = 1;
        setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);
        setsockopt(fd, SOL_SOCKET, SO_KEEPALIVE, &one, sizeof one);
    } else if (err.isEmpty()) {
        err = "no address";
    }
    return fd;
}

#if HAS_KISS_SERIAL
int openSerial(const Target &t, String &err) {
    const int fd = ::open(t.device.c_str(), O_RDWR | O_NOCTTY | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) {
        err = t.device + ": " + strerror(errno);
        return -1;
    }
    termios tio;
    if (tcgetattr(fd, &tio) == 0) {
        cfmakeraw(&tio);
        tio.c_cflag |= CLOCAL | CREAD;
        tio.c_cflag &= ~(CSTOPB | PARENB | CRTSCTS);
        cfsetispeed(&tio, baudConst(t.baud));
        cfsetospeed(&tio, baudConst(t.baud));
        tcsetattr(fd, TCSANOW, &tio);
    }
    tcflush(fd, TCIOFLUSH);
    return fd;
}
#else
int openSerial(const Target &, String &err) {
    err = "no serial TNC support";
    return -1;
}
#endif

void closeLink() {
    if (s_fd >= 0) close(s_fd);
    s_fd = -1;
}

void scheduleRetry(const String &err) {
    closeLink();
    s_nextAttemptMs = millis() + s_backoffS * 1000;
    s_backoffS = std::min(s_backoffS * 2, kBackoffMaxS);
    setState(KissHostState::Waiting, err);
    Serial.printf("[kiss] %s; retry in %lus\n", err.c_str(), (unsigned long)(s_nextAttemptMs - millis()) / 1000);
}

bool writeAll(const uint8_t *d, size_t n) {
    const uint32_t start = millis();
    while (n) {
        const ssize_t w = ::write(s_fd, d, n);
        if (w > 0) {
            d += w;
            n -= (size_t)w;
            continue;
        }
        if (w < 0 && errno != EAGAIN) return false;
        if (millis() - start > 3000) return false;
        pollfd p{s_fd, POLLOUT, 0};
        poll(&p, 1, 100);
    }
    return true;
}

void worker() {
    Target t;
    for (;;) {
        if (s_changed.exchange(false)) {
            Target next;
            {
                std::lock_guard<std::mutex> g(s_mtx);
                next = s_published;
            }
            if (!(next == t)) {
                closeLink();
                t = next;
                s_backoffS = kBackoffMinS;
                s_nextAttemptMs = millis();
                String ep;
                if (t.link == RfLink::KissTcp) ep = t.host + ":" + String(t.port);
                else if (t.link == RfLink::KissSerial) ep = t.device + " @ " + String(t.baud);
                std::lock_guard<std::mutex> g(s_mtx);
                s_status.endpoint = ep;
                s_status.state = rfLinkIsKissHost(t.link) ? KissHostState::Waiting : KissHostState::Off;
                s_status.lastError = "";
                s_txQ.clear();
            }
        }
        if (s_connectNow.exchange(false) && s_fd < 0) s_nextAttemptMs = millis();

        if (!rfLinkIsKissHost(t.link)) {
            delay(100);
            continue;
        }

        if (s_fd < 0) {
            if ((int32_t)(millis() - s_nextAttemptMs) < 0) {
                std::lock_guard<std::mutex> g(s_mtx);
                s_status.nextAttemptInS = (s_nextAttemptMs - millis()) / 1000;
            } else {
                setState(KissHostState::Connecting);
                String err;
                s_fd = t.link == RfLink::KissTcp ? openTcp(t, err) : openSerial(t, err);
                if (s_fd < 0) {
                    scheduleRetry(err);
                } else {
                    s_decoder.reset();
                    s_backoffS = kBackoffMinS;
                    setState(KissHostState::Connected);
                    std::lock_guard<std::mutex> g(s_mtx);
                    Serial.printf("[kiss] connected to %s\n", s_status.endpoint.c_str());
                    s_status.nextAttemptInS = 0;
                }
            }
            if (s_fd < 0) {
                delay(100);
                continue;
            }
        }

        // Transmit.
        for (;;) {
            RxFrame f;
            {
                std::lock_guard<std::mutex> g(s_mtx);
                if (s_txQ.empty()) break;
                f = s_txQ.front();
                s_txQ.pop_front();
            }
            const auto enc = kiss::encodeData(f.data, f.len, 0);
            if (!writeAll(enc.data(), enc.size())) {
                scheduleRetry(String("write failed: ") + strerror(errno));
                break;
            }
            std::lock_guard<std::mutex> g(s_mtx);
            s_status.txFrames++;
        }
        if (s_fd < 0) continue;

        // Receive, waiting up to 50 ms for data.
        pollfd p{s_fd, POLLIN, 0};
        if (poll(&p, 1, 50) > 0) {
            uint8_t buf[1024];
            const ssize_t n = ::read(s_fd, buf, sizeof buf);
            if (n > 0) {
                s_decoder.feed(buf, (size_t)n);
            } else if (n == 0 || (errno != EAGAIN && errno != EINTR)) {
                scheduleRetry(n == 0 ? String("TNC closed the connection") : String(strerror(errno)));
            }
        }
    }
}

}  // namespace

const char *kissHostStateName(KissHostState s) {
    switch (s) {
        case KissHostState::Off: return "off";
        case KissHostState::Waiting: return "waiting";
        case KissHostState::Connecting: return "connecting";
        case KissHostState::Connected: return "connected";
    }
    return "?";
}

void KissHostTransport::begin() {
    reconfigure();
    if (s_started) return;
    s_started = true;
#if !PLATY_LINUX
    // The default pthread stack (3 KB) is too small for getaddrinfo and the
    // 1 KB read buffer.
    esp_pthread_cfg_t cfg = esp_pthread_get_default_config();
    cfg.stack_size = 8192;
    cfg.thread_name = "kiss";
    cfg.prio = 2;
    esp_pthread_set_cfg(&cfg);
#endif
    std::thread(worker).detach();
}

bool KissHostTransport::connected() const {
    std::lock_guard<std::mutex> g(s_mtx);
    return s_status.state == KissHostState::Connected;
}

bool KissHostTransport::sendAx25(const uint8_t *data, size_t len) {
    if (!connected() || len > sizeof(RxFrame::data)) return false;
    RxFrame f;
    f.len = len;
    memcpy(f.data, data, len);
    std::lock_guard<std::mutex> g(s_mtx);
    if (s_txQ.size() >= kTxQueueMax) return false;
    s_txQ.push_back(f);
    return true;
}

bool KissHostTransport::receive(RxFrame &out) {
    std::lock_guard<std::mutex> g(s_mtx);
    if (s_rxQ.empty()) return false;
    out = s_rxQ.front();
    s_rxQ.pop_front();
    return true;
}

void KissHostTransport::reconfigure() {
    Target t;
    t.link = g_config.rfLink;
    t.host = g_config.kissHost;
    t.port = g_config.kissPort;
    t.device = g_config.kissDevice;
    t.baud = g_config.kissBaud;
    {
        std::lock_guard<std::mutex> g(s_mtx);
        s_published = t;
    }
    s_changed = true;
}

void KissHostTransport::connectNow() {
    reconfigure();
    s_connectNow = true;
}

KissHostStatus KissHostTransport::status() {
    std::lock_guard<std::mutex> g(s_mtx);
    return s_status;
}
#endif  // HAS_KISS_HOST
