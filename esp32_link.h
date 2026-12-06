// esp32_link.h
// How the QNX "hw" process talks to the real ESP32 board.
//
// Path:  ESP32 --USB serial--> Windows laptop (dashboard.py bridge) --UDP--> QNX VM
//
// The bridge forwards every line the ESP32 prints, unchanged, as one UDP packet
// to QNX port 5006:
//     D,<seq>,<skin_c>,<air_c>,<mains>,<short_presses>,<long_presses>,<heater_permille>,<link_ok>
// We answer to whoever sent us the last packet (so no IP address is hard-coded):
//     H,<0..1000>   heater level      A,<alarm code>      N,<notice code>
// and the bridge writes those lines to the ESP32.
//
// Everything is non-blocking: if the laptop or the cable disappears, hw keeps
// running, marks the sensors as stale, and the safety monitor switches the
// heater off. The ESP32 ALSO switches the heater off by itself if it hears
// nothing for 1.5 s. Two independent layers.

#pragma once
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

struct Esp32Reading {
    long   seq = 0;
    double skin_c = -999.0;
    double air_c = -999.0;
    int    mains = 1;
    int    short_presses = 0;
    int    long_presses = 0;
    int    heater_permille = 0;  // what the ESP32 is really applying
    int    link_ok = 0;          // ESP32 says it hears our commands
};

struct Esp32Link {
    int         fd = -1;
    sockaddr_in peer{};
    bool        have_peer = false;
    Esp32Reading last;
    double      last_rx_s = -1.0;   // when the last valid reading arrived
    long        packets = 0;

    bool open(int port) {
        fd = socket(AF_INET, SOCK_DGRAM, 0);
        if (fd == -1) { std::perror("[HW] esp32 socket"); return false; }
        sockaddr_in me{};
        me.sin_family = AF_INET;
        me.sin_port = htons(static_cast<uint16_t>(port));
        me.sin_addr.s_addr = htonl(INADDR_ANY);
        if (bind(fd, reinterpret_cast<sockaddr*>(&me), sizeof(me)) == -1) {
            std::perror("[HW] esp32 bind");
            close(fd);
            fd = -1;
            return false;
        }
        int flags = fcntl(fd, F_GETFL, 0);
        fcntl(fd, F_SETFL, flags | O_NONBLOCK);
        return true;
    }

    static bool parse(const char* s, Esp32Reading& r) {
        if (s[0] != 'D' || s[1] != ',') return false;
        Esp32Reading x;
        int n = std::sscanf(s + 2, "%ld,%lf,%lf,%d,%d,%d,%d,%d",
                            &x.seq, &x.skin_c, &x.air_c, &x.mains,
                            &x.short_presses, &x.long_presses, &x.heater_permille, &x.link_ok);
        if (n != 8) return false;
        r = x;
        return true;
    }

    // Read every waiting packet; keep the newest valid reading.
    // Returns true if at least one new reading arrived.
    bool poll(double now) {
        if (fd == -1) return false;
        bool got = false;
        for (;;) {
            char buf[256];
            sockaddr_in from{};
            socklen_t len = sizeof(from);
            ssize_t n = recvfrom(fd, buf, sizeof(buf) - 1, 0, reinterpret_cast<sockaddr*>(&from), &len);
            if (n <= 0) break;   // EAGAIN: nothing more waiting
            buf[n] = '\0';
            ++packets;
            peer = from;
            have_peer = true;
            // a packet may hold one line (normally) or several
            char* save = nullptr;
            for (char* line = strtok_r(buf, "\r\n", &save); line; line = strtok_r(nullptr, "\r\n", &save)) {
                if (parse(line, last)) { got = true; last_rx_s = now; }
            }
        }
        return got;
    }

    void send_line(const char* text) {
        if (fd == -1 || !have_peer) return;
        sendto(fd, text, std::strlen(text), 0, reinterpret_cast<const sockaddr*>(&peer), sizeof(peer));
    }

    ~Esp32Link() { if (fd != -1) close(fd); }
};
