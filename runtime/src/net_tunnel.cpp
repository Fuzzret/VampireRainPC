// Internet play tunnel: see net_tunnel.h.
//
// Wire format (big-endian), one game packet or message per UDP datagram:
//   0  "VRN1"
//   4  u8  type: 1 game data, 2 request, 3 reply, 4 hello (keeps routers' doors open)
//   5  u8  flags: 1 = forwarded (by a host or relay; never forwarded again)
//   6  u16 sender's game port
//   8  u32 sender's virtual address
//   12 u32 receiver's virtual address (FFFFFFFF = everyone)
//   16 u16 receiver's game port
//   18 u16 (zero)
//   20 u32 password check (0 = no password)
//   24 u32 sequence number (a reply carries its request's)
//   28 payload
#include "net_tunnel.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <deque>
#include <map>
#include <mutex>
#include <random>
#include <set>
#include <thread>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#include <objbase.h>
#include <oleauto.h>
#pragma comment(lib, "ws2_32.lib")
#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "oleaut32.lib")
#if __has_include(<natupnp.h>)
#include <natupnp.h>
#define VR_HAVE_NATUPNP_H 1
#endif
using Socket = SOCKET;
#ifndef SIO_UDP_CONNRESET
#define SIO_UDP_CONNRESET _WSAIOW(IOC_VENDOR, 12)
#endif
#else
#include <arpa/inet.h>
#include <netdb.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>
using Socket = int;
#define INVALID_SOCKET (-1)
#define closesocket close
#endif

namespace tunnel
{
    namespace
    {
        using Clock = std::chrono::steady_clock;
        using namespace std::chrono_literals;

        enum : uint8_t { kData = 1, kRequest = 2, kReply = 3, kHello = 4 };
        enum : uint8_t { kForwarded = 1 };
        constexpr size_t kHeader = 28;
        constexpr size_t kMaxPayload = 1400;   // the game's packets are smaller
        constexpr size_t kQueueLimit = 512;    // packets waiting on one game port
        constexpr size_t kMaxSenders = 256;    // addresses and players remembered
        constexpr auto kKeepAlive = 3s;        // hello to everyone this often
        constexpr auto kForget = 60s;          // silence after which a player is gone

        // An internet address and port, both in network byte order.
        struct Endpoint
        {
            uint32_t ip = 0;
            uint16_t port = 0;
            uint64_t Key() const { return (uint64_t(ip) << 16) | port; }
            bool operator==(const Endpoint& o) const { return ip == o.ip && port == o.port; }
            sockaddr_in Addr() const
            {
                sockaddr_in a = {};
                a.sin_family = AF_INET;
                a.sin_addr.s_addr = ip;
                a.sin_port = port;
                return a;
            }
            std::string Str() const
            {
                char b[32];
                uint32_t h = ntohl(ip);
                snprintf(b, sizeof(b), "%u.%u.%u.%u:%u", h >> 24, (h >> 16) & 255, (h >> 8) & 255, h & 255, ntohs(port));
                return b;
            }
        };

        // Where a player (virtual address) was last heard from.
        struct Peer
        {
            Endpoint at;
            Clock::time_point seen;
            bool direct = false;   // straight from them, not through a host or relay
        };
        struct Packet
        {
            uint32_t from;
            uint16_t fromPort;
            std::vector<uint8_t> data;
        };
        struct PortQueue
        {
            std::deque<Packet> packets;
        };
        struct Pending
        {
            Clock::time_point sent;
            size_t max = 1;
            std::vector<Reply> replies;
        };

        std::mutex g_mutex;
        std::condition_variable g_cv;
        Config g_config;
        bool g_running = false;
        Socket g_socket = INVALID_SOCKET;
        uint16_t g_port = 0;
        uint32_t g_self = 0;
        uint32_t g_key = 0;
        std::atomic<uint32_t> g_seq{ 1 };
        std::map<uint32_t, Peer> g_peers;                 // by virtual address
        std::map<uint64_t, std::pair<Endpoint, Clock::time_point>> g_links; // endpoints heard from
        std::vector<Endpoint> g_hubs;                     // the join addresses, resolved
        std::vector<bool> g_hubResolved;
        std::map<uint16_t, PortQueue> g_ports;
        uint16_t g_nextEphemeral = 49152;
        std::map<uint32_t, Pending*> g_pending;           // by sequence number
        std::deque<uint64_t> g_recentOrder;               // broadcasts already handled
        std::set<uint64_t> g_recent;
        RequestHandler g_handler;
        std::string g_error, g_publicAddress, g_upnp;
        bool g_warnedPassword = false;
        int g_playersLogged = 0;          // arrivals written to the log

