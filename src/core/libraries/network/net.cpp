// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-24  What the firmware's libSceHttp and Arkanoid - Eternal Battle import. Nothing goes
//               out, as on a console with no network: no name resolves and no socket opens.
//   2026-12-29  What the firmware's libSceHttp2 imports.

#include <bit>
#include <cstring>
#include <map>
#include <mutex>
#include <fmt/format.h>

#include "common/logging/log.h"
#include "core/libraries/libs.h"
#include "core/libraries/network/net.h"
#include "core/libraries/network/net_error.h"

namespace Libraries::Net {

enum class Kind { Pool, Resolver, Epoll };

struct Object {
    Kind kind;
    // A resolver's last result.
    s32 result = PROSPERO_OK;
};

static std::mutex g_mutex;
static std::map<s32, Object> g_objects;
static s32 g_next_id = 0;
static thread_local s32 g_net_errno = 0;

// Sets sce_net_errno to the error's, and returns the error.
static s32 Error(s32 error) {
    g_net_errno = error & 0xff;
    return error;
}

static s32 Create(Kind kind) {
    std::scoped_lock lock{g_mutex};
    g_objects.emplace(++g_next_id, Object{kind});
    return g_next_id;
}

// PROSPERO_OK if the id is an object of this kind. The mutex is held.
static s32 Check(s32 id, Kind kind) {
    const auto it = g_objects.find(id);
    return it != g_objects.end() && it->second.kind == kind ? PROSPERO_OK
                                                            : Error(PROSPERO_NET_ERROR_EBADF);
}

static s32 CheckLocked(s32 id, Kind kind) {
    std::scoped_lock lock{g_mutex};
    return Check(id, kind);
}

static s32 Destroy(s32 id, Kind kind) {
    std::scoped_lock lock{g_mutex};
    const s32 error = Check(id, kind);
    if (error == PROSPERO_OK) {
        g_objects.erase(id);
    }
    return error;
}

s32* PS5_SYSV_ABI sceNetErrnoLoc() {
    return &g_net_errno;
}

u16 PS5_SYSV_ABI sceNetHtons(u16 host16) {
    return static_cast<u16>(host16 << 8 | host16 >> 8);
}

u16 PS5_SYSV_ABI sceNetNtohs(u16 net16) {
    return sceNetHtons(net16);
}

u32 PS5_SYSV_ABI sceNetHtonl(u32 host32) {
    return std::byteswap(host32);
}

u32 PS5_SYSV_ABI sceNetNtohl(u32 net32) {
    return std::byteswap(net32);
}

u64 PS5_SYSV_ABI sceNetHtonll(u64 host64) {
    return std::byteswap(host64);
}

u64 PS5_SYSV_ABI sceNetNtohll(u64 net64) {
    return std::byteswap(net64);
}

const char* PS5_SYSV_ABI sceNetInetNtop(s32 af, const void* src, char* dst, u32 size) {
    if (src == nullptr || dst == nullptr) {
        Error(PROSPERO_NET_ERROR_EFAULT);
        return nullptr;
    }
    // TODO: IPv6.
    if (af != PROSPERO_NET_AF_INET) {
        Error(PROSPERO_NET_ERROR_EAFNOSUPPORT);
        return nullptr;
    }
    const auto* bytes = static_cast<const u8*>(src);
    const auto text = fmt::format("{}.{}.{}.{}", bytes[0], bytes[1], bytes[2], bytes[3]);
    if (size <= text.size()) {
        Error(PROSPERO_NET_ERROR_ENOSPC);
        return nullptr;
    }
    std::memcpy(dst, text.c_str(), text.size() + 1);
    return dst;
}

// 1 with the address, and 0 when the text isn't one: a.b.c.d, in decimal.
s32 PS5_SYSV_ABI sceNetInetPton(s32 af, const char* src, void* dst) {
    if (src == nullptr || dst == nullptr) {
        return Error(PROSPERO_NET_ERROR_EFAULT);
    }
    if (af != PROSPERO_NET_AF_INET) {
        return Error(PROSPERO_NET_ERROR_EAFNOSUPPORT);
    }
    u8 bytes[4]{};
    for (s32 i = 0; i < 4; i++) {
        u32 value = 0;
        s32 digits = 0;
        for (; *src >= '0' && *src <= '9'; src++) {
            // No leading zeros, as the BSDs have it.
            if (++digits > 1 && value == 0) {
                return 0;
            }
            value = value * 10 + static_cast<u32>(*src - '0');
            if (value > 255) {
                return 0;
            }
        }
        if (digits == 0 || *src != (i < 3 ? '.' : '\0')) {
            return 0;
        }
        bytes[i] = static_cast<u8>(value);
        src++;
    }
    std::memcpy(dst, bytes, sizeof(bytes));
    return 1;
}

s32 PS5_SYSV_ABI sceNetInetPtonEx(s32 af, const char* src, void* dst, s32 /* flags */) {
    return sceNetInetPton(af, src, dst);
}

s32 PS5_SYSV_ABI sceNetPoolCreate(const char* name, s32 size, s32 flags) {
    LOG_INFO(Lib_Net, "name = {}, size = {:#x}, flags = {:#x}", name ? name : "(null)", size,
             flags);
    if (size <= 0) {
        return Error(PROSPERO_NET_ERROR_EINVAL);
    }
    return Create(Kind::Pool);
}

s32 PS5_SYSV_ABI sceNetPoolDestroy(s32 pool_id) {
    LOG_INFO(Lib_Net, "pool_id = {}", pool_id);
    return Destroy(pool_id, Kind::Pool);
}

s32 PS5_SYSV_ABI sceNetResolverCreate(const char* name, s32 pool_id, s32 /* flags */) {
    LOG_DEBUG(Lib_Net, "name = {}, pool_id = {}", name ? name : "(null)", pool_id);
    return Create(Kind::Resolver);
}

s32 PS5_SYSV_ABI sceNetResolverStartNtoa(s32 resolver_id, const char* hostname, void* addr,
                                         s32 /* timeout */, s32 /* retry */, s32 /* flags */) {
    LOG_INFO(Lib_Net, "resolver_id = {}, hostname = {}: no network", resolver_id,
             hostname ? hostname : "(null)");
    std::scoped_lock lock{g_mutex};
    if (const s32 error = Check(resolver_id, Kind::Resolver); error != PROSPERO_OK) {
        return error;
    }
    if (hostname == nullptr || addr == nullptr) {
        return Error(PROSPERO_NET_ERROR_EINVAL);
    }
    g_objects.at(resolver_id).result = PROSPERO_NET_ERROR_RESOLVER_ENODNS;
    return Error(PROSPERO_NET_ERROR_RESOLVER_ENODNS);
}

// For addresses of IPv6 too, wherever they go: no name has one.
s32 PS5_SYSV_ABI sceNetResolverStartNtoa6(s32 resolver_id, const char* hostname, void* addr,
                                          s32 timeout, s32 retry, s32 flags) {
    return sceNetResolverStartNtoa(resolver_id, hostname, addr, timeout, retry, flags);
}

s32 PS5_SYSV_ABI sceNetResolverGetError(s32 resolver_id, s32* result) {
    if (result == nullptr) {
        return Error(PROSPERO_NET_ERROR_EINVAL);
    }
    std::scoped_lock lock{g_mutex};
    if (const s32 error = Check(resolver_id, Kind::Resolver); error != PROSPERO_OK) {
        return error;
    }
    *result = g_objects.at(resolver_id).result;
    return PROSPERO_OK;
}

s32 PS5_SYSV_ABI sceNetResolverAbort(s32 resolver_id, s32 /* flags */) {
    return CheckLocked(resolver_id, Kind::Resolver);
}

s32 PS5_SYSV_ABI sceNetResolverDestroy(s32 resolver_id) {
    LOG_DEBUG(Lib_Net, "resolver_id = {}", resolver_id);
    return Destroy(resolver_id, Kind::Resolver);
}

s32 PS5_SYSV_ABI sceNetEpollCreate(const char* name, s32 flags) {
    LOG_DEBUG(Lib_Net, "name = {}, flags = {:#x}", name ? name : "(null)", flags);
    return Create(Kind::Epoll);
}

s32 PS5_SYSV_ABI sceNetEpollControl(s32 epoll_id, s32 op, s32 id, void* /* event */) {
    LOG_DEBUG(Lib_Net, "epoll_id = {}, op = {}, id = {}", epoll_id, op, id);
    return CheckLocked(epoll_id, Kind::Epoll);
}

// Nothing it could wait for ever comes: it says so, as a wait would never end.
s32 PS5_SYSV_ABI sceNetEpollWait(s32 epoll_id, void* /* events */, s32 max_events, s32 timeout) {
    LOG_ERROR(Lib_Net, "epoll_id = {}, max_events = {}, timeout = {}: no network", epoll_id,
              max_events, timeout);
    const s32 error = CheckLocked(epoll_id, Kind::Epoll);
    return error != PROSPERO_OK ? error : Error(PROSPERO_NET_ERROR_ENETDOWN);
}

s32 PS5_SYSV_ABI sceNetEpollAbort(s32 epoll_id, s32 /* flags */) {
    return CheckLocked(epoll_id, Kind::Epoll);
}

s32 PS5_SYSV_ABI sceNetEpollDestroy(s32 epoll_id) {
    LOG_DEBUG(Lib_Net, "epoll_id = {}", epoll_id);
    return Destroy(epoll_id, Kind::Epoll);
}

s32 PS5_SYSV_ABI sceNetSocket(const char* name, s32 family, s32 type, s32 protocol) {
    LOG_INFO(Lib_Net, "name = {}, family = {}, type = {}, protocol = {}: no network",
             name ? name : "(null)", family, type, protocol);
    return Error(PROSPERO_NET_ERROR_ENETDOWN);
}

// The functions of a socket, which none is.
static s32 PS5_SYSV_ABI NoSocket(s32 socket_id) {
    LOG_DEBUG(Lib_Net, "socket_id = {}", socket_id);
    return Error(PROSPERO_NET_ERROR_EBADF);
}

void Reset() {
    std::scoped_lock lock{g_mutex};
    g_objects.clear();
    g_next_id = 0;
}

void RegisterLib(HleModuleDefinition& module) {
    auto& lib = module.AddLibrary("libSceNet", 1, "libSceNet");
    lib.Export<&sceNetErrnoLoc>("HQOwnfMGipQ");
    lib.Export<&sceNetHtons>("iWQWrwiSt8A");
    lib.Export<&sceNetNtohs>("Rbvt+5Y2iEw");
    lib.Export<&sceNetHtonl>("9T2pDF2Ryqg");
    lib.Export<&sceNetNtohl>("pQGpHYopAIY");
    lib.Export<&sceNetHtonll>("3CHi1K1wsCQ");
    lib.Export<&sceNetNtohll>("tOrRi-v3AOM");
    lib.Export<&sceNetInetNtop>("9vA2aW+CHuA");
    lib.Export<&sceNetInetPton>("8Kcp5d-q1Uo");
    lib.Export<&sceNetInetPtonEx>("Xn2TA2QhxHc");
    lib.Export<&sceNetPoolCreate>("dgJBaeJnGpo");
    lib.Export<&sceNetPoolDestroy>("K7RlrTkI-mw");
    lib.Export<&sceNetResolverCreate>("C4UgDHHPvdw");
    lib.Export<&sceNetResolverStartNtoa>("Nd91WaWmG2w");
    lib.Export<&sceNetResolverStartNtoa6>("zl35YNs9jnI");
    lib.Export<&sceNetResolverGetError>("J5i3hiLJMPk");
    lib.Export<&sceNetResolverAbort>("AzqoBha7js4");
    lib.Export<&sceNetResolverDestroy>("kJlYH5uMAWI");
    lib.Export<&sceNetEpollCreate>("SF47kB2MNTo");
    lib.Export<&sceNetEpollControl>("ZVw46bsasAk");
    lib.Export<&sceNetEpollWait>("drjIbDbA7UQ");
    lib.Export<&sceNetEpollAbort>("w21YgGGNtBk");
    lib.Export<&sceNetEpollDestroy>("Inp1lfL+Jdw");
    lib.Export<&sceNetSocket>("Q4qBuN-c0ZM");
    // sceNetSocketClose, sceNetSocketAbort, sceNetBind, sceNetConnect, sceNetSend, sceNetSendto,
    // sceNetRecv, sceNetRecvfrom, sceNetSetsockopt, sceNetGetsockopt, sceNetGetsockname,
    // sceNetGetSockInfo and sceNetGetSockInfo6.
    lib.Export<&NoSocket>("45ggEzakPJQ");
    lib.Export<&NoSocket>("zJGf8xjFnQE");
    lib.Export<&NoSocket>("bErx49PgxyY");
    lib.Export<&NoSocket>("OXXX4mUk3uk");
    lib.Export<&NoSocket>("beRjXBn-z+o");
    lib.Export<&NoSocket>("gvD1greCu0A");
    lib.Export<&NoSocket>("9wO9XrMsNhc");
    lib.Export<&NoSocket>("304ooNZxWDY");
    lib.Export<&NoSocket>("2mKX2Spso7I");
    lib.Export<&NoSocket>("xphrZusl78E");
    lib.Export<&NoSocket>("hoOAofhhRvE");
    lib.Export<&NoSocket>("hLuXdjHnhiI");
    lib.Export<&NoSocket>("Cidi9Y65mP8");
}

} // namespace Libraries::Net
