// Tests for the internet play tunnel (runtime/src/net_tunnel.cpp), without
// the game: each process is one player. tunnel_test.sh starts a few.
//
//   tunnel_test host  <port> <address or -> [password]  answers searches, echoes game packets
//   tunnel_test probe <port> <address> [password]  searches and checks the echo
//   tunnel_test join  <port> <address> [password]  the same, then waits for a broadcast
//                                                  from another player and answers it
//   tunnel_test shout <port> <address> [password]  joins, then broadcasts to everyone
#include "net_tunnel.h"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <thread>

using namespace std::chrono_literals;

int main(int argc, char** argv)
{
    if (argc < 3)
        return 2;
    std::string role = argv[1];
    tunnel::Config c;
    c.port = uint16_t(atoi(argv[2]));
    int next = 3;
    if (argc > next && strcmp(argv[next], "-"))
        c.join = tunnel::SplitAddressList(argv[next]);
    next++;
    if (argc > next)
        c.password = argv[next];
    c.log = [role](const std::string& s) { printf("[%s] %s\n", role.c_str(), s.c_str()); fflush(stdout); };
    if (!tunnel::Start(c))
        return 1;
    uint16_t gamePort = 1000;
    if (!tunnel::Bind(gamePort))
        return 1;
    char buf[2048];
    uint32_t from;
    uint16_t fromPort;
    if (role == "host")
    {
        tunnel::SetRequestHandler([](const uint8_t* d, size_t n) {
            std::string q(reinterpret_cast<const char*>(d), n);
            std::string a = q == "search" ? "session from host" : "";
            return std::vector<uint8_t>(a.begin(), a.end());
        });
        for (;;)
        {
            int n = tunnel::RecvFrom(gamePort, buf, sizeof(buf), from, fromPort, -1);
            if (n > 0)
                tunnel::SendTo(gamePort, from, fromPort, buf, size_t(n)); // echo
        }
    }
    // Joining players: find the host by searching.
    std::vector<tunnel::Reply> found;
    for (int i = 0; i < 10 && found.empty(); i++)
        found = tunnel::Request(tunnel::kBroadcast, { 's', 'e', 'a', 'r', 'c', 'h' }, 400, 8);
    if (found.size() != 1)
    {
        printf("[%s] FAIL: %zu search replies\n", role.c_str(), found.size());
        return 1;
    }
    printf("[%s] search: '%.*s' from %08X in %u ms\n", role.c_str(), int(found[0].data.size()), (const char*)found[0].data.data(),
           found[0].from, found[0].milliseconds);
    const char hello[] = "ping";
    tunnel::SendTo(gamePort, found[0].from, 1000, hello, 4);
    int n = tunnel::RecvFrom(gamePort, buf, sizeof(buf), from, fromPort, 2000);
    if (n != 4 || memcmp(buf, "ping", 4) || from != found[0].from || fromPort != 1000)
    {
        printf("[%s] FAIL: no echo\n", role.c_str());
        return 1;
    }
    printf("[%s] echo ok\n", role.c_str());
    if (role == "probe")
        return 0;
    if (role == "shout")
    {
        // Give the other player time to join, then broadcast a few times.
        for (int i = 0; i < 10; i++)
        {
            tunnel::SendTo(gamePort, tunnel::kBroadcast, 1000, "shout", 5);
            std::this_thread::sleep_for(300ms);
        }
        return 0;
    }
    for (int i = 0; i < 40; i++)
    {
        n = tunnel::RecvFrom(gamePort, buf, sizeof(buf), from, fromPort, 250);
        if (n == 5 && !memcmp(buf, "shout", 5))
        {
            printf("[%s] broadcast from %08X ok; replying to it directly\n", role.c_str(), from);
            // Reply to the other joiner: this goes through the host or relay.
            tunnel::SendTo(gamePort, from, fromPort, "back", 4);
            return 0;
        }
    }
    printf("[%s] FAIL: no broadcast from the other player\n", role.c_str());
    return 1;
}