        void Log(const char* fmt, ...)
        {
            char buf[512];
            va_list ap;
            va_start(ap, fmt);
            vsnprintf(buf, sizeof(buf), fmt, ap);
            va_end(ap);
            if (g_config.log)
                g_config.log(buf);
            else
                fprintf(stderr, "%s\n", buf);
        }

        std::string VirtualStr(uint32_t v)
        {
            if (v == kBroadcast)
                return "everyone";
            char b[20];
            snprintf(b, sizeof(b), "%u.%u.%u.%u", v >> 24, (v >> 16) & 255, (v >> 8) & 255, v & 255);
            return b;
        }

        void Put16(uint8_t* p, uint16_t v) { p[0] = uint8_t(v >> 8); p[1] = uint8_t(v); }
        void Put32(uint8_t* p, uint32_t v) { p[0] = uint8_t(v >> 24); p[1] = uint8_t(v >> 16); p[2] = uint8_t(v >> 8); p[3] = uint8_t(v); }
        uint16_t Get16(const uint8_t* p) { return uint16_t((p[0] << 8) | p[1]); }
        uint32_t Get32(const uint8_t* p) { return (uint32_t(p[0]) << 24) | (uint32_t(p[1]) << 16) | (uint32_t(p[2]) << 8) | p[3]; }

        uint32_t PasswordKey(const std::string& password)
        {
            if (password.empty())
                return 0;
            uint32_t h = 2166136261u; // FNV-1a
            for (char c : "VampireRain:" + password)
            {
                h ^= uint8_t(c);
                h *= 16777619u;
            }
            return h ? h : 1;
        }

        std::vector<uint8_t> Make(uint8_t type, uint8_t flags, uint16_t fromPort, uint32_t from, uint32_t to, uint16_t toPort,
                                  uint32_t seq, const void* payload, size_t size)
        {
            std::vector<uint8_t> p(kHeader + size);
            memcpy(p.data(), "VRN1", 4);
            p[4] = type;
            p[5] = flags;
            Put16(&p[6], fromPort);
            Put32(&p[8], from);
            Put32(&p[12], to);
            Put16(&p[16], toPort);
            Put32(&p[20], g_key);
            Put32(&p[24], seq);
            if (size)
                memcpy(p.data() + kHeader, payload, size);
            return p;
        }

        void SendRaw(const std::vector<uint8_t>& p, const Endpoint& to)
        {
            sockaddr_in a = to.Addr();
            sendto(g_socket, reinterpret_cast<const char*>(p.data()), int(p.size()), 0, reinterpret_cast<sockaddr*>(&a), sizeof(a));
        }

        // Everyone this copy can reach directly: endpoints heard from lately,
        // and the join addresses. Lock held.
        std::vector<Endpoint> Everyone(const Endpoint* except)
        {
            std::vector<Endpoint> out;
            auto add = [&](const Endpoint& e) {
                if (except && e == *except)
                    return;
                for (auto& o : out)
                    if (o == e)
                        return;
                out.push_back(e);
            };
            auto now = Clock::now();
            for (auto& [k, l] : g_links)
                if (now - l.second < kForget)
                    add(l.first);
            for (size_t i = 0; i < g_hubs.size(); i++)
                if (g_hubResolved[i])
                    add(g_hubs[i]);
            return out;
        }

        // Where to send a packet for one player. Lock held.
        std::vector<Endpoint> RouteTo(uint32_t to)
        {
            auto it = g_peers.find(to);
            if (it != g_peers.end())
                return { it->second.at };
            // Not heard from yet: ask the hosts or relays we joined to pass it on.
            std::vector<Endpoint> out;
            for (size_t i = 0; i < g_hubs.size(); i++)
                if (g_hubResolved[i])
                    out.push_back(g_hubs[i]);
            return out;
        }

