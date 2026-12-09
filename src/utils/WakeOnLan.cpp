#include "utils/WakeOnLan.h"

#include <arpa/inet.h>
#include <cerrno>
#include <cctype>
#include <fcntl.h>
#include <fstream>
#include <netinet/in.h>
#include <poll.h>
#include <sstream>
#include <sys/socket.h>
#include <unistd.h>

namespace hms_firetv::wol {

std::optional<std::string> macBytes(const std::string& mac) {
    std::string hex;
    for (const char c : mac) {
        if (c == ':' || c == '-') continue;
        if (!std::isxdigit(static_cast<unsigned char>(c))) return std::nullopt;
        hex += c;
    }
    if (hex.size() != 12) return std::nullopt;
    std::string out;
    bool any = false;
    for (size_t i = 0; i < 12; i += 2) {
        const auto b = static_cast<unsigned char>(std::stoi(hex.substr(i, 2), nullptr, 16));
        any = any || b != 0;
        out += static_cast<char>(b);
    }
    if (!any) return std::nullopt;   // 00:00:00:00:00:00, an incomplete entry
    return out;
}

std::string magicPacket(const std::string& mac) {
    const auto b = macBytes(mac);
    if (!b) return "";
    std::string p(6, static_cast<char>(0xFF));
    for (int i = 0; i < 16; ++i) p += *b;
    return p;
}

std::optional<std::string> macFromArpTable(const std::string& arp_text, const std::string& ip) {
    // IP address  HW type  Flags  HW address  Mask  Device
    std::istringstream in(arp_text);
    std::string line;
    std::getline(in, line);   // the header
    while (std::getline(in, line)) {
        std::istringstream f(line);
        std::string addr, hw_type, flags, hw;
        if (!(f >> addr >> hw_type >> flags >> hw)) continue;
        if (addr != ip) continue;
        if (flags != "0x2") return std::nullopt;   // not a complete entry
        if (!macBytes(hw)) return std::nullopt;
        return hw;
    }
    return std::nullopt;
}

std::optional<std::string> macFromHost(const std::string& ip) {
    std::ifstream f("/proc/net/arp");
    if (!f) return std::nullopt;
    std::stringstream ss;
    ss << f.rdbuf();
    return macFromArpTable(ss.str(), ip);
}

bool tcpOpen(const std::string& ip, int port, int timeout_ms) {
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_port   = htons(static_cast<uint16_t>(port));
    if (inet_pton(AF_INET, ip.c_str(), &a.sin_addr) != 1) return false;
    const int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return false;
    fcntl(fd, F_SETFL, fcntl(fd, F_GETFL, 0) | O_NONBLOCK);
    bool open = false;
    if (connect(fd, reinterpret_cast<sockaddr*>(&a), sizeof a) == 0) {
        open = true;
    } else if (errno == EINPROGRESS) {
        pollfd p{fd, POLLOUT, 0};
        if (poll(&p, 1, timeout_ms) == 1) {
            int err = 0;
            socklen_t len = sizeof err;
            open = getsockopt(fd, SOL_SOCKET, SO_ERROR, &err, &len) == 0 && err == 0;
        }
    }
    close(fd);
    return open;
}

bool sendMagicPacket(const std::string& mac, const std::string& ip) {
    const std::string packet = magicPacket(mac);
    if (packet.empty()) return false;
    in_addr host{};
    if (inet_pton(AF_INET, ip.c_str(), &host) != 1) return false;
    const int fd = socket(AF_INET, SOCK_DGRAM, 0);
    if (fd < 0) return false;
    const int on = 1;
    setsockopt(fd, SOL_SOCKET, SO_BROADCAST, &on, sizeof on);
    // The /24 broadcast (a house LAN), then the device itself: the host's
    // neighbour entry carries a unicast frame to a card that sleeps.
    in_addr bcast = host;
    bcast.s_addr  = htonl((ntohl(host.s_addr) & 0xFFFFFF00u) | 0xFFu);
    bool sent = false;
    for (const in_addr to : {bcast, host}) {
        sockaddr_in a{};
        a.sin_family = AF_INET;
        a.sin_port   = htons(9);
        a.sin_addr   = to;
        if (sendto(fd, packet.data(), packet.size(), 0, reinterpret_cast<sockaddr*>(&a), sizeof a) ==
            static_cast<ssize_t>(packet.size()))
            sent = true;
    }
    close(fd);
    return sent;
}

}  // namespace hms_firetv::wol
