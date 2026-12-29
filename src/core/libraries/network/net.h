// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-24  libSceNet of a console with no network.
//   2026-12-29  What the firmware's libSceHttp2 imports.

#pragma once

#include "common/types.h"

namespace Libraries {
struct HleModuleDefinition;
}

namespace Libraries::Net {

constexpr s32 PROSPERO_NET_AF_INET = 2;

s32* PS5_SYSV_ABI sceNetErrnoLoc();
u16 PS5_SYSV_ABI sceNetHtons(u16 host16);
u16 PS5_SYSV_ABI sceNetNtohs(u16 net16);
u32 PS5_SYSV_ABI sceNetHtonl(u32 host32);
u32 PS5_SYSV_ABI sceNetNtohl(u32 net32);
u64 PS5_SYSV_ABI sceNetHtonll(u64 host64);
u64 PS5_SYSV_ABI sceNetNtohll(u64 net64);
const char* PS5_SYSV_ABI sceNetInetNtop(s32 af, const void* src, char* dst, u32 size);
s32 PS5_SYSV_ABI sceNetInetPton(s32 af, const char* src, void* dst);
s32 PS5_SYSV_ABI sceNetInetPtonEx(s32 af, const char* src, void* dst, s32 flags);

s32 PS5_SYSV_ABI sceNetPoolCreate(const char* name, s32 size, s32 flags);
s32 PS5_SYSV_ABI sceNetPoolDestroy(s32 pool_id);

s32 PS5_SYSV_ABI sceNetResolverCreate(const char* name, s32 pool_id, s32 flags);
s32 PS5_SYSV_ABI sceNetResolverStartNtoa(s32 resolver_id, const char* hostname, void* addr,
                                         s32 timeout, s32 retry, s32 flags);
s32 PS5_SYSV_ABI sceNetResolverStartNtoa6(s32 resolver_id, const char* hostname, void* addr,
                                          s32 timeout, s32 retry, s32 flags);
s32 PS5_SYSV_ABI sceNetResolverGetError(s32 resolver_id, s32* result);
s32 PS5_SYSV_ABI sceNetResolverAbort(s32 resolver_id, s32 flags);
s32 PS5_SYSV_ABI sceNetResolverDestroy(s32 resolver_id);

s32 PS5_SYSV_ABI sceNetEpollCreate(const char* name, s32 flags);
s32 PS5_SYSV_ABI sceNetEpollControl(s32 epoll_id, s32 op, s32 id, void* event);
s32 PS5_SYSV_ABI sceNetEpollWait(s32 epoll_id, void* events, s32 max_events, s32 timeout);
s32 PS5_SYSV_ABI sceNetEpollAbort(s32 epoll_id, s32 flags);
s32 PS5_SYSV_ABI sceNetEpollDestroy(s32 epoll_id);

s32 PS5_SYSV_ABI sceNetSocket(const char* name, s32 family, s32 type, s32 protocol);

// No pools, resolvers or epolls, as before the game.
void Reset();

void RegisterLib(HleModuleDefinition& module);

} // namespace Libraries::Net
