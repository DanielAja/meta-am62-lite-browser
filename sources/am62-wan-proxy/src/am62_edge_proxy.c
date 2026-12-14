/*
 * SPDX-License-Identifier: MIT
 *
 * am62_edge_proxy.c - AM62 Local Edge-Caching HTTP/1.1 Proxy
 *
 * Listens on 127.0.0.1:8080 (-p), serves immutable Angular static assets from
 * a bounded RAM LRU cache (-m <mb>, default 24 MB) in <1 ms at 0 UART bytes,
 * and forwards dynamic API/WebSocket traffic at Priority 0 (DSCP EF 0xB8)
 * over the framed FastCDC+Zstd WAN tunnel to am64-wan-proxy (-u <ip:port>).
 */

#define _POSIX_C_SOURCE 200809L

#include "am62_fastcdc.h"
#include "am62_wan_mux.h"

#include <arpa/inet.h>
#include <ctype.h>
#include <errno.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <unistd.h>

#define EDGE_MAX_REQ_HDR   16384U
#define EDGE_MAX_URL_LEN   1024U
#define EDGE_CHUNK_MAX     49152U
#define EDGE_DEFAULT_PORT  8080
#define EDGE_DEFAULT_MB    24U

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
    sa.sa_flags = 0; /* Interrupt accept/poll cleanly on SIGTERM/SIGINT */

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

/* -------------------- Bounded RAM LRU HTTP Asset Cache -------------------- */

typedef struct cache_entry {
    char               *key;
    uint8_t            *resp_bytes;
    size_t              resp_len;
    struct cache_entry *prev;
    struct cache_entry *next;
} cache_entry_t;

typedef struct {
    size_t         max_bytes;
    size_t         used_bytes;
    uint64_t       hits;
    uint64_t       misses;
    cache_entry_t *head; /* MRU */
    cache_entry_t *tail; /* LRU */
} lru_cache_t;

static void lru_init(lru_cache_t *c, size_t max_bytes) {
    memset(c, 0, sizeof(*c));
    c->max_bytes = max_bytes;
}

static void lru_unlink(lru_cache_t *c, cache_entry_t *e) {
    if (e->prev) {
        e->prev->next = e->next;
    } else {
        c->head = e->next;
    }
    if (e->next) {
        e->next->prev = e->prev;
    } else {
        c->tail = e->prev;
    }
    e->prev = NULL;
    e->next = NULL;
}

static void lru_push_front(lru_cache_t *c, cache_entry_t *e) {
    e->prev = NULL;
    e->next = c->head;
    if (c->head) {
        c->head->prev = e;
    } else {
        c->tail = e;
    }
    c->head = e;
}

static void lru_free_entry(cache_entry_t *e) {
    if (!e) {
        return;
    }
    free(e->key);
    free(e->resp_bytes);
    free(e);
}

static void lru_destroy(lru_cache_t *c) {
    cache_entry_t *cur = c->head;
    while (cur) {
        cache_entry_t *next = cur->next;
        lru_free_entry(cur);
        cur = next;
    }
    memset(c, 0, sizeof(*c));
}

static cache_entry_t *lru_get(lru_cache_t *c, const char *key) {
    cache_entry_t *cur = c->head;
    while (cur) {
        if (strcmp(cur->key, key) == 0) {
            lru_unlink(c, cur);
            lru_push_front(c, cur);
            c->hits++;
            return cur;
        }
        cur = cur->next;
    }
    c->misses++;
    return NULL;
}

static void lru_put(lru_cache_t *c, const char *key, const uint8_t *data, size_t len) {
    if (len == 0U || len > c->max_bytes) {
        return;
    }

    /* Replace existing key if present */
    cache_entry_t *cur = c->head;
    while (cur) {
        if (strcmp(cur->key, key) == 0) {
            lru_unlink(c, cur);
            c->used_bytes -= cur->resp_len;
            lru_free_entry(cur);
            break;
        }
        cur = cur->next;
    }

    while (c->used_bytes + len > c->max_bytes && c->tail) {
        cache_entry_t *victim = c->tail;
        lru_unlink(c, victim);
        c->used_bytes -= victim->resp_len;
        lru_free_entry(victim);
    }

    cache_entry_t *e = (cache_entry_t *)calloc(1U, sizeof(*e));
    if (!e) {
        return;
    }
    e->key = strdup(key);
    e->resp_bytes = (uint8_t *)malloc(len);
    if (!e->key || !e->resp_bytes) {
        lru_free_entry(e);
        return;
    }
    memcpy(e->resp_bytes, data, len);
    e->resp_len = len;
    c->used_bytes += len;
    lru_push_front(c, e);
}

