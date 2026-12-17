// swara_netctl - send one control command to swara_rtp_recv over TCP.
//
//   swara_netctl [--host 127.0.0.1] [--port 5005] START|STOP|STATS|QUIT
#include "cli.h"

#include <netdb.h>
#include <sys/socket.h>
#include <unistd.h>

#include <cerrno>
#include <cstring>
#include <iostream>
#include <string>

using namespace swara::net;

int main(int argc, char** argv)
{
    Cli cli(argc, argv);
    const std::string cmd = cli.positional();
    if (cmd != "START" && cmd != "STOP" && cmd != "STATS" && cmd != "QUIT") {
        std::cerr << "usage: swara_netctl [--host H] [--port P] START|STOP|STATS|QUIT\n";
        return 2;
    }
    addrinfo hints{}, *res = nullptr;
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    if (getaddrinfo(cli.str("host", "127.0.0.1").c_str(), cli.str("port", "5005").c_str(), &hints, &res) != 0) {
        std::cerr << "cannot resolve host\n";
        return 1;
    }
    int fd = socket(res->ai_family, res->ai_socktype, res->ai_protocol);
    if (fd < 0 || connect(fd, res->ai_addr, res->ai_addrlen) != 0) {
        std::cerr << "connect: " << std::strerror(errno) << "\n";
        freeaddrinfo(res);
        return 1;
    }
    freeaddrinfo(res);

    std::string line = cmd + "\n";
    if (send(fd, line.data(), line.size(), MSG_NOSIGNAL) < 0) {
        std::cerr << "send: " << std::strerror(errno) << "\n";
        return 1;
    }
    std::string reply;
    char buf[4096];
    while (reply.find('\n') == std::string::npos) {
        ssize_t n = recv(fd, buf, sizeof(buf), 0);
        if (n <= 0)
            break;
        reply.append(buf, (size_t)n);
    }
    close(fd);
    if (reply.empty()) {
        std::cerr << "no reply\n";
        return 1;
    }
    std::cout << reply;
    return 0;
}
