/*
 * SPDX-License-Identifier: MIT
 *
 * am64_wan_proxy.c - AM64 Companion Upstream WAN Proxy Daemon
 *
 * Listens on -L <addr> -p <port> (default 127.0.0.1:8081), terminates upstream
 * HTTP/API/WebSocket connections to -t <upstream_host:port>, applies FastCDC
 * deduplication + optional Zstd compression, and responds with priority-framed
 * packets + IP_TOS DSCP EF (0xB8) for interactive traffic.
 */

#define _POSIX_C_SOURCE 200809L

#include "am62_fastcdc.h"
#include "am62_wan_mux.h"

#include <arpa/inet.h>
#include <errno.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <unistd.h>

#define WAN_DEFAULT_PORT  8081
#define WAN_CHUNK_BYTES   32768U

static volatile sig_atomic_t g_running = 1;

static void handle_signal(int sig) {
    (void)sig;
    g_running = 0;
}

static int install_signals(void) {
    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = handle_signal;
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = 0;

    if (sigaction(SIGTERM, &sa, NULL) != 0 || sigaction(SIGINT, &sa, NULL) != 0) {
        return -1;
    }

    struct sigaction sp;
    memset(&sp, 0, sizeof(sp));
    sp.sa_handler = SIG_IGN;
    sigemptyset(&sp.sa_mask);
    if (sigaction(SIGPIPE, &sp, NULL) != 0) {
        return -1;
    }
    return 0;
}

static int send_all(int fd, const uint8_t *buf, size_t len) {
    size_t sent = 0U;
    while (sent < len) {
        ssize_t n = send(fd, buf + sent, len - sent, 0);
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            return -1;
        }
        if (n == 0) {
            return -1;
        }
        sent += (size_t)n;
    }
    return 0;
}

static int recv_exact(int fd, uint8_t *buf, size_t len) {
    size_t got = 0U;
    while (got < len) {
        ssize_t n = recv(fd, buf + got, len - got, 0);
        if (n < 0) {
            if (errno == EINTR) {
                if (!g_running) {
                    return -1;
                }
                continue;
            }
            return -1;
        }
        if (n == 0) {
            return -1;
        }
        got += (size_t)n;
    }
    return 0;
}

static int parse_host_port(const char *arg, char *host_out, size_t host_cap, char *port_out, size_t port_cap) {
    const char *colon = strrchr(arg, ':');
    if (!colon || colon == arg || *(colon + 1) == '\0') {
        return -1;
    }
    size_t hlen = (size_t)(colon - arg);
    if (hlen >= host_cap || strlen(colon + 1) >= port_cap) {
        return -1;
    }
    memcpy(host_out, arg, hlen);
    host_out[hlen] = '\0';
    strcpy(port_out, colon + 1);
    return 0;
}

static int connect_upstream(const char *host, const char *port) {
    struct addrinfo hints;
    memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;

    struct addrinfo *res = NULL;
    if (getaddrinfo(host, port, &hints, &res) != 0) {
        return -1;
    }

    int fd = -1;
    for (struct addrinfo *p = res; p; p = p->ai_next) {
        fd = socket(p->ai_family, p->ai_socktype, p->ai_protocol);
        if (fd < 0) {
            continue;
        }
        int one = 1;
        (void)setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
        if (connect(fd, p->ai_addr, p->ai_addrlen) == 0) {
            break;
        }
        close(fd);
        fd = -1;
    }

    freeaddrinfo(res);
    return fd;
}

static int recv_mux_frame(
    int             fd,
    am62_mux_hdr_t *out_hdr,
    uint8_t        *payload_out,
    size_t          payload_cap,
    size_t         *payload_len
) {
    uint8_t hdr_raw[AM62_MUX_HDR_SIZE];
    if (recv_exact(fd, hdr_raw, AM62_MUX_HDR_SIZE) != 0) {
        return -1;
    }
    if (hdr_raw[0] != (uint8_t)AM62_MUX_MAGIC) {
        return -1;
    }

    uint16_t wire_plen = (uint16_t)hdr_raw[4] | ((uint16_t)hdr_raw[5] << 8);
    size_t total_len = AM62_MUX_HDR_SIZE + (size_t)wire_plen + AM62_MUX_CRC_SIZE;

    uint8_t *wire_buf = (uint8_t *)malloc(total_len);
    if (!wire_buf) {
        return -1;
    }
    memcpy(wire_buf, hdr_raw, AM62_MUX_HDR_SIZE);
    if (recv_exact(fd, wire_buf + AM62_MUX_HDR_SIZE, (size_t)wire_plen + AM62_MUX_CRC_SIZE) != 0) {
        free(wire_buf);
        return -1;
    }

    size_t consumed = 0U;
    am62_mux_status_t st = am62_mux_decode_frame(
        wire_buf, total_len, out_hdr, payload_out, payload_cap, payload_len, &consumed);
    free(wire_buf);
    return (st == AM62_MUX_OK) ? 0 : -1;
}

