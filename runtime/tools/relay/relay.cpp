// Vampire Rain relay: lets players meet over the internet when nobody can
// open a port on their own router. Run it on any PC or server that can keep
// one UDP port open (forwarded on its router, or a rented server); every
// player, the host included, then enters this machine's address as the
// address to join. It only passes packets on; it needs no game files.
//
//   vr_relay [--port 3078] [--password secret] [--upnp]
//
// Builds on Windows with the runtime (VampireRainRelay.exe), or on its own
// anywhere with a C++20 compiler:
//   g++ -std=c++20 -O2 -pthread -I runtime/src runtime/src/net_tunnel.cpp runtime/tools/relay/relay.cpp -o vr_relay
#include "net_tunnel.h"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <thread>

int main(int argc, char** argv)
{
    tunnel::Config config;
    for (int i = 1; i < argc; i++)
    {
        auto next = [&](const char* what) -> const char* {
            if (i + 1 >= argc)
            {
                fprintf(stderr, "%s needs a value\n", what);
                exit(2);
            }
            return argv[++i];
        };
        if (!strcmp(argv[i], "--port"))
            config.port = uint16_t(atoi(next("--port")));
        else if (!strcmp(argv[i], "--password"))
            config.password = next("--password");
        else if (!strcmp(argv[i], "--upnp"))
            config.upnp = true;
        else
        {
            printf("Usage: %s [--port %u] [--password secret] [--upnp]\n"
                   "Passes Vampire Rain internet play packets between players.\n", argv[0], tunnel::kDefaultPort);
            return !strcmp(argv[i], "--help") ? 0 : 2;
        }
    }
    config.log = [](const std::string& line) {
        char t[32];
        time_t now = time(nullptr);
        strftime(t, sizeof(t), "%H:%M:%S", localtime(&now));
        printf("%s %s\n", t, line.c_str());
        fflush(stdout);
    };
    if (!tunnel::Start(config))
        return 1;
    // No game here: no handler, so requests are only passed on.
    printf("Relay running. Players enter this machine's address and port %u as the address to join.\n", tunnel::GetStatus().port);
    fflush(stdout);
    size_t last = size_t(-1);
    for (;;)
    {
        std::this_thread::sleep_for(std::chrono::seconds(5));
        auto s = tunnel::GetStatus();
        if (s.players != last)
        {
            last = s.players;
            config.log(std::to_string(s.players) + " player(s) connected");
        }
    }
}