/* -------------------- HTTP & Socket Helpers -------------------- */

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

static int connect_tcp(const char *host, const char *port, am62_prio_t prio) {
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
        (void)am62_mux_set_socket_dscp(fd, prio);
        if (connect(fd, p->ai_addr, p->ai_addrlen) == 0) {
            break;
        }
        close(fd);
        fd = -1;
    }

    freeaddrinfo(res);
    return fd;
}

static int has_static_ext(const char *path) {
    const char *q = strchr(path, '?');
    size_t plen = q ? (size_t)(q - path) : strlen(path);
    const char *dot = NULL;
    for (size_t i = plen; i > 0U; --i) {
        if (path[i - 1U] == '.') {
            dot = path + (i - 1U);
            break;
        }
        if (path[i - 1U] == '/') {
            break;
        }
    }
    if (!dot) {
        return 0;
    }
    size_t ext_len = plen - (size_t)(dot - path);
    static const char *const exts[] = {
        ".js", ".mjs", ".css", ".wasm", ".svg", ".woff2", ".woff",
        ".png", ".jpg", ".jpeg", ".webp", ".ico"
    };
    for (size_t i = 0; i < sizeof(exts) / sizeof(exts[0]); ++i) {
        if (strlen(exts[i]) == ext_len && strncasecmp(dot, exts[i], ext_len) == 0) {
            return 1;
        }
    }
    return 0;
}

static int contains_ci(const char *hay, size_t hay_len, const char *needle) {
    size_t nlen = strlen(needle);
    if (nlen == 0U || nlen > hay_len) {
        return 0;
    }
    for (size_t i = 0; i + nlen <= hay_len; ++i) {
        if (strncasecmp(hay + i, needle, nlen) == 0) {
            return 1;
        }
    }
    return 0;
}

