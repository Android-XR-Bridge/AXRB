// Sockets (through the system-call layer's, on the host's), name
// resolution with the host's resolver, poll/select/epoll/eventfd.

#include "../platform/sockets.h"  // before windows.h

#include "libc.h"

#include "../linux_sockets.h"
#include "../log.h"
#include "../platform/text.h"

#include <algorithm>

#ifndef _WIN32
#include <arpa/inet.h>
#endif

namespace axrb::hle::libc {
using namespace linux_abi;

namespace {

constexpr int kGuestInet6 = 10;

// bionic's struct addrinfo (LP64).
struct GuestAddrinfo {
    int32_t flags, family, socktype, protocol;
    uint32_t addrlen;
    uint32_t pad;
    uint64_t canonname;
    uint64_t addr;
    uint64_t next;
};
static_assert(sizeof(GuestAddrinfo) == 48);

int host_family(int guest) { return guest == kGuestInet6 ? AF_INET6 : guest; }
int guest_family(int host) { return host == AF_INET6 ? kGuestInet6 : host; }

int gai_error(int error) {
#ifndef _WIN32
    switch (error) {
        case 0: return 0;
        case EAI_NONAME: return 8;
        case EAI_AGAIN: return 2;
        case EAI_FAMILY: return 5;
        case EAI_MEMORY: return 6;
        case EAI_SERVICE: return 9;
        case EAI_SOCKTYPE: return 10;
        case EAI_BADFLAGS: return 3;
        default: return 4;
    }
#else
    switch (error) {
        case 0: return 0;
        case WSAHOST_NOT_FOUND: case WSANO_DATA: return 8;  // EAI_NONAME
        case WSATRY_AGAIN: return 2;                        // EAI_AGAIN
        case WSANO_RECOVERY: return 4;                      // EAI_FAIL
        case WSAEAFNOSUPPORT: return 5;                     // EAI_FAMILY
        case WSA_NOT_ENOUGH_MEMORY: return 6;               // EAI_MEMORY
        case WSATYPE_NOT_FOUND: return 9;                   // EAI_SERVICE
        case WSAESOCKTNOSUPPORT: return 10;                 // EAI_SOCKTYPE
        case WSAEINVAL: return 3;                           // EAI_BADFLAGS
        default: return 4;
    }
#endif
}

// A guest copy of a sockaddr (family renumbered), in guest memory.
uint64_t guest_sockaddr(const sockaddr* sa, size_t len) {
    auto* copy = static_cast<uint8_t*>(gcalloc(1, len < 16 ? 16 : len));
    std::memcpy(copy, sa, len);
    *reinterpret_cast<uint16_t*>(copy) = static_cast<uint16_t>(guest_family(sa->sa_family));
    return reinterpret_cast<uint64_t>(copy);
}

// Android's numbers for the flags, which are Windows' as well, and the host's.
int host_flags(int guest) {
    static constexpr int kFlags[][2] = {{0x1, AI_PASSIVE}, {0x2, AI_CANONNAME}, {0x4, AI_NUMERICHOST}, {0x8, AI_NUMERICSERV},
                                        {0x100, AI_ALL}, {0x400, AI_ADDRCONFIG}, {0x800, AI_V4MAPPED}};
    int host = 0;
    for (const auto& [android, here] : kFlags)
        if (guest & android) host |= here;
    return host;
}

bool is_number(const char* node) {
    uint8_t address[16];
    return node && (inet_pton(AF_INET, node, address) == 1 || inet_pton(AF_INET6, node, address) == 1);
}

struct Entry {
    const addrinfo* from;
    int type, protocol;
};

// Android gives an entry for each kind of socket an address can be used with,
// datagrams first, unless the hints say which, and always with the protocol
// (bionic's explore[] and android_getaddrinfofornetcontext()). Windows leaves
// open what the hints do; Linux has another order and adds raw sockets. The
// order of the addresses stays, so the first one is the same.
std::vector<Entry> as_on_android(const std::vector<addrinfo*>& found, const char* node, int type, int protocol) {
    std::vector<Entry> kinds, entries;
    for (const Entry& kind : {Entry{nullptr, SOCK_DGRAM, IPPROTO_UDP}, Entry{nullptr, SOCK_STREAM, IPPROTO_TCP}}) {
        // A service may exist for one of them only: then the host says so.
        const auto has = [&](const addrinfo* a) { return !a->ai_socktype || a->ai_socktype == kind.type; };
        if (linux_sockets && (!type || type == kind.type) && (!protocol || protocol == kind.protocol) && std::any_of(found.begin(), found.end(), has))
            kinds.push_back(kind);
    }
    if (kinds.empty()) {
        for (const addrinfo* a : found) entries.push_back({a, a->ai_socktype, a->ai_protocol});
        return entries;
    }
    std::vector<const addrinfo*> addresses;
    for (const addrinfo* a : found)
        if (a->ai_socktype == found.front()->ai_socktype) addresses.push_back(a);  // (Linux has each once per kind)
    // Without a name, one address after the other; for a name, one kind after the other.
    const size_t count = addresses.size() * kinds.size();
    for (size_t i = 0; i < count; ++i) {
        const Entry& kind = node ? kinds[i / addresses.size()] : kinds[i % kinds.size()];
        entries.push_back({node ? addresses[i % addresses.size()] : addresses[i / kinds.size()], kind.type, kind.protocol});
    }
    return entries;
}

int getaddrinfo_(const char* node, const char* service, const GuestAddrinfo* hints, uint64_t* result) {
    addrinfo host_hints{}, *list = nullptr;
    if (hints) {
        host_hints.ai_flags = host_flags(hints->flags);
        host_hints.ai_family = host_family(hints->family);
        host_hints.ai_socktype = hints->socktype;
        host_hints.ai_protocol = hints->protocol;
    }
    // Android's hosts file gives "localhost" 127.0.0.1 alone, and servers on it
    // listen there; Windows puts ::1 first. (It stays, as the second choice.)
    // The file does not depend on the network, where Windows leaves out what
    // AI_ADDRCONFIG finds no address for, and the canonical name is its own.
    const bool localhost = os::g_linux_loopback && node && compare_no_case(node, "localhost") == 0;
    const bool names = localhost && (host_hints.ai_flags & AI_CANONNAME);
    if (localhost) host_hints.ai_flags &= ~(AI_ADDRCONFIG | AI_CANONNAME);
    const int r = ::getaddrinfo(node, service, hints ? &host_hints : nullptr, &list);
    if (r != 0) return gai_error(r);
    GuestAddrinfo* first = nullptr;
    GuestAddrinfo** tail = &first;
    std::vector<addrinfo*> found;
    for (addrinfo* a = list; a; a = a->ai_next) found.push_back(a);
    if (localhost) std::stable_partition(found.begin(), found.end(), [](const addrinfo* a) { return a->ai_family == AF_INET; });
    for (const auto& [a, type, protocol] : as_on_android(found, node, host_hints.ai_socktype, host_hints.ai_protocol)) {
        if (a->ai_family != AF_INET && a->ai_family != AF_INET6) continue;
        auto* g = static_cast<GuestAddrinfo*>(gcalloc(1, sizeof(GuestAddrinfo)));
        g->flags = a->ai_flags;
        g->family = guest_family(a->ai_family);
        g->socktype = type;
        g->protocol = protocol;
        g->addrlen = static_cast<uint32_t>(a->ai_addrlen);
        g->addr = guest_sockaddr(a->ai_addr, a->ai_addrlen);
        const char* name = names && a == found.front() ? "localhost" : a->ai_canonname;
        if (name && linux_sockets && is_number(node)) name = node;  // (Windows adds the port)
        if (name) g->canonname = reinterpret_cast<uint64_t>(gstrdup(name));
        *tail = g;
        tail = reinterpret_cast<GuestAddrinfo**>(&g->next);
    }
    ::freeaddrinfo(list);
    if (!first) return 8;
    *result = reinterpret_cast<uint64_t>(first);
    return 0;
}

int getaddrinfo_for_network_(uint64_t, const char* node, const char* service, const GuestAddrinfo* hints, uint64_t* result) {
    return getaddrinfo_(node, service, hints, result);
}

void freeaddrinfo_(GuestAddrinfo* a) {
    while (a) {
        auto* next = reinterpret_cast<GuestAddrinfo*>(a->next);
        gfree(reinterpret_cast<void*>(a->addr));
        gfree(reinterpret_cast<void*>(a->canonname));
        gfree(a);
        a = next;
    }
}

const char* gai_strerror_(int e) {
    static const char* const texts[] = {"Success", "Address family for hostname not supported", "Temporary failure in name resolution",
                                        "Invalid value for ai_flags", "Non-recoverable failure in name resolution",
                                        "ai_family not supported", "Memory allocation failure", "No address associated with hostname",
                                        "hostname nor servname provided, or not known", "servname not supported for ai_socktype",
                                        "ai_socktype not supported", "System error"};
    static uint64_t guest[12] = {};
    if (!guest[0])
        for (int i = 0; i < 12; ++i) {
            guest[i] = guest_static(std::strlen(texts[i]) + 1, 1);
            std::memcpy(reinterpret_cast<void*>(guest[i]), texts[i], std::strlen(texts[i]) + 1);
        }
    return reinterpret_cast<const char*>(guest[e >= 0 && e < 12 ? e : 4]);
}

int getnameinfo_(const uint8_t* sa, uint32_t salen, char* host, uint32_t hostlen, char* serv, uint32_t servlen, int flags) {
    sockaddr_storage copy{};
    std::memcpy(&copy, sa, std::min<size_t>(salen, sizeof copy));
    os::set_address_family(copy, host_family(*reinterpret_cast<const uint16_t*>(sa)));
    const os::AddressLength len = copy.ss_family == AF_INET6 ? sizeof(sockaddr_in6) : sizeof(sockaddr_in);
    const int r = ::getnameinfo(reinterpret_cast<sockaddr*>(&copy), len, host, hostlen, serv, servlen, flags);
    return r ? gai_error(r) : 0;
}

// struct hostent (LP64): name, aliases, addrtype, length, addr_list.
struct GuestHostent {
    uint64_t name, aliases;
    int32_t addrtype, length;
    uint64_t addr_list;
};
uint64_t hostent_from(const char* name, int family) {
    thread_local GuestHostent* h = nullptr;
    if (!h) h = static_cast<GuestHostent*>(gcalloc(1, sizeof(GuestHostent)));
    addrinfo hints{}, *list = nullptr;
    hints.ai_family = family == kGuestInet6 ? AF_INET6 : AF_INET;
    if (::getaddrinfo(name, nullptr, &hints, &list) != 0 || !list) {
        *reinterpret_cast<int*>(guest_static(4, 4)) = 1;
        return 0;
    }
    const size_t length = hints.ai_family == AF_INET6 ? 16 : 4;
    size_t count = 0;
    for (addrinfo* a = list; a; a = a->ai_next) ++count;
    auto* addrs = static_cast<uint64_t*>(gcalloc(count + 1, 8));
    size_t i = 0;
    for (addrinfo* a = list; a; a = a->ai_next) {
        auto* bytes = static_cast<uint8_t*>(gmalloc(length));
        if (length == 4) std::memcpy(bytes, &reinterpret_cast<sockaddr_in*>(a->ai_addr)->sin_addr, 4);
        else std::memcpy(bytes, &reinterpret_cast<sockaddr_in6*>(a->ai_addr)->sin6_addr, 16);
        addrs[i++] = reinterpret_cast<uint64_t>(bytes);
    }
    ::freeaddrinfo(list);
    h->name = reinterpret_cast<uint64_t>(gstrdup(name));
    h->aliases = reinterpret_cast<uint64_t>(gcalloc(1, 8));
    h->addrtype = family == kGuestInet6 ? kGuestInet6 : AF_INET;
    h->length = static_cast<int32_t>(length);
    h->addr_list = reinterpret_cast<uint64_t>(addrs);
    return reinterpret_cast<uint64_t>(h);
}
uint64_t gethostbyname_(const char* name) { return hostent_from(name, AF_INET); }
uint64_t gethostbyname2_(const char* name, int family) { return hostent_from(name, family); }
int gethostbyname_r_(const char* name, GuestHostent* out, char*, size_t, uint64_t* result, int* error) {
    const uint64_t h = hostent_from(name, AF_INET);
    *result = 0;
    if (!h) {
        if (error) *error = 1;  // HOST_NOT_FOUND
        return 0;
    }
    *out = *reinterpret_cast<GuestHostent*>(h);
    *result = reinterpret_cast<uint64_t>(out);
    return 0;
}
uint64_t gethostbyaddr_(const void* addr, uint32_t len, int family) {
    char text[64];
    if (!::inet_ntop(host_family(family), addr, text, sizeof text)) return 0;
    return hostent_from(text, family);
}
int gethostbyaddr_r_(const void* addr, uint32_t len, int family, GuestHostent* out, char*, size_t, uint64_t* result, int* error) {
    const uint64_t h = gethostbyaddr_(addr, len, family);
    *result = 0;
    if (!h) {
        if (error) *error = 1;
        return 0;
    }
    *out = *reinterpret_cast<GuestHostent*>(h);
    *result = reinterpret_cast<uint64_t>(out);
    return 0;
}
uint64_t get_h_errno_() { return guest_static(4, 4); }
const char* hstrerror_(int) { return gai_strerror_(8); }
uint64_t getservbyname_(const char*, const char*) { return 0; }
uint64_t getservbyport_(int, const char*) { return 0; }

uint32_t inet_addr_(const char* text) {
    in_addr a{};
    return ::inet_pton(AF_INET, text, &a) == 1 ? a.s_addr : INADDR_NONE;
}
int inet_aton_(const char* text, uint32_t* out) {
    in_addr a{};
    if (::inet_pton(AF_INET, text, &a) != 1) return 0;
    *out = a.s_addr;
    return 1;
}
char* inet_ntoa_(uint32_t addr) {
    thread_local char* buffer = nullptr;
    if (!buffer) buffer = static_cast<char*>(gmalloc(16));
    in_addr a;
    a.s_addr = addr;
    ::inet_ntop(AF_INET, &a, buffer, 16);
    return buffer;
}
const char* inet_ntop_(int family, const void* addr, char* out, uint32_t size) {
    if (!::inet_ntop(host_family(family), addr, out, size)) {
        set_errno(ENOSPC_);
        return nullptr;
    }
    return out;
}
int inet_pton_(int family, const char* text, void* out) {
    if (family != AF_INET && family != kGuestInet6) {
        set_errno(EAFNOSUPPORT_);
        return -1;
    }
    return ::inet_pton(host_family(family), text, out);
}

unsigned if_nametoindex_(const char* name) { return std::strcmp(name, "lo") == 0 ? 1 : std::strcmp(name, "wlan0") == 0 ? 2 : 0; }
char* if_indextoname_(unsigned index, char* out) {
    if (index == 1) std::memcpy(out, "lo", 3);
    else if (index == 2) std::memcpy(out, "wlan0", 6);
    else {
        set_errno(ENXIO_);
        return nullptr;
    }
    return out;
}
struct GuestIfNameIndex {
    uint32_t index, pad;
    uint64_t name;
};
uint64_t if_nameindex_() {
    auto* list = static_cast<GuestIfNameIndex*>(gcalloc(3, sizeof(GuestIfNameIndex)));
    list[0] = {1, 0, reinterpret_cast<uint64_t>(gstrdup("lo"))};
    list[1] = {2, 0, reinterpret_cast<uint64_t>(gstrdup("wlan0"))};
    return reinterpret_cast<uint64_t>(list);
}
void if_freenameindex_(GuestIfNameIndex* list) {
    for (GuestIfNameIndex* p = list; p && p->index; ++p) gfree(reinterpret_cast<void*>(p->name));
    gfree(list);
}

// struct ifaddrs (LP64): next, name, flags, addr, netmask, broadaddr, data.
struct GuestIfaddrs {
    uint64_t next, name;
    uint32_t flags, pad;
    uint64_t addr, netmask, broadaddr, data;
};
uint64_t make_ifaddr(const char* name, uint32_t flags, uint32_t address, uint32_t mask, uint64_t next) {
    auto* entry = static_cast<GuestIfaddrs*>(gcalloc(1, sizeof(GuestIfaddrs)));
    entry->next = next;
    entry->name = reinterpret_cast<uint64_t>(gstrdup(name));
    entry->flags = flags;
    auto sa = [](uint32_t a) {
        auto* s = static_cast<uint8_t*>(gcalloc(1, 16));
        *reinterpret_cast<uint16_t*>(s) = AF_INET;
        std::memcpy(s + 4, &a, 4);
        return reinterpret_cast<uint64_t>(s);
    };
    entry->addr = sa(address);
    entry->netmask = sa(mask);
    return reinterpret_cast<uint64_t>(entry);
}
int getifaddrs_(uint64_t* out) {
    // Loopback, plus the host's first connected IPv4 address as wlan0.
    uint64_t list = 0;
    uint32_t address, mask;
    if (os::primary_interface(address, mask)) list = make_ifaddr("wlan0", 0x1043 /* UP BROADCAST RUNNING MULTICAST */, address, mask, 0);
    list = make_ifaddr("lo", 0x49 /* UP LOOPBACK RUNNING */, htonl(INADDR_LOOPBACK), htonl(0xff000000u), list);
    *out = list;
    return 0;
}
void freeifaddrs_(GuestIfaddrs* list) {
    while (list) {
        auto* next = reinterpret_cast<GuestIfaddrs*>(list->next);
        gfree(reinterpret_cast<void*>(list->name));
        gfree(reinterpret_cast<void*>(list->addr));
        gfree(reinterpret_cast<void*>(list->netmask));
        gfree(list);
        list = next;
    }
}

// --- socket calls ----------------------------------------------------------------

i64 send_(int fd, u64 buf, u64 len, int flags) { return sys_restarting(206, static_cast<u64>(static_cast<i64>(fd)), buf, len, static_cast<u64>(flags), 0, 0); }
i64 recv_(int fd, u64 buf, u64 len, int flags) { return sys_restarting(207, static_cast<u64>(static_cast<i64>(fd)), buf, len, static_cast<u64>(flags), 0, 0); }
int accept_(int fd, u64 addr, u64 len) { return static_cast<int>(sys_restarting(242, static_cast<u64>(static_cast<i64>(fd)), addr, len, 0)); }

// Interrupted by a signal whose handler has SA_RESTART it goes on waiting. Made
// again, the call would find the socket busy connecting, so this waits for the
// outcome, which SO_ERROR has. SO_SNDTIMEO counts for it as for sending.
int connect_(int fd, u64 addr, unsigned len) {
    const u64 file = static_cast<u64>(static_cast<i64>(fd));
    i64 r = sys_raw(203, file, addr, len);
    while (r == -EINTR_ && restarts_after_signal(self(), 206, file, 0, 0)) {
        deliver_signals_now(self());
        kpollfd wait{fd, POLLOUT_, 0};
        r = sys_raw(73, reinterpret_cast<u64>(&wait), 1, 0, 0, 8);
        if (r <= 0) continue;
        int32_t error = 0;
        uint32_t size = sizeof error;
        r = sys_raw(209, file, SOL_SOCKET_, SO_ERROR_, reinterpret_cast<u64>(&error), reinterpret_cast<u64>(&size));
        if (!r) r = -error;
    }
    if (r < 0) set_errno(static_cast<int>(-r));
    return r < 0 ? -1 : 0;
}

int poll_(u64 fds, u64 count, int timeout) {
    int64_t ts[2];
    u64 tsp = 0;
    if (timeout >= 0) {
        ts[0] = timeout / 1000;
        ts[1] = (timeout % 1000) * 1000000ll;
        tsp = reinterpret_cast<u64>(ts);
    }
    return static_cast<int>(sys(73, fds, count, tsp, 0, 8));
}
int poll_chk_(u64 fds, u64 count, int timeout, u64) { return poll_(fds, count, timeout); }
// The timeout of ppoll and pselect. With no time to wait and nothing ready,
// Linux still runs the handler of a pending signal that `mask` unblocks, and
// reports EINTR. The system-call layer looks for signals only where it waits,
// so such a call waits, for a nanosecond.
u64 timeout_for_signals(u64 ts, u64 mask) {
    static const int64_t shortest[2] = {0, 1};
    const auto* time = reinterpret_cast<const int64_t*>(ts);
    if (!time || !mask || time[0] || time[1]) return ts;
    const bool ready = self().pending.load() & ~*reinterpret_cast<const uint64_t*>(mask);
    return ready ? reinterpret_cast<u64>(shortest) : ts;
}
int ppoll_(u64 fds, u64 count, u64 ts, u64 mask) {
    return static_cast<int>(sys(73, fds, count, timeout_for_signals(ts, mask), mask, 8));
}
int select_(int n, u64 r, u64 w, u64 e, const int64_t* tv) {
    int64_t ts[2];
    u64 tsp = 0;
    if (tv) {
        ts[0] = tv[0];
        ts[1] = tv[1] * 1000;
        tsp = reinterpret_cast<u64>(ts);
    }
    return static_cast<int>(sys(72, static_cast<u64>(n), r, w, e, tsp, 0));
}
int pselect_(int n, u64 r, u64 w, u64 e, u64 ts, u64 mask) {
    uint64_t data[2] = {mask, 8};
    return static_cast<int>(sys(72, static_cast<u64>(n), r, w, e, timeout_for_signals(ts, mask), mask ? reinterpret_cast<u64>(data) : 0));
}
int epoll_create_(int size) {
    if (size <= 0) {
        set_errno(EINVAL_);
        return -1;
    }
    return static_cast<int>(sys(20, 0));
}
int epoll_wait_(int fd, u64 events, int max, int timeout) {
    return static_cast<int>(sys(22, static_cast<u64>(static_cast<i64>(fd)), events, static_cast<u64>(max), static_cast<u64>(static_cast<i64>(timeout)), 0, 8));
}
int epoll_pwait_(int fd, u64 events, int max, int timeout, u64 mask) {
    return static_cast<int>(sys(22, static_cast<u64>(static_cast<i64>(fd)), events, static_cast<u64>(max), static_cast<u64>(static_cast<i64>(timeout)), mask, 8));
}
int eventfd_(unsigned value, int flags) { return static_cast<int>(sys(19, value, static_cast<u64>(flags))); }
int eventfd_read_(int fd, uint64_t* value) {
    return sys_restarting(63, static_cast<u64>(static_cast<i64>(fd)), reinterpret_cast<u64>(value), 8) == 8 ? 0 : -1;
}
int eventfd_write_(int fd, uint64_t value) {
    return sys_restarting(64, static_cast<u64>(static_cast<i64>(fd)), reinterpret_cast<u64>(&value), 8) == 8 ? 0 : -1;
}
uint64_t cmsg_nxthdr_(const uint64_t* msg, const uint64_t* cmsg) {
    // struct msghdr (LP64): name, namelen, iov, iovlen, control, controllen, flags.
    const uint64_t control = msg[4], controllen = msg[5];
    const uint64_t len = cmsg[0];
    const uint64_t next = reinterpret_cast<uint64_t>(cmsg) + ((len + 7) & ~7ull);
    if (next + 16 > control + controllen) return 0;
    return next;
}

}  // namespace

void register_libc_net(HostLibrary& lib) {
    lib.fn<&getaddrinfo_>("getaddrinfo");
    host_library("libandroid.so").fn<&getaddrinfo_for_network_>("android_getaddrinfofornetwork");
    lib.fn<&freeaddrinfo_>("freeaddrinfo");
    lib.fn<&gai_strerror_>("gai_strerror");
    lib.fn<&getnameinfo_>("getnameinfo");
    lib.fn<&gethostbyname_>("gethostbyname");
    lib.fn<&gethostbyname2_>("gethostbyname2");
    lib.fn<&gethostbyname_r_>("gethostbyname_r");
    lib.fn<&gethostbyaddr_>("gethostbyaddr");
    lib.fn<&gethostbyaddr_r_>("gethostbyaddr_r");
    lib.fn<&get_h_errno_>("__get_h_errno");
    lib.fn<&hstrerror_>("hstrerror");
    lib.fn<&getservbyname_>("getservbyname");
    lib.fn<&getservbyport_>("getservbyport");
    lib.fn<&inet_addr_>("inet_addr");
    lib.fn<&inet_aton_>("inet_aton");
    lib.fn<&inet_ntoa_>("inet_ntoa");
    lib.fn<&inet_ntop_>("inet_ntop");
    lib.fn<&inet_pton_>("inet_pton");
    lib.fn<&if_nametoindex_>("if_nametoindex");
    lib.fn<&if_indextoname_>("if_indextoname");
    lib.fn<&if_nameindex_>("if_nameindex");
    lib.fn<&if_freenameindex_>("if_freenameindex");
    lib.fn<&getifaddrs_>("getifaddrs");
    lib.fn<&freeifaddrs_>("freeifaddrs");
    syscall_export<198, int, int, int, int>(lib, "socket");
    syscall_export<199, int, int, int, int, u64>(lib, "socketpair");
    syscall_export<200, int, int, u64, unsigned>(lib, "bind");
    syscall_export<201, int, int, int>(lib, "listen");
    lib.fn<&accept_>("accept");
    syscall_export<242, int, int, u64, u64, int>(lib, "accept4");
    lib.fn<&connect_>("connect", HostCallMode::RunLoop);
    syscall_export<204, int, int, u64, u64>(lib, "getsockname");
    syscall_export<205, int, int, u64, u64>(lib, "getpeername");
    syscall_export<206, i64, int, u64, u64, int, u64, unsigned>(lib, "sendto");
    syscall_export<207, i64, int, u64, u64, int, u64, u64>(lib, "recvfrom");
    syscall_export<207, i64, int, u64, u64, int, u64, u64>(lib, "__recvfrom_chk");
    lib.fn<&send_>("send");
    lib.fn<&recv_>("recv");
    syscall_export<208, int, int, int, int, u64, unsigned>(lib, "setsockopt");
    syscall_export<209, int, int, int, int, u64, u64>(lib, "getsockopt");
    syscall_export<210, int, int, int>(lib, "shutdown");
    syscall_export<211, i64, int, u64, int>(lib, "sendmsg");
    syscall_export<212, i64, int, u64, int>(lib, "recvmsg");
    syscall_export<243, int, int, u64, unsigned, int, u64>(lib, "recvmmsg");
    syscall_export<269, int, int, u64, unsigned, int>(lib, "sendmmsg");
    lib.fn<&cmsg_nxthdr_>("__cmsg_nxthdr");
    lib.fn<&poll_>("poll");
    lib.fn<&poll_chk_>("__poll_chk");
    lib.fn<&ppoll_>("ppoll");
    lib.fn<&ppoll_>("ppoll64");
    lib.fn<&select_>("select");
    lib.fn<&pselect_>("pselect");
    lib.fn<&epoll_create_>("epoll_create");
    syscall_export<20, int, int>(lib, "epoll_create1");
    syscall_export<21, int, int, int, int, u64>(lib, "epoll_ctl");
    lib.fn<&epoll_wait_>("epoll_wait");
    lib.fn<&epoll_pwait_>("epoll_pwait");
    lib.fn<&eventfd_>("eventfd");
    lib.fn<&eventfd_read_>("eventfd_read");
    lib.fn<&eventfd_write_>("eventfd_write");
}

}  // namespace axrb::hle::libc
