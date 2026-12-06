// telemetry.h
// Sends the incubator's live state to the dashboard on the laptop, as small
// JSON messages over UDP (one per 100 ms cycle).
//
// UDP is "fire and forget": if the dashboard is closed or the network is down,
// nothing here waits or fails. That's on purpose: a display must never be able
// to slow down or block the incubator.
//
// Default destination: 192.168.56.1:5005 (the Windows side of VirtualBox's
// host-only network). Override with environment variables DASH_IP / DASH_PORT.

#pragma once
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

struct Telemetry {
    int fd = -1;
    sockaddr_in dst{};

    bool open_default() {
        const char* ip   = std::getenv("DASH_IP");
        const char* port = std::getenv("DASH_PORT");
        if (ip == nullptr)   ip = "192.168.56.1";
        int p = port ? std::atoi(port) : 5005;

        fd = socket(AF_INET, SOCK_DGRAM, 0);
        if (fd == -1) { std::perror("[ADVISOR] telemetry socket"); return false; }
        std::memset(&dst, 0, sizeof(dst));
        dst.sin_family = AF_INET;
        dst.sin_port   = htons(static_cast<uint16_t>(p));
        if (inet_pton(AF_INET, ip, &dst.sin_addr) != 1) {
            std::printf("[ADVISOR] bad DASH_IP '%s'\n", ip);
            close(fd);
            fd = -1;
            return false;
        }
        std::printf("[ADVISOR] sending live data to dashboard at %s:%d (UDP)\n", ip, p);
        return true;
    }

    void send(const char* data, size_t len) {
        if (fd == -1) return;
        sendto(fd, data, len, 0, reinterpret_cast<const sockaddr*>(&dst), sizeof(dst));
    }

    ~Telemetry() { if (fd != -1) close(fd); }
};
