// SPDX-License-Identifier: GPL-3.0-or-later
#include "net.h"

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <memory>
#include <mutex>
#include <netdb.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include <mbedtls/error.h>
#include <mbedtls/ssl.h>
#include <mbedtls/x509_crt.h>
#include <psa/crypto.h>

namespace {
using Clock = std::chrono::steady_clock;
constexpr int kPatience = 20;  // seconds without a byte

struct Url { std::string host, port, path; };
bool read_url(const std::string& text, Url& out) {
    constexpr const char* kStart = "https://";
    if (text.compare(0, 8, kStart) != 0) return false;
    const std::size_t slash = text.find('/', 8);
    out.host = text.substr(8, slash == std::string::npos ? std::string::npos : slash - 8);
    out.path = slash == std::string::npos ? "/" : text.substr(slash);
    out.port = "443";
    if (const std::size_t colon = out.host.rfind(':'); colon != std::string::npos) { out.port = out.host.substr(colon + 1); out.host.resize(colon); }
    return !out.host.empty() && text.find_first_of(" \r\n") == std::string::npos;
}

// A connected socket that waits no longer than asked.
class Wire {
public:
    ~Wire() { if (m_fd >= 0) close(m_fd); }
    bool open(const std::string& host, const std::string& port, const std::function<bool()>& go_on, std::string& error) {
        addrinfo want{}, *found = nullptr;
        want.ai_family = AF_INET;
        want.ai_socktype = SOCK_STREAM;
        if (const int e = getaddrinfo(host.c_str(), port.c_str(), &want, &found); e || !found) { error = "no address for " + host + ": is the PS5 online?"; return false; }
        int why = 0;
        for (const addrinfo* a = found; a && m_fd < 0; a = a->ai_next) {
            const int fd = socket(a->ai_family, SOCK_STREAM, 0);
            if (fd < 0) { why = errno; continue; }
            fcntl(fd, F_SETFL, fcntl(fd, F_GETFL, 0) | O_NONBLOCK);
            bool ok = connect(fd, a->ai_addr, a->ai_addrlen) == 0;
            if (!ok && errno == EINPROGRESS) {
                const int got = wait(fd, POLLOUT, 6, go_on);
                int e = 0;
                socklen_t n = sizeof e;
                ok = got > 0 && getsockopt(fd, SOL_SOCKET, SO_ERROR, &e, &n) == 0 && !e;
                why = e ? e : ETIMEDOUT;
            } else if (!ok) why = errno;
            if (ok) m_fd = fd; else close(fd);
        }
        freeaddrinfo(found);
        if (m_fd < 0) error = "no connection to " + host + ": " + std::strerror(why);
        return m_fd >= 0;
    }
    // 1: ready, 0: too long, -1: broken or stopped
    static int wait(int fd, short what, int seconds, const std::function<bool()>& go_on) {
        for (const auto end = Clock::now() + std::chrono::seconds(seconds); Clock::now() < end;) {
            if (go_on && !go_on()) return -1;
            pollfd p{fd, what, 0};
            const int n = poll(&p, 1, 200);
            if (n > 0) return 1;
            if (n < 0 && errno != EINTR) return -1;
        }
        return 0;
    }
    static int send_some(void* self, const unsigned char* data, std::size_t size) {
        const ssize_t n = ::send(static_cast<Wire*>(self)->m_fd, data, size, MSG_NOSIGNAL);
        if (n >= 0) return int(n);
        return errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR ? MBEDTLS_ERR_SSL_WANT_WRITE : MBEDTLS_ERR_SSL_INTERNAL_ERROR;
    }
    static int receive_some(void* self, unsigned char* data, std::size_t size) {
        const ssize_t n = ::recv(static_cast<Wire*>(self)->m_fd, data, size, 0);
        if (n >= 0) return int(n);
        return errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR ? MBEDTLS_ERR_SSL_WANT_READ : MBEDTLS_ERR_SSL_INTERNAL_ERROR;
    }
    int fd() const { return m_fd; }

private:
    int m_fd = -1;
};

int random_bytes(void*, unsigned char* data, std::size_t size) { return psa_generate_random(data, size) == PSA_SUCCESS ? 0 : MBEDTLS_ERR_SSL_INTERNAL_ERROR; }

std::string words(int e) { char b[160] = {}; mbedtls_strerror(e, b, sizeof b); char c[200]; std::snprintf(c, sizeof c, "%s (-0x%04x)", b, unsigned(-e)); return c; }

class Secure {
public:
    explicit Secure(const net::Asked& asked) : m_asked(asked) { mbedtls_ssl_init(&m_ssl); mbedtls_ssl_config_init(&m_config); mbedtls_x509_crt_init(&m_roots); }
    ~Secure() { mbedtls_ssl_free(&m_ssl); mbedtls_ssl_config_free(&m_config); mbedtls_x509_crt_free(&m_roots); }
    bool open(const Url& u, std::string& error) {
        std::string host = u.host, port = u.port;
        [[maybe_unused]] bool through = false;
#ifndef OPENRAC_PS5
        // Tests on a computer may only reach the net through a proxy.
        if (const char* p = std::getenv("HTTPS_PROXY"); p && *p && !std::getenv("OPENRAC_NO_PROXY")) {
            std::string at = p;
            if (const std::size_t s = at.find("://"); s != std::string::npos) at = at.substr(s + 3);
            while (!at.empty() && at.back() == '/') at.pop_back();
            host = at.substr(0, at.rfind(':'));
            port = at.substr(at.rfind(':') + 1);
            through = true;
        }
#endif
        if (!m_wire.open(host, port, m_asked.go_on, error)) return false;
#ifndef OPENRAC_PS5
        if (through) {
            const std::string line = "CONNECT " + u.host + ":" + u.port + " HTTP/1.1\r\nHost: " + u.host + "\r\n\r\n";
            ::send(m_wire.fd(), line.data(), line.size(), MSG_NOSIGNAL);
            std::string said;
            char ch;
            while (said.find("\r\n\r\n") == std::string::npos && Wire::wait(m_wire.fd(), POLLIN, kPatience, m_asked.go_on) > 0 && ::recv(m_wire.fd(), &ch, 1, 0) == 1) said += ch;
            if (said.compare(0, 9, "HTTP/1.1 ") != 0 || said.compare(9, 3, "200") != 0) { error = "the proxy said " + said.substr(0, said.find('\r')); return false; }
        }
#endif
        int e = psa_crypto_init() == PSA_SUCCESS ? 0 : -1;
        if (e) { error = "the system gave no random numbers"; return false; }
        if ((e = mbedtls_x509_crt_parse_file(&m_roots, m_asked.roots.c_str())) < 0) { error = m_asked.roots + ": " + words(e); return false; }
        if ((e = mbedtls_ssl_config_defaults(&m_config, MBEDTLS_SSL_IS_CLIENT, MBEDTLS_SSL_TRANSPORT_STREAM, MBEDTLS_SSL_PRESET_DEFAULT)) == 0) {
            mbedtls_ssl_conf_min_tls_version(&m_config, MBEDTLS_SSL_VERSION_TLS1_2);
            mbedtls_ssl_conf_rng(&m_config, random_bytes, nullptr);
            mbedtls_ssl_conf_ca_chain(&m_config, &m_roots, nullptr);
            mbedtls_ssl_conf_authmode(&m_config, MBEDTLS_SSL_VERIFY_REQUIRED);
            e = mbedtls_ssl_setup(&m_ssl, &m_config);
        }
        if (!e) e = mbedtls_ssl_set_hostname(&m_ssl, u.host.c_str());
        if (e) { error = words(e); return false; }
        mbedtls_ssl_set_bio(&m_ssl, &m_wire, Wire::send_some, Wire::receive_some, nullptr);
        while ((e = mbedtls_ssl_handshake(&m_ssl)) != 0) if (!again(e)) {
            const unsigned flags = mbedtls_ssl_get_verify_result(&m_ssl);
            char b[300] = {};
            if (e == MBEDTLS_ERR_X509_CERT_VERIFY_FAILED) mbedtls_x509_crt_verify_info(b, sizeof b, "", flags);
            for (char& ch : b) if (ch == '\n') ch = ' ';
            error = "no secure connection to " + u.host + ": " + (b[0] ? std::string(b) + "(is the PS5's date right?)" : why(e));
            return false;
        }
        return true;
    }
    bool write(const std::string& text, std::string& error) {
        for (std::size_t at = 0; at < text.size();) {
            const int n = mbedtls_ssl_write(&m_ssl, reinterpret_cast<const unsigned char*>(text.data()) + at, text.size() - at);
            if (n > 0) at += std::size_t(n);
            else if (!again(n)) { error = "the connection broke: " + why(n); return false; }
        }
        return true;
    }
    int read(char* to, std::size_t size, std::string& error) {  // 0: the end; -1: broken
        for (;;) {
            const int n = mbedtls_ssl_read(&m_ssl, reinterpret_cast<unsigned char*>(to), size);
            if (n >= 0) return n;
            if (n == MBEDTLS_ERR_SSL_PEER_CLOSE_NOTIFY) return 0;
            if (n == MBEDTLS_ERR_SSL_RECEIVED_NEW_SESSION_TICKET) continue;
            if (!again(n)) { error = "the connection broke: " + why(n); return -1; }
        }
    }

private:
    bool again(int e) {
        if (e != MBEDTLS_ERR_SSL_WANT_READ && e != MBEDTLS_ERR_SSL_WANT_WRITE) return false;
        m_waited = Wire::wait(m_wire.fd(), e == MBEDTLS_ERR_SSL_WANT_READ ? POLLIN : POLLOUT, kPatience, m_asked.go_on);
        return m_waited > 0;
    }
    std::string why(int e) const { return e != MBEDTLS_ERR_SSL_WANT_READ && e != MBEDTLS_ERR_SSL_WANT_WRITE ? words(e) : m_waited == 0 ? "no answer for " + std::to_string(kPatience) + " seconds" : "stopped"; }
    const net::Asked& m_asked;
    Wire m_wire;
    mbedtls_ssl_context m_ssl;
    mbedtls_ssl_config m_config;
    mbedtls_x509_crt m_roots;
    int m_waited = 1;
};

std::string header(const std::string& head, const char* name) {  // its value; the names in any case
    for (std::size_t at = head.find("\r\n"); at != std::string::npos && at + 2 < head.size(); at = head.find("\r\n", at + 2)) {
        const std::size_t from = at + 2, colon = head.find(':', from), end = head.find("\r\n", from);
        if (colon == std::string::npos || colon > end || colon - from != std::strlen(name) || strncasecmp(head.data() + from, name, colon - from) != 0) continue;
        const std::size_t first = head.find_first_not_of(' ', colon + 1);
        return first < end ? head.substr(first, end - first) : "";
    }
    return "";
}
}  // namespace

