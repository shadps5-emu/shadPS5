// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <cstring>
#include <gtest/gtest.h>

#include "core/libraries/network/net.h"
#include "core/libraries/network/net_error.h"
#include "core/libraries/network/netctl.h"

using namespace Libraries::Net;

TEST(NetTest, Addresses) {
    u8 addr[4]{9, 9, 9, 9};
    for (const char* text :
         {"", "1.2.3", "1.2.3.4.5", "1.2.3.256", "1.2.3.04", "1..3.4", "1.2.3.4 ", "example.com"}) {
        EXPECT_EQ(sceNetInetPton(PROSPERO_NET_AF_INET, text, addr), 0) << text;
        EXPECT_EQ(addr[0], 9) << text;
    }
    ASSERT_EQ(sceNetInetPton(PROSPERO_NET_AF_INET, "192.168.0.255", addr), 1);
    char text[16];
    EXPECT_EQ(sceNetInetNtop(PROSPERO_NET_AF_INET, addr, text, 13), nullptr);
    EXPECT_EQ(*sceNetErrnoLoc(), 28);
    ASSERT_EQ(sceNetInetNtop(PROSPERO_NET_AF_INET, addr, text, 14), text);
    EXPECT_STREQ(text, "192.168.0.255");
    EXPECT_EQ(sceNetInetPton(1, "1.2.3.4", addr), PROSPERO_NET_ERROR_EAFNOSUPPORT);
    EXPECT_EQ(sceNetHtons(0x1234), 0x3412);
    EXPECT_EQ(sceNetNtohs(0x3412), 0x1234);
    EXPECT_EQ(sceNetHtonl(0x12345678), 0x78563412u);
    EXPECT_EQ(sceNetNtohl(0x78563412), 0x12345678u);
    EXPECT_EQ(sceNetHtonll(0x123456789ABCDEF0), 0xF0DEBC9A78563412u);
    EXPECT_EQ(sceNetNtohll(0xF0DEBC9A78563412), 0x123456789ABCDEF0u);
}

// No name resolves, no socket opens, and the outputs stay as they were.
TEST(NetTest, NoNetwork) {
    Reset();
    const s32 pool = sceNetPoolCreate("pool", 0x4000, 0);
    ASSERT_GT(pool, 0);
    const s32 resolver = sceNetResolverCreate("resolver", pool, 0);
    ASSERT_GT(resolver, 0);
    u32 addr = 77;
    EXPECT_EQ(sceNetResolverStartNtoa(resolver, "host", &addr, 0, 0, 0),
              PROSPERO_NET_ERROR_RESOLVER_ENODNS);
    EXPECT_EQ(*sceNetErrnoLoc(), 225);
    EXPECT_EQ(addr, 77u);
    s32 result = 0;
    EXPECT_EQ(sceNetResolverGetError(resolver, &result), PROSPERO_OK);
    EXPECT_EQ(result, PROSPERO_NET_ERROR_RESOLVER_ENODNS);
    EXPECT_EQ(sceNetResolverStartNtoa6(resolver, "host", &addr, 0, 0, 0),
              PROSPERO_NET_ERROR_RESOLVER_ENODNS);
    EXPECT_EQ(sceNetResolverDestroy(pool), PROSPERO_NET_ERROR_EBADF);
    EXPECT_EQ(sceNetResolverDestroy(resolver), PROSPERO_OK);
    EXPECT_EQ(sceNetResolverDestroy(resolver), PROSPERO_NET_ERROR_EBADF);
    EXPECT_EQ(sceNetPoolDestroy(pool), PROSPERO_OK);

    const s32 epoll = sceNetEpollCreate("epoll", 0);
    ASSERT_GT(epoll, 0);
    EXPECT_EQ(sceNetEpollWait(epoll, nullptr, 1, -1), PROSPERO_NET_ERROR_ENETDOWN);
    EXPECT_EQ(sceNetEpollDestroy(epoll), PROSPERO_OK);
    EXPECT_EQ(sceNetSocket("socket", PROSPERO_NET_AF_INET, 1, 0), PROSPERO_NET_ERROR_ENETDOWN);

    s32 info = 77;
    EXPECT_EQ(Libraries::NetCtl::sceNetCtlInit(), PROSPERO_OK);
    EXPECT_EQ(Libraries::NetCtl::sceNetCtlGetInfo(1, &info), PROSPERO_NET_CTL_ERROR_NOT_CONNECTED);
    EXPECT_EQ(info, 77);
}
