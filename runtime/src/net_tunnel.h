// Internet play: all of the game's network traffic carried over one UDP port.
//
// On a LAN the game's packets go straight to the other PCs, and lobbies are
// found by broadcast. Over the internet neither works: routers drop
// broadcasts, and a PC behind a home router can only be reached on a port
// that has been forwarded to it (or that it has just sent from). So with
// internet play on, every copy of the game opens a single UDP port, the
// tunnel, and wraps each packet the game sends in a small header saying which
// player and which of the game's ports it is from and for.
//
// - Players get virtual addresses (10.x.y.z) instead of their real ones. The
//   game sees only these, in its XNADDRs and as the sender of each packet,
//   the way a real Xbox only ever sees Xbox Live's stand-in addresses.
// - Each copy learns where a virtual address really is from the packets it
//   receives (the address they came from, after any router in between).
// - Joining: a player gives the address of a friend's game (or of a relay,
//   below). Session searches and QoS probes go there as requests.
// - Relaying: a copy forwards packets for players it knows to players who
//   don't know them yet. Everyone who joined a host can reach each other
//   through the host, so only the host needs an open port.
// - A relay (tools/relay) is the same tunnel with no game attached: hosts and
//   players all join the relay, so nobody needs to open a port except
//   whoever runs it.
// - An optional password keeps other people's packets out: copies only
//   accept packets made with the same password.
//
// This file knows nothing about the game or guest memory, so the relay and
// tests can use it on their own.
#pragma once
#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace tunnel
{
    constexpr uint16_t kDefaultPort = 3078;
    constexpr uint32_t kBroadcast = 0xFFFFFFFFu;

    struct Config
    {
        uint16_t port = kDefaultPort;   // UDP port to listen on (0 = any free port)
        std::vector<std::string> join;  // "name", "name:port", "1.2.3.4" or "1.2.3.4:port" (IPv4)
        std::string password;           // empty = none
        bool upnp = false;              // ask the router to forward `port` (Windows)
        uint32_t virtualAddress = 0;    // 0 = pick one (host byte order, 10.x.y.z)
        std::function<void(const std::string&)> log; // where to write messages
    };

    // Splits "a, b c" style address lists (commas or spaces).
    std::vector<std::string> SplitAddressList(const std::string& s);

    // Opens the port and starts the receive thread. False if the port couldn't
    // be opened (Status().error says why).
    bool Start(const Config& config);
    bool Running();
    // This copy's virtual address (host byte order).
    uint32_t LocalAddress();

    // ---- The game's sockets, by local port ----
    // Claims a port; 0 picks a free one and writes it back. False if taken.
    bool Bind(uint16_t& port);
    // Releases a port and wakes anyone waiting on it.
    void Unbind(uint16_t port);
    // Sends a packet from a local port to a virtual address (or kBroadcast:
    // every player this copy can reach).
    bool SendTo(uint16_t fromPort, uint32_t to, uint16_t toPort, const void* data, size_t size);
    // Takes the next packet for a port. Waits up to timeoutMs (0 = don't
    // wait, -1 = until one arrives or the port is released). Returns the
    // packet's size (cut to `capacity`), or -1 if there is none.
    int RecvFrom(uint16_t port, void* buffer, size_t capacity, uint32_t& from, uint16_t& fromPort, int timeoutMs);
    // Size of the next waiting packet (0 if none).
    size_t NextSize(uint16_t port);

    // ---- Requests (lobby searches and QoS probes) ----
    // Answers a request; an empty reply sends nothing back.
    using RequestHandler = std::function<std::vector<uint8_t>(const uint8_t* data, size_t size)>;
    void SetRequestHandler(RequestHandler handler);
    struct Reply
    {
        uint32_t from = 0;              // virtual address of whoever answered
        uint32_t milliseconds = 0;      // round trip
        std::vector<uint8_t> data;
    };
    // Sends a request to one player (or kBroadcast: everyone reachable, and
    // everyone they can reach) and collects replies for up to timeoutMs, or
    // until maxReplies have arrived.
    std::vector<Reply> Request(uint32_t to, const std::vector<uint8_t>& data, int timeoutMs, size_t maxReplies);

    struct Status
    {
        bool running = false;
        uint16_t port = 0;
        size_t players = 0;             // other players heard from in the last minute
        std::string error;              // why it isn't running
        std::string publicAddress;      // router's internet address, from UPnP ("" if unknown)
        std::string upnp;               // what happened with UPnP ("" = not tried)
    };
    Status GetStatus();
}