        // Anyone can send packets with made-up senders, so only so many are
        // remembered: the one quiet for longest makes room. Real players
        // send every few seconds. Lock held.
        template <class Map, class Seen>
        void MakeRoom(Map& map, const typename Map::key_type& adding, Seen seen)
        {
            if (map.size() < kMaxSenders || map.count(adding))
                return;
            auto oldest = map.begin();
            for (auto it = map.begin(); it != map.end(); ++it)
                if (seen(it->second) < seen(oldest->second))
                    oldest = it;
            map.erase(oldest);
        }

        // True the first time a broadcast packet is seen (it can arrive by two paths).
        // Lock held.
        bool FirstSighting(uint32_t from, uint32_t seq)
        {
            uint64_t k = (uint64_t(from) << 32) | seq;
            if (!g_recent.insert(k).second)
                return false;
            g_recentOrder.push_back(k);
            if (g_recentOrder.size() > 2048)
            {
                g_recent.erase(g_recentOrder.front());
                g_recentOrder.pop_front();
            }
            return true;
        }

        bool ParseAddress(const std::string& text, std::string& host, uint16_t& port)
        {
            host = text;
            port = kDefaultPort;
            auto colon = text.rfind(':');
            if (colon != std::string::npos)
            {
                host = text.substr(0, colon);
                unsigned long p = strtoul(text.c_str() + colon + 1, nullptr, 10);
                if (p == 0 || p > 65535)
                    return false;
                port = uint16_t(p);
            }
            return !host.empty();
        }

        // Looks up the join addresses that haven't been found yet (DNS can
        // take a while, so this runs on the tunnel's own thread).
        void ResolveHubs()
        {
            std::vector<std::pair<size_t, std::string>> todo;
            {
                std::lock_guard lock(g_mutex);
                for (size_t i = 0; i < g_hubs.size(); i++)
                    if (!g_hubResolved[i])
                        todo.push_back({ i, g_config.join[i] });
            }
            for (auto& [i, text] : todo)
            {
                std::string host;
                uint16_t port;
                if (!ParseAddress(text, host, port))
                {
                    Log("[internet] '%s' isn't an address (expected name or IP, optionally :port)", text.c_str());
                    continue;
                }
                addrinfo hints = {}, *res = nullptr;
                hints.ai_family = AF_INET;
                hints.ai_socktype = SOCK_DGRAM;
                if (getaddrinfo(host.c_str(), nullptr, &hints, &res) != 0 || !res)
                {
                    Log("[internet] couldn't find '%s' (will try again)", host.c_str());
                    continue;
                }
                Endpoint e;
                e.ip = reinterpret_cast<sockaddr_in*>(res->ai_addr)->sin_addr.s_addr;
                e.port = htons(port);
                freeaddrinfo(res);
                std::lock_guard lock(g_mutex);
                g_hubs[i] = e;
                g_hubResolved[i] = true;
                Log("[internet] joining %s (%s)", text.c_str(), e.Str().c_str());
            }
        }

        void Deliver(uint32_t from, uint16_t fromPort, uint16_t toPort, const uint8_t* data, size_t size)
        {
            auto it = g_ports.find(toPort);
            if (it == g_ports.end())
                return;
            if (it->second.packets.size() >= kQueueLimit)
                it->second.packets.pop_front();
            it->second.packets.push_back({ from, fromPort, std::vector<uint8_t>(data, data + size) });
            g_cv.notify_all();
        }

