/*
 * am64_ppd_shaper.c - TI AM64x Ethernet-to-PPD Video Stream Shaper & SW-RLNC Sender
 *
 * Runs on TI AM64x (dual Cortex-A53) sitting between external Ethernet video
 * sources and the bandwidth-constrained PPD/PPP bridge to the AM62x:
 *   1. Ingests Annex-B H.264 stream over UDP from Ethernet.
 *   2. Parses NAL units across both single-NAL and fragmented/compound Annex-B
 *      datagrams, tracking continuation state so shed disposable NALs never
 *      leak orphan trailing chunks and IDR continuations keep full UEP FEC.
 *   3. Runs Lyapunov Drift-Plus-Penalty + CoDel + GCC Trendline OLS congestion
 *      control driven by real sojourn deltas and 12-byte AM62 reverse telemetry.
 *   4. DPB-safely sheds disposable nal_ref_idc == 0 NALUs during congestion
 *      (instant 35-50% bitrate cut with zero decoder freeze/artifacts).
 *   5. Wraps payloads in our 12-byte compact binary framing + Unequal Error
 *      Protection (UEP) Sliding-Window RLNC repair packets over GF(2^8) NEON.
 *   6. Token-bucket paces every packet smoothly across the frame interval to
 *      prevent PPD bridge micro-bursts and bufferbloat.
 *
 * SPDX-License-Identifier: MIT
 */

#define _POSIX_C_SOURCE 200809L
#ifdef __APPLE__
#define _DARWIN_C_SOURCE
#endif

#include "am62_congestion.h"
#include "am62_gf256.h"
#include "am62_proto.h"
#include "am62_raw_transport.h"
#include "am62_sw_rlnc.h"

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

static volatile sig_atomic_t g_running = 1;

static void on_sig(int sig) {
    (void)sig;
    g_running = 0;
}

static void install_signals(void) {
    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = on_sig;
    sigemptyset(&sa.sa_mask);
    /* Omit SA_RESTART so SIGINT/SIGTERM breaks blocking recv() immediately */
    sa.sa_flags = 0;
    sigaction(SIGINT, &sa, NULL);
    sigaction(SIGTERM, &sa, NULL);
}

static uint64_t now_us(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000ull + (uint64_t)ts.tv_nsec / 1000ull;
}

static void sleep_us(uint32_t us) {
    if (us == 0) return;
    struct timespec ts;
    ts.tv_sec = us / 1000000u;
    ts.tv_nsec = (long)(us % 1000000u) * 1000L;
    nanosleep(&ts, NULL);
}

/* Scan all H.264 Annex-B start codes (00 00 01 / 00 00 00 01) in a datagram.
 * Returns true if at least one NAL unit starts inside buf, reporting:
 *   - *out_highest_prio: most important NAL priority in this datagram (lowest enum)
 *   - *out_last_prio:    trailing NAL priority (inherited by continuation datagrams) */
static bool scan_annexb_nals(const uint8_t *buf, size_t len,
                             am62_nal_prio_t *out_highest_prio,
                             am62_nal_prio_t *out_last_prio) {
    bool found = false;
    am62_nal_prio_t best = AM62_NAL_PRIO_DISPOSE;
    am62_nal_prio_t last = AM62_NAL_PRIO_REF_BASE;

    size_t i = 0;
    while (i + 3 < len) {
        if (buf[i] == 0 && buf[i + 1] == 0) {
            size_t sc_len = 0;
            if (buf[i + 2] == 1) {
                sc_len = 3;
            } else if (i + 4 < len && buf[i + 2] == 0 && buf[i + 3] == 1) {
                sc_len = 4;
            }
            if (sc_len > 0) {
                am62_nal_prio_t p = am62_h264_classify_nal(buf[i + sc_len]);
                if (!found || p < best) {
                    best = p;
                }
                last = p;
                found = true;
                i += sc_len + 1;
                continue;
            }
        }
        i++;
    }

    if (found) {
        *out_highest_prio = best;
        *out_last_prio = last;
    }
    return found;
}

typedef struct {
    am62_cc_t *cc;
    uint64_t  *last_telem_rx_us;
} shaper_telem_ctx_t;

static void apply_reverse_telemetry(const am62_telemetry_t *telem,
                                    am62_cc_t *cc,
                                    uint64_t *last_telem_rx_us) {
    if (telem->magic_ver != AM62_HDR_MAKE_MAGIC() ||
        telem->flags != AM62_PKT_TELEMETRY) {
        return;
    }
    uint64_t t_now = now_us();
    if (*last_telem_rx_us > 0 && t_now > *last_telem_rx_us) {
        double dt_ms = (double)(t_now - *last_telem_rx_us) * 1e-3;
        /* Expected AM62 reverse telemetry cadence is 100 ms; ignore idle gaps */
        if (dt_ms < 500.0) {
            am62_cc_on_delay_sample(cc, (double)t_now * 1e-3, dt_ms - 100.0);
        }
    }
    *last_telem_rx_us = t_now;

    am62_cc_on_telemetry(cc,
                         ntohs(telem->loss_permille),
                         ntohs(telem->decode_ms_x10),
                         ntohs(telem->free_ram_mb));
}

