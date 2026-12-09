// House platform SDD-006: waking a Fire TV from deep standby. The pure parts:
// the MAC's forms, the magic packet, and reading one IP's MAC from a Linux
// neighbour table. The MACs and IPs here are made up.
#include "utils/WakeOnLan.h"

#include <gtest/gtest.h>

using namespace hms_firetv::wol;

namespace {

const char* kArp =
    "IP address       HW type     Flags       HW address            Mask     Device\n"
    "10.0.0.20        0x1         0x2         02:11:22:33:44:55     *        eth0\n"
    "10.0.0.21        0x1         0x0         00:00:00:00:00:00     *        eth0\n"
    "10.0.0.2         0x1         0x2         02:aa:bb:cc:dd:ee     *        eth0\n";

}  // namespace

TEST(WakeOnLan, AMacReadsInItsThreeFormsAndAnAllZeroMacIsNone) {
    const std::string want = "\x02\x11\x22\x33\x44\x55";
    EXPECT_EQ(macBytes("02:11:22:33:44:55"), want);
    EXPECT_EQ(macBytes("02-11-22-33-44-55"), want);
    EXPECT_EQ(macBytes("021122334455"), want);
    EXPECT_EQ(macBytes("02:AA:BB:CC:DD:EE"), macBytes("02:aa:bb:cc:dd:ee"));
    EXPECT_FALSE(macBytes("00:00:00:00:00:00")) << "an incomplete neighbour entry";
    EXPECT_FALSE(macBytes("02:11:22:33:44"));
    EXPECT_FALSE(macBytes("02:11:22:33:44:5g"));
    EXPECT_FALSE(macBytes(""));
}

TEST(WakeOnLan, TheMagicPacketIsSixFfThenTheMacSixteenTimes) {
    const auto p = magicPacket("02:11:22:33:44:55");
    ASSERT_EQ(p.size(), 102u);
    EXPECT_EQ(p.substr(0, 6), std::string(6, static_cast<char>(0xFF)));
    for (int i = 0; i < 16; ++i) EXPECT_EQ(p.substr(6 + 6 * i, 6), "\x02\x11\x22\x33\x44\x55") << i;
    EXPECT_TRUE(magicPacket("not a mac").empty());
}

TEST(WakeOnLan, OnlyTheIpsOwnCompleteEntryGivesAMac) {
    EXPECT_EQ(macFromArpTable(kArp, "10.0.0.20"), std::optional<std::string>("02:11:22:33:44:55"));
    EXPECT_FALSE(macFromArpTable(kArp, "10.0.0.21")) << "flags 0x0: incomplete";
    EXPECT_FALSE(macFromArpTable(kArp, "10.0.0.22")) << "no entry";
    EXPECT_EQ(macFromArpTable(kArp, "10.0.0.2"), std::optional<std::string>("02:aa:bb:cc:dd:ee"))
        << "10.0.0.2 is not a prefix match for 10.0.0.20";
    EXPECT_FALSE(macFromArpTable("", "10.0.0.20"));
}

TEST(WakeOnLan, NothingIsSentForAMacItRefuses) {
    EXPECT_FALSE(sendMagicPacket("00:00:00:00:00:00", "10.0.0.20"));
    EXPECT_FALSE(sendMagicPacket("02:11:22:33:44:55", "not an ip"));
}

TEST(WakeOnLan, AClosedPortIsNotOpen) {
    EXPECT_FALSE(tcpOpen("not an ip", 8009, 100));
    EXPECT_FALSE(tcpOpen("127.0.0.1", 1, 300)) << "nothing listens on port 1 here";
}