        void Handle(const uint8_t* p, size_t n, const Endpoint& at)
        {
            if (n < kHeader || memcmp(p, "VRN1", 4) != 0)
                return;
            uint8_t type = p[4], flags = p[5];
            uint16_t fromPort = Get16(p + 6), toPort = Get16(p + 16);
            uint32_t from = Get32(p + 8), to = Get32(p + 12), key = Get32(p + 20), seq = Get32(p + 24);
            const uint8_t* payload = p + kHeader;
            size_t size = n - kHeader;
            // No sender makes bigger ones, and receivers have room for no more.
            if (size > kMaxPayload)
                return;
            bool forwarded = (flags & kForwarded) != 0;

            std::unique_lock lock(g_mutex);
            if (key != g_key)
            {
                if (!g_warnedPassword)
                {
                    g_warnedPassword = true;
                    Log("[internet] ignoring packets from %s: different password", at.Str().c_str());
                }
                return;
            }
            if (from == g_self)
            {
                if (type != kHello)
                    Log("[internet] another player at %s has this copy's virtual address; restart one of them", at.Str().c_str());
                return;
            }
            auto now = Clock::now();
            MakeRoom(g_links, at.Key(), [](const auto& l) { return l.second; });
            g_links[at.Key()] = { at, now };
            if (from)
            {
                MakeRoom(g_peers, from, [](const Peer& p) { return p.seen; });
                auto [it, added] = g_peers.try_emplace(from);
                Peer& peer = it->second;
                // Keep a direct path over a relayed one while it's in use.
                if (added || !forwarded || !peer.direct || now - peer.seen > 10s)
                {
                    if (added && g_playersLogged++ < 200)
                        Log("[internet] player %s is at %s%s", VirtualStr(from).c_str(), at.Str().c_str(), forwarded ? " (relayed)" : "");
                    peer.at = at;
                    peer.direct = !forwarded;
                }
                peer.seen = now;
            }

            bool everyone = to == kBroadcast;
            // (Requests aren't checked: one sent again keeps its number, and the
            // asker drops a second answer from the same player.)
            if (everyone && type == kData && !FirstSighting(from, seq))
                return;

            // Pass it on: a broadcast to everyone else we can reach, a packet
            // for someone else to them. Forwarded packets stop there.
            if (!forwarded && (type == kData || type == kRequest || type == kReply))
            {
                std::vector<Endpoint> targets;
                if (everyone && type != kReply)
                    targets = Everyone(&at);
                else if (!everyone && to && to != g_self)
                {
                    auto it = g_peers.find(to);
                    if (it != g_peers.end() && !(it->second.at == at))
                        targets.push_back(it->second.at);
                }
                if (!targets.empty())
                {
                    std::vector<uint8_t> copy(p, p + n);
                    copy[5] |= kForwarded;
                    for (auto& t : targets)
                        SendRaw(copy, t);
                }
            }

            bool forMe = everyone || to == g_self;
            switch (type)
            {
            case kData:
                if (forMe)
                    Deliver(from, fromPort, toPort, payload, size);
                break;
            case kRequest:
                if (forMe && g_handler)
                {
                    RequestHandler handler = g_handler;
                    lock.unlock();
                    std::vector<uint8_t> reply = handler(payload, size);
                    if (!reply.empty() && reply.size() <= kMaxPayload)
                        SendRaw(Make(kReply, 0, 0, g_self, from, 0, seq, reply.data(), reply.size()), at);
                }
                break;
            case kReply:
                if (to == g_self)
                {
                    auto it = g_pending.find(seq);
                    if (it != g_pending.end())
                    {
                        Pending& pend = *it->second;
                        Reply r;
                        r.from = from;
                        r.milliseconds = uint32_t(std::chrono::duration_cast<std::chrono::milliseconds>(now - pend.sent).count());
                        r.data.assign(payload, payload + size);
                        pend.replies.push_back(std::move(r));
                        g_cv.notify_all();
                    }
                }
                break;
            default:
                break;
            }
        }

        void KeepAlive()
        {
            std::lock_guard lock(g_mutex);
            auto now = Clock::now();
            for (auto it = g_links.begin(); it != g_links.end();)
                it = now - it->second.second > kForget ? g_links.erase(it) : std::next(it);
            for (auto it = g_peers.begin(); it != g_peers.end();)
            {
                if (now - it->second.seen > kForget)
                {
                    Log("[internet] player %s left (not heard from for a minute)", VirtualStr(it->first).c_str());
                    it = g_peers.erase(it);
                }
                else
                    ++it;
            }
            auto hello = Make(kHello, 0, 0, g_self, 0, 0, g_seq++, nullptr, 0);
            for (auto& e : Everyone(nullptr))
                SendRaw(hello, e);
        }