static void on_raw_telem_frame(const uint8_t *frame, size_t len, void *user_ctx) {
    if (len != sizeof(am62_telemetry_t)) {
        return;
    }
    shaper_telem_ctx_t *ctx = (shaper_telem_ctx_t *)user_ctx;
    am62_telemetry_t telem;
    memcpy(&telem, frame, sizeof(telem));
    apply_reverse_telemetry(&telem, ctx->cc, ctx->last_telem_rx_us);
}

static void drain_reverse_telemetry(int tx_fd,
                                    bool raw_cobs_mode,
                                    am62_raw_rx_t *raw_rx,
                                    am62_cc_t *cc,
                                    uint64_t *last_telem_rx_us) {
    if (raw_cobs_mode) {
        uint8_t buf[256];
        shaper_telem_ctx_t tctx = { cc, last_telem_rx_us };
        for (;;) {
            ssize_t n = read(tx_fd, buf, sizeof(buf));
            if (n <= 0) {
                break;
            }
            (void)am62_raw_rx_feed(raw_rx, buf, (size_t)n, on_raw_telem_frame, &tctx);
        }
        return;
    }
    am62_telemetry_t telem;
    for (;;) {
        ssize_t tlen = recv(tx_fd, &telem, sizeof(telem), MSG_DONTWAIT);
        if (tlen != (ssize_t)sizeof(telem)) {
            break;
        }
        apply_reverse_telemetry(&telem, cc, last_telem_rx_us);
    }
}

static void send_packet_paced(int tx_fd,
                              bool raw_cobs_mode,
                              const struct sockaddr_in *dst,
                              const am62_pkt_hdr_t *hdr,
                              const uint8_t *payload,
                              uint16_t plen,
                              const am62_cc_t *cc,
                              uint64_t *next_tx_us) {
    uint64_t t = now_us();
    if (*next_tx_us > t) {
        uint64_t wait = *next_tx_us - t;
        if (wait < 50000ull) {
            sleep_us((uint32_t)wait);
        }
    }

    size_t wire_bytes = 0;
    if (raw_cobs_mode) {
        uint8_t cobs_wire[AM62_RAW_MAX_WIRE];
        wire_bytes = am62_raw_encode_pkt(hdr, payload, plen, cobs_wire, sizeof(cobs_wire));
        if (wire_bytes > 0) {
            ssize_t wr = write(tx_fd, cobs_wire, wire_bytes);
            (void)wr;
        }
    } else {
        uint8_t wire[sizeof(am62_pkt_hdr_t) + AM62_RLNC_MAX_SYM + 2u];
        am62_pkt_hdr_t net_hdr = *hdr;
        net_hdr.payload_len  = htons(hdr->payload_len);
        net_hdr.sym_id       = htonl(hdr->sym_id);
        net_hdr.win_base_off = htons(hdr->win_base_off);
        net_hdr.seed_or_ts   = htons(hdr->seed_or_ts);

        memcpy(wire, &net_hdr, sizeof(net_hdr));
        if (plen > 0) {
            memcpy(wire + sizeof(net_hdr), payload, plen);
        }
        wire_bytes = sizeof(net_hdr) + plen;
        (void)sendto(tx_fd, wire, wire_bytes, 0,
                     (const struct sockaddr *)dst, sizeof(*dst));
    }

    uint32_t gap = am62_cc_pace_delay_us(cc, (uint32_t)wire_bytes);
    uint64_t after = now_us();
    *next_tx_us = (after > *next_tx_us ? after : *next_tx_us) + gap;
}

static void usage(const char *prog) {
    fprintf(stderr,
            "Usage: %s [-L bind_addr] [-i listen_port] [-d am62_ip -p am62_port | -R raw_cobs_dev] "
            "[-b max_kbps] [-w rlnc_win]\n"
            "  Defaults: -L 127.0.0.1 -i 5000 -d 169.254.254.2 -p 5004 -b 3500 -w 16\n",
            prog);
}