static int response_is_cacheable(const uint8_t *resp, size_t resp_len, const char *path) {
    /* Only cache HTTP 200 responses */
    if (resp_len < 12U || memcmp(resp, "HTTP/1.", 7U) != 0) {
        return 0;
    }
    const char *sp = (const char *)memchr(resp, ' ', resp_len < 16U ? resp_len : 16U);
    if (!sp || (size_t)(sp - (const char *)resp) + 4U > resp_len || memcmp(sp + 1, "200", 3U) != 0) {
        return 0;
    }

    const char *hdr_end = strstr((const char *)resp, "\r\n\r\n");
    size_t hdr_len = hdr_end ? (size_t)(hdr_end - (const char *)resp) : resp_len;

    if (contains_ci((const char *)resp, hdr_len, "no-store") ||
        contains_ci((const char *)resp, hdr_len, "no-cache") ||
        contains_ci((const char *)resp, hdr_len, "private")) {
        return 0;
    }

    if (has_static_ext(path)) {
        return 1;
    }
    if (contains_ci((const char *)resp, hdr_len, "immutable") ||
        contains_ci((const char *)resp, hdr_len, "max-age=")) {
        return 1;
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

static void relay_websocket(int client_fd, int wan_fd) {
    struct pollfd pfds[2];
    pfds[0].fd = client_fd;
    pfds[0].events = POLLIN;
    pfds[1].fd = wan_fd;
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

static int send_mux_frame(
    int          fd,
    am62_prio_t  prio,
    uint8_t      flags,
    uint16_t     stream_id,
    uint16_t     seq,
    const uint8_t *payload,
    uint16_t     payload_len
) {
    uint8_t wire[AM62_MUX_OVERHEAD + EDGE_CHUNK_MAX + 1024U];
    am62_mux_frame_t frame;
    frame.prio = prio;
    frame.flags = flags;
    frame.stream_id = stream_id;
    frame.seq = seq;
    frame.payload = payload;
    frame.payload_len = payload_len;

    size_t wire_len = 0U;
    if (am62_mux_encode_frame(&frame, wire, sizeof(wire), &wire_len) != AM62_MUX_OK) {
        return -1;
    }
    return send_all(fd, wire, wire_len);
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

static void handle_client(
    int               client_fd,
    lru_cache_t      *cache,
    am62_cdc_store_t *cdc_dec,
    const char       *wan_host,
    const char       *wan_port,
    uint16_t          stream_id
) {
    uint8_t req_buf[EDGE_MAX_REQ_HDR];
    size_t req_len = 0U;
    const char *hdr_end = NULL;

    while (req_len + 1U < sizeof(req_buf)) {
        ssize_t n = recv(client_fd, req_buf + req_len, sizeof(req_buf) - 1U - req_len, 0);
        if (n <= 0) {
            return;
        }
        req_len += (size_t)n;
        req_buf[req_len] = '\0';
        hdr_end = strstr((const char *)req_buf, "\r\n\r\n");
        if (hdr_end) {
            break;
        }
    }
    if (!hdr_end) {
        return;
    }

    /* Parse request line: METHOD PATH HTTP/1.x */
    char method[16] = {0};
    char path[EDGE_MAX_URL_LEN] = {0};
    if (sscanf((const char *)req_buf, "%15s %1023s", method, path) != 2) {
        return;
    }

    int is_get = (strcmp(method, "GET") == 0);
    int is_ws = contains_ci((const char *)req_buf, (size_t)(hdr_end - (const char *)req_buf), "Upgrade: websocket");
    int is_static = is_get && has_static_ext(path);

    /* Fast path: <1 ms local RAM cache hit at 0 UART bytes */
    if (is_get && !is_ws) {
        cache_entry_t *hit = lru_get(cache, path);
        if (hit) {
            (void)send_all(client_fd, hit->resp_bytes, hit->resp_len);
            return;
        }
    }

    /* Cache miss or interactive API/WebSocket -> forward over prioritized WAN tunnel */
    am62_prio_t prio = (is_static && !is_ws) ? AM62_PRIO_ASSET : AM62_PRIO_INTERACTIVE;
    int wan_fd = connect_tcp(wan_host, wan_port, prio);
    if (wan_fd < 0) {
        const char *err502 = "HTTP/1.1 502 Bad Gateway\r\nContent-Length: 11\r\nConnection: close\r\n\r\nBad Gateway";
        (void)send_all(client_fd, (const uint8_t *)err502, strlen(err502));
        return;
    }

    uint8_t flags = is_ws ? AM62_MUX_FLAG_WS : (uint8_t)(AM62_MUX_FLAG_HTTP_REQ | AM62_MUX_FLAG_FIN);
#ifdef HAVE_ZSTD
    if (!is_ws) {
        flags |= AM62_MUX_FLAG_ZSTD;
    }
#endif

    if (send_mux_frame(wan_fd, prio, flags, stream_id, 0U, req_buf, (uint16_t)req_len) != 0) {
        close(wan_fd);
        return;
    }

    if (is_ws) {
        relay_websocket(client_fd, wan_fd);
        close(wan_fd);
        return;
    }

    /* Receive framed + FastCDC-deduplicated response from am64-wan-proxy */
    size_t resp_cap = 65536U;
    size_t resp_len = 0U;
    uint8_t *resp_buf = (uint8_t *)malloc(resp_cap);
    uint8_t *frame_buf = (uint8_t *)malloc(AM62_MUX_MAX_PAYLOAD);
    uint8_t *cdc_out = (uint8_t *)malloc(AM62_MUX_MAX_PAYLOAD * 4U);

    if (!resp_buf || !frame_buf || !cdc_out) {
        free(resp_buf);
        free(frame_buf);
        free(cdc_out);
        close(wan_fd);
        return;
    }

    int ok = 1;
    for (;;) {
        am62_mux_hdr_t hdr;
        size_t flen = 0U;
        if (recv_mux_frame(wan_fd, &hdr, frame_buf, AM62_MUX_MAX_PAYLOAD, &flen) != 0) {
            ok = 0;
            break;
        }

        const uint8_t *chunk_data = frame_buf;
        size_t chunk_len = flen;

        if (hdr.prio_flags & AM62_MUX_FLAG_CDC) {
            size_t dlen = 0U;
            if (am62_cdc_decode_stream(cdc_dec, frame_buf, flen, cdc_out, AM62_MUX_MAX_PAYLOAD * 4U, &dlen) != AM62_CDC_OK) {
                ok = 0;
                break;
            }
            chunk_data = cdc_out;
            chunk_len = dlen;
        }

        if (resp_len + chunk_len > resp_cap) {
            size_t new_cap = resp_cap * 2U;
            while (new_cap < resp_len + chunk_len) {
                new_cap *= 2U;
            }
            uint8_t *tmp = (uint8_t *)realloc(resp_buf, new_cap);
            if (!tmp) {
                ok = 0;
                break;
            }
            resp_buf = tmp;
            resp_cap = new_cap;
        }

        if (chunk_len > 0U) {
            memcpy(resp_buf + resp_len, chunk_data, chunk_len);
            resp_len += chunk_len;
        }

        if (hdr.prio_flags & AM62_MUX_FLAG_FIN) {
            break;
        }
    }

    if (ok && resp_len > 0U) {
        (void)send_all(client_fd, resp_buf, resp_len);
        if (is_get && response_is_cacheable(resp_buf, resp_len, path)) {
            lru_put(cache, path, resp_buf, resp_len);
        }
    }

    free(resp_buf);
    free(frame_buf);
    free(cdc_out);
    close(wan_fd);
}

static void print_usage(const char *prog) {
    fprintf(stderr,
        "Usage: %s [-l bind_addr] [-p port] [-u am64_ip:port] [-m cache_mb]\n"
        "  -l  Local bind address (default: 127.0.0.1)\n"
        "  -p  Local HTTP proxy port (default: 8080)\n"
        "  -u  Upstream am64-wan-proxy address (default: 127.0.0.1:8081)\n"
        "  -m  Bounded RAM LRU asset cache size in MiB (default: 24)\n",
        prog);
}

int main(int argc, char **argv) {
    const char *bind_addr = "127.0.0.1";
    int listen_port = EDGE_DEFAULT_PORT;
    const char *upstream = "127.0.0.1:8081";
    unsigned long cache_mb = EDGE_DEFAULT_MB;

    int opt;
    while ((opt = getopt(argc, argv, "l:p:u:m:h")) != -1) {
        switch (opt) {
            case 'l': bind_addr = optarg; break;
            case 'p': listen_port = atoi(optarg); break;
            case 'u': upstream = optarg; break;
            case 'm': cache_mb = strtoul(optarg, NULL, 10); break;
            case 'h':
            default:
                print_usage(argv[0]);
                return (opt == 'h') ? 0 : 1;
        }
    }

    char wan_host[256];
    char wan_port[32];
    if (listen_port <= 0 || listen_port > 65535 ||
        parse_host_port(upstream, wan_host, sizeof(wan_host), wan_port, sizeof(wan_port)) != 0) {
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
    if (inet_pton(AF_INET, bind_addr, &addr.sin_addr) != 1) {
        fprintf(stderr, "Invalid bind address: %s\n", bind_addr);
        close(srv_fd);
        return 1;
    }

    if (bind(srv_fd, (struct sockaddr *)&addr, sizeof(addr)) != 0 || listen(srv_fd, 64) != 0) {
        perror("bind/listen");
        close(srv_fd);
        return 1;
    }

    lru_cache_t cache;
    lru_init(&cache, (size_t)cache_mb * 1024U * 1024U);

    am62_cdc_store_t cdc_dec;
    if (am62_cdc_store_init(&cdc_dec, AM62_CDC_DEFAULT_SLOTS) != AM62_CDC_OK) {
        fprintf(stderr, "Failed to initialize FastCDC decoder store\n");
        lru_destroy(&cache);
        close(srv_fd);
        return 1;
    }

    fprintf(stderr, "am62-edge-proxy listening on %s:%d -> am64 %s:%s (LRU cache: %lu MiB)\n",
            bind_addr, listen_port, wan_host, wan_port, cache_mb);

    uint16_t next_stream = 1U;
    while (g_running) {
        int client_fd = accept(srv_fd, NULL, NULL);
        if (client_fd < 0) {
            if (errno == EINTR) {
                continue;
            }
            perror("accept");
            break;
        }
        (void)setsockopt(client_fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
        handle_client(client_fd, &cache, &cdc_dec, wan_host, wan_port, next_stream++);
        close(client_fd);
    }

    fprintf(stderr, "am62-edge-proxy shutting down (cache hits=%llu misses=%llu)\n",
            (unsigned long long)cache.hits, (unsigned long long)cache.misses);

    am62_cdc_store_destroy(&cdc_dec);
    lru_destroy(&cache);
    close(srv_fd);
    return 0;
}