        void ReceiveLoop()
        {
            ResolveHubs();
            std::vector<uint8_t> buf(65536);
            auto lastHello = Clock::time_point{}, lastResolve = Clock::now();
            for (;;)
            {
                sockaddr_in from = {};
#ifdef _WIN32
                int fl = sizeof(from);
#else
                socklen_t fl = sizeof(from);
#endif
                int r = recvfrom(g_socket, reinterpret_cast<char*>(buf.data()), int(buf.size()), 0, reinterpret_cast<sockaddr*>(&from), &fl);
                if (r > 0)
                {
                    Endpoint at;
                    at.ip = from.sin_addr.s_addr;
                    at.port = from.sin_port;
                    Handle(buf.data(), size_t(r), at);
                }
                auto now = Clock::now();
                if (now - lastHello >= kKeepAlive)
                {
                    lastHello = now;
                    KeepAlive();
                }
                if (now - lastResolve >= 30s)
                {
                    lastResolve = now;
                    ResolveHubs();
                }
            }
        }

#ifdef _WIN32
        // This PC's address on the local network (network byte order), for
        // the router's port forwarding.
        uint32_t LanAddress()
        {
            // The address the PC would use to reach the internet; nothing is sent.
            Socket s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
            uint32_t ip = 0;
            if (s != INVALID_SOCKET)
            {
                sockaddr_in a = {};
                a.sin_family = AF_INET;
                a.sin_port = htons(53);
                a.sin_addr.s_addr = htonl(0x08080808);
                if (connect(s, reinterpret_cast<sockaddr*>(&a), sizeof(a)) == 0)
                {
                    sockaddr_in me = {};
#ifdef _WIN32
                    int l = sizeof(me);
#else
                    socklen_t l = sizeof(me);
#endif
                    if (getsockname(s, reinterpret_cast<sockaddr*>(&me), &l) == 0)
                        ip = me.sin_addr.s_addr;
                }
                closesocket(s);
            }
            return ip;
        }

        // ---- UPnP: ask the router to forward the port to this PC ----
#ifdef VR_HAVE_NATUPNP_H
        using NatApi = IUPnPNAT;
        using MappingList = IStaticPortMappingCollection;
        using Mapping = IStaticPortMapping;
        const CLSID kNatClass = __uuidof(UPnPNAT);
        const IID kNatInterface = __uuidof(IUPnPNAT);
#else
        // natupnp.h (Windows SDK) isn't in every toolchain; these are its
        // declarations, in its order.
        struct Mapping : IDispatch
        {
            virtual HRESULT STDMETHODCALLTYPE get_ExternalIPAddress(BSTR*) = 0;
            virtual HRESULT STDMETHODCALLTYPE get_ExternalPort(long*) = 0;
            virtual HRESULT STDMETHODCALLTYPE get_InternalPort(long*) = 0;
            virtual HRESULT STDMETHODCALLTYPE get_Protocol(BSTR*) = 0;
            virtual HRESULT STDMETHODCALLTYPE get_InternalClient(BSTR*) = 0;
            virtual HRESULT STDMETHODCALLTYPE get_Enabled(VARIANT_BOOL*) = 0;
            virtual HRESULT STDMETHODCALLTYPE get_Description(BSTR*) = 0;
            virtual HRESULT STDMETHODCALLTYPE EditInternalClient(BSTR) = 0;
            virtual HRESULT STDMETHODCALLTYPE Enable(VARIANT_BOOL) = 0;
            virtual HRESULT STDMETHODCALLTYPE EditDescription(BSTR) = 0;
            virtual HRESULT STDMETHODCALLTYPE EditInternalPort(long) = 0;
        };
        struct MappingList : IDispatch
        {
            virtual HRESULT STDMETHODCALLTYPE get__NewEnum(IUnknown**) = 0;
            virtual HRESULT STDMETHODCALLTYPE get_Item(long, BSTR, Mapping**) = 0;
            virtual HRESULT STDMETHODCALLTYPE get_Count(long*) = 0;
            virtual HRESULT STDMETHODCALLTYPE Remove(long, BSTR) = 0;
            virtual HRESULT STDMETHODCALLTYPE Add(long, BSTR, long, BSTR, VARIANT_BOOL, BSTR, Mapping**) = 0;
        };
        struct NatApi : IDispatch
        {
            virtual HRESULT STDMETHODCALLTYPE get_StaticPortMappingCollection(MappingList**) = 0;
            virtual HRESULT STDMETHODCALLTYPE get_DynamicPortMappingCollection(IUnknown**) = 0;
            virtual HRESULT STDMETHODCALLTYPE get_NATEventManager(IUnknown**) = 0;
        };
        const CLSID kNatClass = { 0xAE1E00AA, 0x3FD5, 0x403C, { 0x8A, 0x27, 0x2B, 0xBD, 0xC3, 0x0C, 0xD0, 0xE1 } };
        const IID kNatInterface = { 0xB171C812, 0xCC76, 0x485A, { 0x94, 0xD8, 0xB6, 0xB3, 0xA2, 0x79, 0x4E, 0x99 } };
#endif