int main(int argc, char **argv) {
    const char *bind_ip = "127.0.0.1";
    uint16_t in_port = 5000;
    uint16_t out_port = 5004;
    const char *dst_ip = "169.254.254.2";
    const char *raw_dev_path = NULL;
    uint32_t max_kbps = 3500;
    uint32_t rlnc_win = 16;

    int opt;
    while ((opt = getopt(argc, argv, "L:i:d:p:b:w:R:h")) != -1) {
        switch (opt) {
        case 'L': bind_ip      = optarg; break;
        case 'i': in_port      = (uint16_t)atoi(optarg); break;
        case 'd': dst_ip       = optarg; break;
        case 'p': out_port     = (uint16_t)atoi(optarg); break;
        case 'b': max_kbps     = (uint32_t)atoi(optarg); break;
        case 'w': rlnc_win     = (uint32_t)atoi(optarg); break;
        case 'R': raw_dev_path = optarg; break;
        default: usage(argv[0]); return (opt == 'h') ? 0 : 1;
        }
    }

    if (max_kbps < 100u) {
        max_kbps = 100u;
    }

    install_signals();

    am62_gf256_init();
    am62_rlnc_enc_t enc;
    am62_rlnc_enc_init(&enc, rlnc_win);

    am62_cc_t cc;
    uint32_t max_bps = max_kbps * 1000u;
    uint32_t min_bps = (max_bps > 400000u) ? 400000u : (max_bps / 2u);
    am62_cc_init(&cc, min_bps, max_bps);

    bool raw_cobs_mode = (raw_dev_path != NULL && *raw_dev_path != '\0');
    am62_raw_rx_t raw_rx;
    am62_raw_rx_init(&raw_rx);

    int rx_fd = socket(AF_INET, SOCK_DGRAM, 0);
    int tx_fd = raw_cobs_mode
                    ? open(raw_dev_path, O_RDWR | O_NONBLOCK | O_NOCTTY)
                    : socket(AF_INET, SOCK_DGRAM, 0);
    if (rx_fd < 0 || tx_fd < 0) {
        perror(raw_cobs_mode ? "open/socket" : "socket");
        if (rx_fd >= 0) close(rx_fd);
        if (tx_fd >= 0) close(tx_fd);
        return 1;
    }

    int rcvbuf = 256 * 1024;
    setsockopt(rx_fd, SOL_SOCKET, SO_RCVBUF, &rcvbuf, sizeof(rcvbuf));

    struct sockaddr_in bind_addr;
    memset(&bind_addr, 0, sizeof(bind_addr));
    bind_addr.sin_family = AF_INET;
    if (inet_pton(AF_INET, bind_ip, &bind_addr.sin_addr) != 1) {
        fprintf(stderr, "Invalid bind address: %s\n", bind_ip);
        close(rx_fd);
        close(tx_fd);
        return 1;
    }
    bind_addr.sin_port = htons(in_port);
    if (bind(rx_fd, (struct sockaddr *)&bind_addr, sizeof(bind_addr)) < 0) {
        perror("bind");
        close(rx_fd);
        close(tx_fd);
        return 1;
    }

    struct sockaddr_in dst_addr;
    memset(&dst_addr, 0, sizeof(dst_addr));
    if (!raw_cobs_mode) {
        dst_addr.sin_family = AF_INET;
        dst_addr.sin_port = htons(out_port);
        if (inet_pton(AF_INET, dst_ip, &dst_addr.sin_addr) != 1) {
            fprintf(stderr, "Invalid destination IP: %s\n", dst_ip);
            close(rx_fd);
            close(tx_fd);
            return 1;
        }
    }

    fprintf(stderr,
            "[am64-ppd-shaper] backend=%s listen=%s:%u -> %s (raw_cobs=%s) max=%ukbps win=%u\n",
            am62_gf256_backend_name(), bind_ip, in_port,
            raw_cobs_mode ? raw_dev_path : dst_ip,
            raw_cobs_mode ? "yes" : "no",
            max_kbps, rlnc_win);

    uint8_t rx_buf[65536];
    uint8_t repair_buf[AM62_RLNC_MAX_SYM + 2u];
    uint64_t next_tx_us = now_us();
    uint64_t last_lyap_us = next_tx_us;
    uint64_t last_telem_rx_us = 0;
    double prev_sojourn_ms = 0.0;
    uint32_t prio_pkt_ctr = 0;
    uint16_t frame_id = 0;

    /* Stateful Annex-B NAL tracking across fragmented UDP datagrams */
    am62_nal_prio_t cur_nal_prio = AM62_NAL_PRIO_REF_BASE;
    bool shedding_cur_nal = false;

    while (g_running) {
        /* Drain all queued reverse telemetry packets on tx_fd */
        drain_reverse_telemetry(tx_fd, raw_cobs_mode, &raw_rx, &cc, &last_telem_rx_us);

        ssize_t n = recv(rx_fd, rx_buf, sizeof(rx_buf), 0);
        if (n <= 0) {
            if (n < 0 && errno == EINTR) continue;
            break;
        }

        uint64_t t_now = now_us();
        uint32_t sojourn_us = (next_tx_us > t_now) ? (uint32_t)(next_tx_us - t_now) : 0u;

        /* Update Lyapunov rate controller & GCC trendline at ~30 Hz slot cadence */
        if (t_now >= last_lyap_us + 33333ull) {
            double dt_sec = (double)(t_now - last_lyap_us) * 1e-6;
            if (dt_sec > 0.25) {
                dt_sec = 1.0 / 30.0;
            }
            last_lyap_us = t_now;

            uint32_t q_bytes = (uint32_t)((double)sojourn_us * (double)cc.target_bps / 8e6);
            am62_cc_lyapunov_update(&cc, q_bytes, dt_sec);

            double sojourn_ms = (double)sojourn_us * 1e-3;
            am62_cc_on_delay_sample(&cc, (double)t_now * 1e-3, sojourn_ms - prev_sojourn_ms);
            prev_sojourn_ms = sojourn_ms;
        }

        /* Classify Annex-B NAL(s) in this datagram, preserving priority & shed state
         * cleanly across continuation chunks of multi-packet frames (e.g. pkt_size=1316) */
        am62_nal_prio_t dgram_prio = cur_nal_prio;
        am62_nal_prio_t trailing_prio = cur_nal_prio;
        bool has_start_code = scan_annexb_nals(rx_buf, (size_t)n, &dgram_prio, &trailing_prio);

        if (has_start_code) {
            bool send_it = am62_cc_should_send_nal(&cc, dgram_prio, t_now, sojourn_us);
            cur_nal_prio = trailing_prio;
            shedding_cur_nal = !send_it;
            if (!send_it) {
                continue; /* DPB-safe shed of entire NAL unit! */
            }
        } else {
            /* Continuation chunk of previous NAL unit */
            if (shedding_cur_nal) {
                continue; /* Drop trailing chunks of an already-shed NAL unit */
            }
            dgram_prio = cur_nal_prio;
        }

        /* Fragment payload cleanly into <= AM62_MAX_PAYLOAD systematic symbols */
        size_t off = 0;
        if (has_start_code) {
            frame_id++;
        }
        uint16_t pts_ms = (uint16_t)((t_now / 1000ull) & 0xFFFFu);
        uint32_t repair_k = am62_cc_uep_repair_interval(&cc, dgram_prio);

        while (off < (size_t)n && g_running) {
            uint16_t chunk = (uint16_t)(((size_t)n - off > AM62_MAX_PAYLOAD)
                                            ? AM62_MAX_PAYLOAD
                                            : ((size_t)n - off));
            uint32_t sym_id = am62_rlnc_enc_push(&enc, rx_buf + off, chunk);

            am62_pkt_hdr_t hdr;
            hdr.magic_ver    = AM62_HDR_MAKE_MAGIC();
            hdr.flags        = AM62_PKT_SYSTEMATIC;
            if (dgram_prio <= AM62_NAL_PRIO_IDR)      hdr.flags |= AM62_FLAG_KEYFRAME;
            if (dgram_prio <= AM62_NAL_PRIO_REF_LOW)  hdr.flags |= AM62_FLAG_REF_FRAME;
            if (has_start_code && off == 0)           hdr.flags |= AM62_FLAG_FRAME_START;
            if (off + chunk >= (size_t)n)             hdr.flags |= AM62_FLAG_FRAME_END;
            hdr.payload_len  = chunk;
            hdr.sym_id       = sym_id;
            hdr.win_base_off = frame_id;
            hdr.seed_or_ts   = pts_ms;

            send_packet_paced(tx_fd, raw_cobs_mode, &dst_addr, &hdr, rx_buf + off, chunk, &cc, &next_tx_us);
            off += chunk;

            /* Emit UEP SW-RLNC repair packet on schedule */
            if (repair_k > 0 && (++prio_pkt_ctr % repair_k) == 0) {
                uint16_t rlen = 0, wlen = 0, seed = 0;
                uint32_t wend = 0;
                if (am62_rlnc_enc_make_repair(&enc, 0, repair_buf, &rlen,
                                              &wend, &wlen, &seed)) {
                    am62_pkt_hdr_t rhdr;
                    rhdr.magic_ver    = AM62_HDR_MAKE_MAGIC();
                    rhdr.flags        = AM62_PKT_REPAIR;
                    rhdr.payload_len  = rlen;
                    rhdr.sym_id       = wend;
                    rhdr.win_base_off = wlen;
                    rhdr.seed_or_ts   = seed;
                    send_packet_paced(tx_fd, raw_cobs_mode, &dst_addr, &rhdr, repair_buf, rlen, &cc, &next_tx_us);
                }
            }
        }
    }

    close(rx_fd);
    close(tx_fd);
    return 0;
}
