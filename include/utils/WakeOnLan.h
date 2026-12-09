#pragma once
//
// Waking a Fire TV from DEEP standby (house platform SDD-006).
//
// The DIAL wake (POST :8009/apps/FireTVRemote) works in light standby only. In
// deep standby a Fire TV answers nothing on TCP, not even 8009, while its
// network card still answers ARP. A Wake-on-LAN magic packet to its MAC brings
// 8009 back within seconds; the DIAL wake then turns it on.
//
// The MAC is never stored: it is read from the host's neighbour table for the
// device's IP, right after a connection attempt has made the kernel resolve it.
//
#include <optional>
#include <string>

namespace hms_firetv::wol {

/// A MAC in any of "aa:bb:cc:dd:ee:ff", "aa-bb-cc-dd-ee-ff" or "aabbccddeeff"
/// (either case) as six bytes; nullopt for anything else, and for an
/// all-zero MAC (an incomplete neighbour entry).
std::optional<std::string> macBytes(const std::string& mac);

/// The magic packet for a MAC: 6 bytes of 0xFF, then the MAC 16 times (102
/// bytes). Empty for a MAC macBytes refuses.
std::string magicPacket(const std::string& mac);

/// The MAC of `ip` in the text of a Linux /proc/net/arp. Only a complete entry
/// (flags 0x2) counts; nullopt when the IP has none.
std::optional<std::string> macFromArpTable(const std::string& arp_text, const std::string& ip);

/// The same, read from this host's /proc/net/arp. nullopt where there is none
/// (not Linux, a container without the host's network).
std::optional<std::string> macFromHost(const std::string& ip);

/// True when `ip`:`port` accepts a TCP connection within `timeout_ms`. A
/// refused or silent port is false; the attempt itself makes the kernel resolve
/// the IP's MAC.
bool tcpOpen(const std::string& ip, int port, int timeout_ms);

/// Sends the magic packet to UDP port 9, at the IP's /24 broadcast and at the
/// IP itself. False when the MAC is refused or no packet could be sent.
bool sendMagicPacket(const std::string& mac, const std::string& ip);

}  // namespace hms_firetv::wol