        std::string Narrow(BSTR s)
        {
            std::string out;
            for (; s && *s; s++)
                out += *s < 128 ? char(*s) : '?';
            return out;
        }

        void SetUpnp(const std::string& what, const std::string& publicIp = {})
        {
            std::lock_guard lock(g_mutex);
            g_upnp = what;
            if (!publicIp.empty())
                g_publicAddress = publicIp;
        }

        void OpenRouterPort(uint16_t port)
        {
            CoInitializeEx(nullptr, COINIT_MULTITHREADED);
            uint32_t lan = LanAddress();
            char lanText[20] = {};
            uint32_t h = ntohl(lan);
            snprintf(lanText, sizeof(lanText), "%u.%u.%u.%u", h >> 24, (h >> 16) & 255, (h >> 8) & 255, h & 255);
            NatApi* nat = nullptr;
            MappingList* list = nullptr;
            Mapping* mapping = nullptr;
            if (!lan || FAILED(CoCreateInstance(kNatClass, nullptr, CLSCTX_INPROC_SERVER, kNatInterface, reinterpret_cast<void**>(&nat))) || !nat)
            {
                SetUpnp("Windows couldn't ask the router (UPnP unavailable)");
                Log("[internet] UPnP: not available on this PC");
                return;
            }
            // Slow (the router is found by search): a few seconds.
            if (FAILED(nat->get_StaticPortMappingCollection(&list)) || !list)
            {
                SetUpnp("the router didn't answer (UPnP may be off in its settings)");
                Log("[internet] UPnP: no router answered; forward UDP port %u to %s by hand", port, lanText);
                nat->Release();
                return;
            }
            BSTR proto = SysAllocString(L"UDP");
            wchar_t wide[20];
            for (int i = 0; i < 20; i++)
                wide[i] = wchar_t(lanText[i]);
            BSTR client = SysAllocString(wide);
            BSTR desc = SysAllocString(L"Vampire Rain");
            HRESULT hr = list->Add(port, proto, port, client, VARIANT_TRUE, desc, &mapping);
            if (FAILED(hr) || !mapping)
            {
                // Already forwarded: fine if it's to this PC.
                mapping = nullptr;
                if (SUCCEEDED(list->get_Item(port, proto, &mapping)) && mapping)
                {
                    BSTR who = nullptr;
                    mapping->get_InternalClient(&who);
                    bool mine = Narrow(who) == lanText;
                    SysFreeString(who);
                    if (!mine)
                    {
                        SetUpnp("the router already sends this port to another device");
                        Log("[internet] UPnP: UDP port %u is already forwarded to another device; choose another port", port);
                        mapping->Release();
                        mapping = nullptr;
                    }
                }
                else
                {
                    SetUpnp("the router refused to open the port");
                    Log("[internet] UPnP: the router refused to forward UDP port %u", port);
                }
            }
            if (mapping)
            {
                BSTR ext = nullptr;
                mapping->get_ExternalIPAddress(&ext);
                std::string ip = Narrow(ext);
                SysFreeString(ext);
                SetUpnp("port opened on the router", ip);
                Log("[internet] UPnP: the router forwards UDP port %u to this PC; internet address %s", port, ip.empty() ? "unknown" : ip.c_str());
                mapping->Release();
            }
            SysFreeString(proto);
            SysFreeString(client);
            SysFreeString(desc);
            list->Release();
            nat->Release();
        }
#endif
    }

    std::vector<std::string> SplitAddressList(const std::string& s)
    {
        std::vector<std::string> out;
        std::string cur;
        for (char c : s + ",")
        {
            if (c == ',' || c == ' ' || c == ';' || c == '\t')
            {
                if (!cur.empty())
                    out.push_back(cur);
                cur.clear();
            }
            else
                cur += c;
        }
        return out;
    }

