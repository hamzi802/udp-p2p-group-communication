#include "socket.h"

#include <arpa/inet.h>
#include <cerrno>
#include <fcntl.h>
#include <sys/socket.h>
#include <unistd.h>

namespace Protocol {

PosixUdpSocket::~PosixUdpSocket()
{
    closeSocket();
}

bool PosixUdpSocket::bindPort(uint16_t host_port, const std::string& bind_ip)
{
    closeSocket();

    const int s = ::socket(AF_INET, SOCK_DGRAM, 0);
    if (s < 0)
        return false;

    const int reuse = 1;
    ::setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &reuse, sizeof(reuse));

    const int flags = ::fcntl(s, F_GETFL, 0);
    if (flags < 0 || ::fcntl(s, F_SETFL, flags | O_NONBLOCK) < 0) {
        ::close(s);
        return false;
    }

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port   = htons(host_port);
    if (::inet_pton(AF_INET, bind_ip.c_str(), &addr.sin_addr) != 1) {
        ::close(s);
        return false;
    }

    if (::bind(s, reinterpret_cast<const sockaddr*>(&addr), sizeof(addr)) < 0) {
        ::close(s);
        return false;
    }

    sockaddr_in bound{};
    socklen_t len = sizeof(bound);
    if (::getsockname(s, reinterpret_cast<sockaddr*>(&bound), &len) == 0) {
        bound_port_ = ntohs(bound.sin_port);
    } else {
        bound_port_ = host_port;
    }

    fd_ = s;
    return true;
}

void PosixUdpSocket::closeSocket()
{
    if (fd_ >= 0) {
        ::close(fd_);
        fd_ = -1;
    }
    bound_port_ = 0;
}

bool PosixUdpSocket::sendTo(const EndpointAddr& dst, const uint8_t* data, size_t length)
{
    if (fd_ < 0 || data == nullptr)
        return false;

    const sockaddr_in sa = dst.toSockAddr();
    while (true) {
        const ssize_t sent = ::sendto(fd_, data, length, 0,
                                      reinterpret_cast<const sockaddr*>(&sa), sizeof(sa));
        if (sent == static_cast<ssize_t>(length))
            return true;
        if (sent < 0 && errno == EINTR)
            continue;
        return false;
    }
}

ssize_t PosixUdpSocket::recvFrom(uint8_t* buf, size_t capacity, EndpointAddr& src)
{
    if (fd_ < 0 || buf == nullptr)
        return -2;

    while (true) {
        sockaddr_in sa{};
        socklen_t sa_len = sizeof(sa);
        const ssize_t n = ::recvfrom(fd_, buf, capacity, 0,
                                     reinterpret_cast<sockaddr*>(&sa), &sa_len);
        if (n >= 0) {
            src = EndpointAddr::fromSockAddr(sa);
            return n;
        }
        if (errno == EINTR)
            continue;
        if (errno == EAGAIN || errno == EWOULDBLOCK)
            return -1;
        return -2;
    }
}

} // namespace Protocol
