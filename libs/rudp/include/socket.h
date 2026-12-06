// socket.h -- Datagram socket abstraction and POSIX non-blocking UDP wrapper (Stage 15).
#ifndef RUDP_SOCKET_H
#define RUDP_SOCKET_H

#include <cstddef>
#include <cstdint>
#include <string>
#include <sys/types.h>

#include "session.h"

namespace Protocol {

class IDatagramSocket {
public:
    virtual ~IDatagramSocket() = default;

    // Sends a datagram to `dst`. Returns true on full send.
    virtual bool sendTo(const EndpointAddr& dst, const uint8_t* data, size_t length) = 0;

    // Non-blocking receive into `buf` (`capacity` bytes).
    // Returns >= 0 bytes read, -1 if no datagram is available (EAGAIN/EWOULDBLOCK),
    // or -2 on socket error.
    virtual ssize_t recvFrom(uint8_t* buf, size_t capacity, EndpointAddr& src) = 0;

    // File descriptor for poll(), or -1 if this is a simulated socket.
    virtual int fd() const { return -1; }
};

class PosixUdpSocket : public IDatagramSocket {
public:
    PosixUdpSocket() = default;
    ~PosixUdpSocket() override;

    PosixUdpSocket(const PosixUdpSocket&) = delete;
    PosixUdpSocket& operator=(const PosixUdpSocket&) = delete;

    // Creates, configures (O_NONBLOCK, SO_REUSEADDR), and binds a UDP socket.
    // Pass `host_port = 0` to bind an ephemeral port (read back via boundPort()).
    bool bindPort(uint16_t host_port, const std::string& bind_ip = "0.0.0.0");
    void closeSocket();

    bool isOpen() const { return fd_ >= 0; }
    uint16_t boundPort() const { return bound_port_; }
    int fd() const override { return fd_; }

    bool sendTo(const EndpointAddr& dst, const uint8_t* data, size_t length) override;
    ssize_t recvFrom(uint8_t* buf, size_t capacity, EndpointAddr& src) override;

private:
    int fd_ = -1;
    uint16_t bound_port_ = 0;
};

} // namespace Protocol

#endif
