/*
 * ctl - Tiny portable UDP control client for live_platform (compiles with tcc in ~5 ms).
 * Usage: ./ctl [--port <N>] <command...>
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <netinet/in.h>
#include <arpa/inet.h>

static void print_usage(FILE *fp) {
    fprintf(fp,
        "ctl - UDP control client for live_platform (127.0.0.1)\n"
        "USAGE:\n"
        "  ./ctl [--port <port>] <command...>\n"
        "  ./ctl --usage | --help\n"
        "EXAMPLES:\n"
        "  ./ctl help\n"
        "  ./ctl ping\n"
        "  ./ctl reload\n"
        "  ./ctl eval 'sb_cstr(out, \"counter=\"); sb_s64(out, st->counter);'\n"
        "  ./ctl screenshot /tmp/frame.png\n"
        "  ./ctl dump state\n"
        "  ./ctl dump layout text\n"
        "  ./ctl warnings\n");
}

int main(int argc, char **argv) {
    int port = 9876;
    int arg_start = 1;
    if (argc < 2) { print_usage(stderr); return 2; }

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--help") == 0 || strcmp(argv[i], "--usage") == 0 || strcmp(argv[i], "-h") == 0) {
            print_usage(stdout);
            return 0;
        } else if (strcmp(argv[i], "--port") == 0 && i + 1 < argc) {
            port = atoi(argv[++i]);
            arg_start = i + 1;
        } else {
            arg_start = i;
            break;
        }
    }
    if (arg_start >= argc) { print_usage(stderr); return 2; }

    char msg[60000];
    size_t len = 0;
    for (int i = arg_start; i < argc; i++) {
        if (i > arg_start && len + 1 < sizeof(msg)) msg[len++] = ' ';
        size_t n = strlen(argv[i]);
        if (len + n + 1 >= sizeof(msg)) n = sizeof(msg) - 1 - len;
        memcpy(msg + len, argv[i], n);
        len += n;
    }
    msg[len] = '\0';

    int fd = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (fd < 0) { perror("socket"); return 1; }
    struct timeval tv = { 2, 0 };
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));

    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family      = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port        = htons((uint16_t)port);

    if (sendto(fd, msg, len, 0, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
        perror("sendto");
        close(fd);
        return 1;
    }

    static char reply[65536];
    ssize_t got = recvfrom(fd, reply, sizeof(reply) - 1, 0, NULL, NULL);
    close(fd);
    if (got < 0) {
        fprintf(stderr, "ERR timeout port=%d hint=\"is live_platform running on 127.0.0.1:%d?\"\n", port, port);
        return 1;
    }
    reply[got] = '\0';
    fputs(reply, stdout);
    return (strncmp(reply, "ERR", 3) == 0) ? 1 : 0;
}
