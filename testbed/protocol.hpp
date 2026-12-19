// What the load generator and the server say to each other: one fixed-size
// request, one fixed-size reply. Several requests follow each other on one
// connection.
#pragma once

#include <sys/socket.h>
#include <sys/types.h>

#include <cerrno>
#include <cstddef>
#include <cstdint>

namespace testbed {

struct Message {
    std::uint64_t id;
};

inline constexpr std::uint16_t kDefaultPort = 7070;

inline bool send_message(int fd, const Message &m) {
    const char *at = reinterpret_cast<const char *>(&m);
    for (std::size_t left = sizeof m; left > 0;) {
        const ssize_t n = send(fd, at, left, MSG_NOSIGNAL);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return false;
        at += n;
        left -= static_cast<std::size_t>(n);
    }
    return true;
}

// False if the other side closed the connection or it broke.
inline bool receive_message(int fd, Message &m) {
    char *at = reinterpret_cast<char *>(&m);
    for (std::size_t left = sizeof m; left > 0;) {
        const ssize_t n = recv(fd, at, left, 0);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return false;
        at += n;
        left -= static_cast<std::size_t>(n);
    }
    return true;
}

}  // namespace testbed