bool net::get(const std::string& first, const Asked& asked, int& status, std::string& error) {
    static std::mutex one;  // the library keeps state of its own
    const std::scoped_lock hold(one);
    std::string url = first;
    status = 0;
    const auto buffer = std::make_unique<char[]>(64 << 10);
    for (int turn = 0; turn < 6; turn++) {
        Url u;
        if (!read_url(url, u)) { error = "not an https address: " + url.substr(0, 80); return false; }
        const auto wire = std::make_unique<Secure>(asked);
        if (!wire->open(u, error)) return false;
        std::string ask = "GET " + u.path + " HTTP/1.1\r\nHost: " + u.host + "\r\nUser-Agent: openrac-ps5\r\nAccept: */*\r\nAccept-Encoding: identity\r\nConnection: close\r\n";
        if (asked.from) ask += "Range: bytes=" + std::to_string(asked.from) + "-\r\n";
        if (!wire->write(ask + "\r\n", error)) return false;
        std::string head;
        std::size_t end;
        while ((end = head.find("\r\n\r\n")) == std::string::npos) {
            const int n = wire->read(buffer.get(), 64 << 10, error);
            if (n <= 0 || head.size() > (256 << 10)) { if (n == 0) error = u.host + " closed the connection"; else if (n > 0) error = "not an answer"; return false; }
            head.append(buffer.get(), std::size_t(n));
        }
        std::string rest = head.substr(end + 4);
        head.resize(end + 2);
        if (std::sscanf(head.c_str(), "HTTP/1.%*d %d", &status) != 1) { error = "not an answer"; return false; }
        if (status == 301 || status == 302 || status == 303 || status == 307 || status == 308) {
            const std::string to = header(head, "Location");
            url = !to.empty() && to[0] == '/' ? "https://" + u.host + ":" + u.port + to : to;
            continue;
        }
        if (status != 200 && status != 206) { error = u.host + " answered " + std::to_string(status); return false; }
        if (asked.from && status == 200) { error = "the server cannot go on with a file"; return false; }
        const std::string length = header(head, "Content-Length");
        const bool chunked = strcasecmp(header(head, "Transfer-Encoding").c_str(), "chunked") == 0;
        std::uint64_t left = length.empty() ? 0 : std::strtoull(length.c_str(), nullptr, 10);
        if (!length.empty() && asked.size) asked.size(asked.from + left);
        // What is there is handed on; a chunked answer's lines between are taken out.
        const auto more = [&]() -> int {
            const int n = wire->read(buffer.get(), 64 << 10, error);
            if (n > 0) rest.append(buffer.get(), std::size_t(n));
            return n;
        };
        const auto give = [&](std::size_t n) {
            if (asked.take && !asked.take(rest.data(), n)) { error = "it could not be written"; return false; }
            rest.erase(0, n);
            return true;
        };
        const auto broke = [&] { if (error.empty()) error = "the connection ended early"; return false; };
        if (chunked) for (;;) {
            std::size_t line;
            while ((line = rest.find("\r\n")) == std::string::npos) if (more() <= 0) return broke();
            std::uint64_t n = std::strtoull(rest.c_str(), nullptr, 16);
            rest.erase(0, line + 2);
            if (!n) return true;
            while (n) {
                if (rest.empty() && more() <= 0) return broke();
                const std::size_t part = std::size_t(std::min<std::uint64_t>(n, rest.size()));
                if (!give(part)) return false;
                n -= part;
            }
            while (rest.size() < 2) if (more() <= 0) return broke();
            rest.erase(0, 2);
        }
        for (;;) {
            if (!length.empty() && rest.size() > left) rest.resize(std::size_t(left));
            left -= length.empty() ? 0 : rest.size();
            if (!rest.empty() && !give(rest.size())) return false;
            if (!length.empty() && !left) return true;
            const int n = more();
            if (n < 0) return false;
            if (n == 0) return length.empty() ? true : broke();
        }
    }
    error = "too many redirects";
    return false;
}