    bool Start(const Config& config)
    {
        std::lock_guard lock(g_mutex);
        if (g_running)
            return true;
        g_config = config;
#ifdef _WIN32
        WSADATA wsa;
        WSAStartup(MAKEWORD(2, 2), &wsa);
#endif
        g_key = PasswordKey(config.password);
        std::mt19937 rng(std::random_device{}() ^ uint32_t(Clock::now().time_since_epoch().count()));
        g_self = config.virtualAddress;
        while (!g_self)
        {
            uint32_t v = 0x0A000000u | (rng() & 0x00FFFFFFu);
            if ((v & 0xFF) != 0 && (v & 0xFF) != 0xFF)
                g_self = v;
        }
        g_socket = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
        if (g_socket == INVALID_SOCKET)
        {
            g_error = "couldn't create a network socket";
            Log("[internet] %s", g_error.c_str());
            return false;
        }
        int bufSize = 1 << 20;
        setsockopt(g_socket, SOL_SOCKET, SO_RCVBUF, reinterpret_cast<const char*>(&bufSize), sizeof(bufSize));
#ifdef _WIN32
        // Without this, a packet to a player who has left makes the next
        // receive fail (Windows reports the "port unreachable" reply).
        BOOL off = FALSE;
        DWORD bytes = 0;
        WSAIoctl(g_socket, SIO_UDP_CONNRESET, &off, sizeof(off), nullptr, 0, &bytes, nullptr, nullptr);
        DWORD timeout = 250;
#else
        timeval timeout = { 0, 250000 };
#endif
        setsockopt(g_socket, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&timeout), sizeof(timeout));
        sockaddr_in a = {};
        a.sin_family = AF_INET;
        a.sin_port = htons(config.port);
        a.sin_addr.s_addr = INADDR_ANY;
        if (bind(g_socket, reinterpret_cast<sockaddr*>(&a), sizeof(a)) != 0)
        {
            char b[128];
            snprintf(b, sizeof(b), "UDP port %u is in use by another program", config.port);
            g_error = b;
            Log("[internet] %s; internet play is off", b);
            closesocket(g_socket);
            g_socket = INVALID_SOCKET;
            return false;
        }
        sockaddr_in bound = {};
#ifdef _WIN32
        int bl = sizeof(bound);
#else
        socklen_t bl = sizeof(bound);
#endif
        getsockname(g_socket, reinterpret_cast<sockaddr*>(&bound), &bl);
        g_port = ntohs(bound.sin_port);
        g_hubs.assign(config.join.size(), Endpoint{});
        g_hubResolved.assign(config.join.size(), false);
        g_running = true;
        g_error.clear();
        Log("[internet] listening on UDP port %u as player %s%s", g_port, VirtualStr(g_self).c_str(), g_key ? " (with a password)" : "");
        // Plain IP addresses right away; names are looked up on the tunnel's thread.
        for (size_t i = 0; i < config.join.size(); i++)
        {
            std::string host;
            uint16_t port;
            in_addr ip = {};
            if (ParseAddress(config.join[i], host, port) && inet_pton(AF_INET, host.c_str(), &ip) == 1)
            {
                g_hubs[i].ip = ip.s_addr;
                g_hubs[i].port = htons(port);
                g_hubResolved[i] = true;
                Log("[internet] joining %s", g_hubs[i].Str().c_str());
            }
        }
        std::thread(ReceiveLoop).detach();
#ifdef _WIN32
        if (config.upnp)
        {
            g_upnp = "asking the router...";
            uint16_t port = g_port;
            std::thread([port] { OpenRouterPort(port); }).detach();
        }
#endif
        return true;
    }

    bool Running()
    {
        std::lock_guard lock(g_mutex);
        return g_running;
    }

    uint32_t LocalAddress()
    {
        std::lock_guard lock(g_mutex);
        return g_self;
    }

    bool Bind(uint16_t& port)
    {
        std::lock_guard lock(g_mutex);
        if (!port)
        {
            for (int i = 0; i < 16384 && !port; i++)
            {
                uint16_t p = g_nextEphemeral;
                g_nextEphemeral = g_nextEphemeral == 65535 ? 49152 : uint16_t(g_nextEphemeral + 1);
                if (!g_ports.count(p))
                    port = p;
            }
            if (!port)
                return false;
        }
        else if (g_ports.count(port))
            return false;
        g_ports[port];
        return true;
    }

    void Unbind(uint16_t port)
    {
        std::lock_guard lock(g_mutex);
        g_ports.erase(port);
        g_cv.notify_all();
    }

    bool SendTo(uint16_t fromPort, uint32_t to, uint16_t toPort, const void* data, size_t size)
    {
        if (size > kMaxPayload)
            return false;
        std::lock_guard lock(g_mutex);
        if (!g_running)
            return false;
        if (to == g_self)
        {
            Deliver(g_self, fromPort, toPort, static_cast<const uint8_t*>(data), size);
            return true;
        }
        auto p = Make(kData, 0, fromPort, g_self, to, toPort, g_seq++, data, size);
        auto targets = to == kBroadcast ? Everyone(nullptr) : RouteTo(to);
        for (auto& t : targets)
            SendRaw(p, t);
        return to == kBroadcast || !targets.empty();
    }

    int RecvFrom(uint16_t port, void* buffer, size_t capacity, uint32_t& from, uint16_t& fromPort, int timeoutMs)
    {
        std::unique_lock lock(g_mutex);
        auto deadline = Clock::now() + std::chrono::milliseconds(std::max(timeoutMs, 0));
        for (;;)
        {
            auto it = g_ports.find(port);
            if (it == g_ports.end())
                return -1;
            auto& q = it->second.packets;
            if (!q.empty())
            {
                Packet pk = std::move(q.front());
                q.pop_front();
                size_t n = std::min(capacity, pk.data.size());
                if (n)
                    memcpy(buffer, pk.data.data(), n);
                from = pk.from;
                fromPort = pk.fromPort;
                return int(n);
            }
            if (timeoutMs == 0)
                return -1;
            if (timeoutMs < 0)
                g_cv.wait(lock);
            else if (g_cv.wait_until(lock, deadline) == std::cv_status::timeout)
                timeoutMs = 0; // one last look
        }
    }

    size_t NextSize(uint16_t port)
    {
        std::lock_guard lock(g_mutex);
        auto it = g_ports.find(port);
        return it == g_ports.end() || it->second.packets.empty() ? 0 : it->second.packets.front().data.size();
    }

    void SetRequestHandler(RequestHandler handler)
    {
        std::lock_guard lock(g_mutex);
        g_handler = std::move(handler);
    }

    std::vector<Reply> Request(uint32_t to, const std::vector<uint8_t>& data, int timeoutMs, size_t maxReplies)
    {
        std::unique_lock lock(g_mutex);
        if (!g_running || data.size() > kMaxPayload)
            return {};
        uint32_t seq = g_seq++;
        Pending pend;
        pend.sent = Clock::now();
        pend.max = std::max<size_t>(maxReplies, 1);
        g_pending[seq] = &pend;
        auto p = Make(kRequest, 0, 0, g_self, to, 0, seq, data.data(), data.size());
        for (auto& t : to == kBroadcast ? Everyone(nullptr) : RouteTo(to))
            SendRaw(p, t);
        // A second copy halfway, in case the first was lost.
        auto half = pend.sent + std::chrono::milliseconds(timeoutMs / 2);
        auto deadline = pend.sent + std::chrono::milliseconds(timeoutMs);
        bool resent = false;
        while (pend.replies.size() < pend.max)
        {
            auto until = resent ? deadline : half;
            if (g_cv.wait_until(lock, until) == std::cv_status::timeout)
            {
                if (resent)
                    break;
                resent = true;
                if (pend.replies.empty())
                    for (auto& t : to == kBroadcast ? Everyone(nullptr) : RouteTo(to))
                        SendRaw(p, t);
            }
        }
        g_pending.erase(seq);
        // The same player can answer twice (the resent copy, or two paths).
        std::vector<Reply> out;
        for (auto& r : pend.replies)
        {
            bool dup = false;
            for (auto& o : out)
                dup |= o.from == r.from;
            if (!dup)
                out.push_back(std::move(r));
        }
        return out;
    }

    Status GetStatus()
    {
        std::lock_guard lock(g_mutex);
        Status s;
        s.running = g_running;
        s.port = g_port;
        s.error = g_error;
        s.publicAddress = g_publicAddress;
        s.upnp = g_upnp;
        auto now = Clock::now();
        for (auto& [v, p] : g_peers)
            if (now - p.seen < kForget)
                s.players++;
        return s;
    }
}
