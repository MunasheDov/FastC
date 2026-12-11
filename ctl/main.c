/*
 * fastc ctl - UDP control client for the FastC host (same binary).
 * Usage: bin/fastc ctl [--port <N>] [--timeout <sec>] <command...>
 *        bin/fastc ctl [--port <N>] [--timeout <sec>] --batch   (commands on stdin, one per line)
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
        "fastc ctl - UDP control client for FastC host (127.0.0.1)\n"
        "USAGE:\n"
        "  bin/fastc ctl [--port <port>] [--timeout <sec>] <command...>\n"
        "  bin/fastc ctl [--port <port>] [--timeout <sec>] --batch   (read commands from stdin, one per line)\n"
        "  bin/fastc ctl --usage | --help\n"
        "EXAMPLES:\n"
        "  bin/fastc ctl help\n"
        "  bin/fastc ctl ping\n"
        "  bin/fastc ctl reload\n"
        "  bin/fastc ctl warnings\n"
        "  bin/fastc ctl dump layout text\n"
        "  bin/fastc ctl screenshot /tmp/frame.png\n"
        "  bin/fastc ctl eval 'sb_cstr(out, \"score=\"); sb_s64(out, st->score);'\n"
        "  bin/fastc ctl step 30 16.67\n"
        "  bin/fastc ctl input key left\n"
        "  bin/fastc ctl dump state score\n"
        "  printf 'input key left\\nstep 1 16.67\\ndump input keys_went_down\\n' | bin/fastc ctl --batch\n");
}

int ctl_main(int argc, char **argv) {
    int port = 9876;
    int timeout_sec = 2;
    int arg_start = 1;
    int batch = 0;
    if (argc < 2) { print_usage(stderr); return 2; }

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--help") == 0 || strcmp(argv[i], "--usage") == 0 || strcmp(argv[i], "-h") == 0) {
            print_usage(stdout);
            return 0;
        } else if (strcmp(argv[i], "--batch") == 0) {
            batch = 1;
            arg_start = i + 1;
        } else if (strcmp(argv[i], "--port") == 0 && i + 1 < argc) {
            port = atoi(argv[++i]);
            arg_start = i + 1;
        } else if (strcmp(argv[i], "--timeout") == 0 && i + 1 < argc) {
            timeout_sec = atoi(argv[++i]);
            if (timeout_sec < 1) timeout_sec = 1;
            arg_start = i + 1;
        } else {
            arg_start = i;
            break;
        }
    }

    char msg[60000];
    size_t len = 0;
    if (batch) {
        /* Read stdin verbatim (newline-separated commands) as ONE packet so
           the host executes them atomically in order. Blank lines are
           dropped (host strtok would skip them anyway, but keep the packet
           honest); trailing whitespace on each line is trimmed. */
        char line[8192];
        while (fgets(line, sizeof(line), stdin)) {
            size_t n = strlen(line);
            while (n > 0 && (line[n - 1] == '\n' || line[n - 1] == '\r' ||
                             line[n - 1] == ' ' || line[n - 1] == '\t')) n--;
            if (n == 0) continue;
            if (len > 0 && len + 1 < sizeof(msg)) msg[len++] = '\n';
            size_t room = (sizeof(msg) - 1) - len;
            if (n > room) n = room;
            memcpy(msg + len, line, n);
            len += n;
            if (len >= sizeof(msg) - 1) break;
        }
        msg[len] = '\0';
        if (len == 0) { print_usage(stderr); return 2; }
        if (arg_start < argc) {
            fprintf(stderr, "ERR batch_with_args: --batch reads commands from stdin; drop trailing args or omit --batch\n");
            return 2;
        }
    } else {
        if (arg_start >= argc) { print_usage(stderr); return 2; }
        for (int i = arg_start; i < argc; i++) {
            if (i > arg_start && len + 1 < sizeof(msg)) msg[len++] = ' ';
            size_t n = strlen(argv[i]);
            if (len + n + 1 >= sizeof(msg)) n = sizeof(msg) - 1 - len;
            memcpy(msg + len, argv[i], n);
            len += n;
        }
        msg[len] = '\0';
    }

    int fd = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (fd < 0) { perror("socket"); return 1; }
    struct timeval tv = { timeout_sec, 0 };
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
        fprintf(stderr,
                "ERR timeout after=%ds port=%d hint=\"fastc host may not be running or may be blocked; check /tmp/fastc.log\"\n",
                timeout_sec, port);
        return 1;
    }
    reply[got] = '\0';
    fputs(reply, stdout);
    return (strncmp(reply, "ERR", 3) == 0) ? 1 : 0;
}