static int send_mux_frame(
    int            fd,
    am62_prio_t    prio,
    uint8_t        flags,
    uint16_t       stream_id,
    uint16_t       seq,
    const uint8_t *payload,
    uint16_t       payload_len
) {
    size_t wire_cap = AM62_MUX_OVERHEAD + (size_t)payload_len + 1024U;
    uint8_t *wire = (uint8_t *)malloc(wire_cap);
    if (!wire) {
        return -1;
    }

    am62_mux_frame_t frame;
    frame.prio = prio;
    frame.flags = flags;
    frame.stream_id = stream_id;
    frame.seq = seq;
    frame.payload = payload;
    frame.payload_len = payload_len;

    size_t wire_len = 0U;
    am62_mux_status_t st = am62_mux_encode_frame(&frame, wire, wire_cap, &wire_len);
    int rc = (st == AM62_MUX_OK) ? send_all(fd, wire, wire_len) : -1;
    free(wire);
    return rc;
}

static void relay_websocket(int peer_fd, int up_fd) {
    struct pollfd pfds[2];
    pfds[0].fd = peer_fd;
    pfds[0].events = POLLIN;
    pfds[1].fd = up_fd;
    pfds[1].events = POLLIN;

    uint8_t buf[8192];
    while (g_running) {
        int rc = poll(pfds, 2, 1000);
        if (rc < 0) {
            if (errno == EINTR) {
                continue;
            }
            break;
        }
        if (rc == 0) {
            continue;
        }
        for (int i = 0; i < 2; ++i) {
            if (pfds[i].revents & (POLLIN | POLLHUP | POLLERR)) {
                ssize_t n = recv(pfds[i].fd, buf, sizeof(buf), 0);
                if (n <= 0) {
                    return;
                }
                if (send_all(pfds[1 - i].fd, buf, (size_t)n) != 0) {
                    return;
                }
            }
        }
    }
}

static void handle_tunnel_client(
    int               peer_fd,
    am62_cdc_store_t *cdc_enc,
    const char       *up_host,
    const char       *up_port
) {
    uint8_t *req_buf = (uint8_t *)malloc(AM62_MUX_MAX_PAYLOAD);
    uint8_t *raw_chunk = (uint8_t *)malloc(WAN_CHUNK_BYTES);
    uint8_t *cdc_chunk = (uint8_t *)malloc(WAN_CHUNK_BYTES + 4096U);

    if (!req_buf || !raw_chunk || !cdc_chunk) {
        free(req_buf);
        free(raw_chunk);
        free(cdc_chunk);
        return;
    }

    am62_mux_hdr_t req_hdr;
    size_t req_len = 0U;
    if (recv_mux_frame(peer_fd, &req_hdr, req_buf, AM62_MUX_MAX_PAYLOAD, &req_len) != 0) {
        goto cleanup;
    }

    am62_prio_t prio = (am62_prio_t)(req_hdr.prio_flags & AM62_MUX_PRIO_MASK);
    if (prio >= AM62_PRIO_COUNT) {
        prio = AM62_PRIO_INTERACTIVE;
    }
    /* Apply DSCP EF (0xB8) for interactive responses or AF21/AF41 for asset/bulk */
    (void)am62_mux_set_socket_dscp(peer_fd, prio);

    int up_fd = connect_upstream(up_host, up_port);
    if (up_fd < 0) {
        const char *err502 = "HTTP/1.1 502 Bad Gateway\r\nContent-Length: 16\r\nConnection: close\r\n\r\nUpstream offline";
        (void)send_mux_frame(
            peer_fd, prio, (uint8_t)(AM62_MUX_FLAG_HTTP_RESP | AM62_MUX_FLAG_FIN),
            req_hdr.stream_id, 0U, (const uint8_t *)err502, (uint16_t)strlen(err502));
        goto cleanup;
    }

    if (send_all(up_fd, req_buf, req_len) != 0) {
        close(up_fd);
        goto cleanup;
    }

    if (req_hdr.prio_flags & AM62_MUX_FLAG_WS) {
        relay_websocket(peer_fd, up_fd);
        close(up_fd);
        goto cleanup;
    }

    /* Stream upstream HTTP response back with FastCDC dedup + optional Zstd */
    uint16_t seq = 0U;
    for (;;) {
        ssize_t n = recv(up_fd, raw_chunk, WAN_CHUNK_BYTES, 0);
        if (n < 0) {
            if (errno == EINTR && g_running) {
                continue;
            }
            break;
        }
        if (n == 0) {
            /* Send empty FIN marker frame */
            (void)send_mux_frame(
                peer_fd, prio, (uint8_t)(AM62_MUX_FLAG_HTTP_RESP | AM62_MUX_FLAG_FIN),
                req_hdr.stream_id, seq++, NULL, 0U);
            break;
        }

        size_t cdc_len = 0U;
        uint8_t flags = (uint8_t)(AM62_MUX_FLAG_HTTP_RESP | AM62_MUX_FLAG_CDC);
#ifdef HAVE_ZSTD
        flags |= AM62_MUX_FLAG_ZSTD;
#endif
        const uint8_t *send_ptr = raw_chunk;
        size_t send_len = (size_t)n;

        if (am62_cdc_encode_stream(cdc_enc, raw_chunk, (size_t)n, cdc_chunk, WAN_CHUNK_BYTES + 4096U, &cdc_len) == AM62_CDC_OK &&
            cdc_len <= AM62_MUX_MAX_PAYLOAD) {
            send_ptr = cdc_chunk;
            send_len = cdc_len;
        } else {
            flags = (uint8_t)(flags & (uint8_t)~AM62_MUX_FLAG_CDC);
        }

        if (send_mux_frame(peer_fd, prio, flags, req_hdr.stream_id, seq++, send_ptr, (uint16_t)send_len) != 0) {
            break;
        }
    }

    close(up_fd);

cleanup:
    free(req_buf);
    free(raw_chunk);
    free(cdc_chunk);
}

static void print_usage(const char *prog) {
    fprintf(stderr,
        "Usage: %s [-L listen_addr] [-p port] [-t upstream_host:port]\n"
        "  -L  Listen address on AM64 (default: 127.0.0.1)\n"
        "  -p  Listen port (default: 8081)\n"
        "  -t  Upstream HTTP/API server host:port (default: 127.0.0.1:4200)\n",
        prog);
}

int main(int argc, char **argv) {
    const char *listen_addr = "127.0.0.1";
    int listen_port = WAN_DEFAULT_PORT;
    const char *target = "127.0.0.1:4200";

    int opt;
    while ((opt = getopt(argc, argv, "L:p:t:h")) != -1) {
        switch (opt) {
            case 'L': listen_addr = optarg; break;
            case 'p': listen_port = atoi(optarg); break;
            case 't': target = optarg; break;
            case 'h':
            default:
                print_usage(argv[0]);
                return (opt == 'h') ? 0 : 1;
        }
    }

    char up_host[256];
    char up_port[32];
    if (listen_port <= 0 || listen_port > 65535 ||
        parse_host_port(target, up_host, sizeof(up_host), up_port, sizeof(up_port)) != 0) {
        print_usage(argv[0]);
        return 1;
    }

    if (install_signals() != 0) {
        perror("sigaction");
        return 1;
    }

    int srv_fd = socket(AF_INET, SOCK_STREAM, 0);
    if (srv_fd < 0) {
        perror("socket");
        return 1;
    }

    int one = 1;
    (void)setsockopt(srv_fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));

    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons((uint16_t)listen_port);
    if (inet_pton(AF_INET, listen_addr, &addr.sin_addr) != 1) {
        fprintf(stderr, "Invalid listen address: %s\n", listen_addr);
        close(srv_fd);
        return 1;
    }

    if (bind(srv_fd, (struct sockaddr *)&addr, sizeof(addr)) != 0 || listen(srv_fd, 64) != 0) {
        perror("bind/listen");
        close(srv_fd);
        return 1;
    }

    am62_cdc_store_t cdc_enc;
    if (am62_cdc_store_init(&cdc_enc, AM62_CDC_DEFAULT_SLOTS) != AM62_CDC_OK) {
        fprintf(stderr, "Failed to initialize FastCDC encoder store\n");
        close(srv_fd);
        return 1;
    }

    fprintf(stderr, "am64-wan-proxy listening on %s:%d -> upstream %s:%s\n",
            listen_addr, listen_port, up_host, up_port);

    while (g_running) {
        int peer_fd = accept(srv_fd, NULL, NULL);
        if (peer_fd < 0) {
            if (errno == EINTR) {
                continue;
            }
            perror("accept");
            break;
        }
        (void)setsockopt(peer_fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
        handle_tunnel_client(peer_fd, &cdc_enc, up_host, up_port);
        close(peer_fd);
    }

    fprintf(stderr, "am64-wan-proxy shutting down (cdc_in=%llu cdc_out=%llu)\n",
            (unsigned long long)cdc_enc.stats.bytes_in,
            (unsigned long long)cdc_enc.stats.bytes_out);

    am62_cdc_store_destroy(&cdc_enc);
    close(srv_fd);
    return 0;
}
