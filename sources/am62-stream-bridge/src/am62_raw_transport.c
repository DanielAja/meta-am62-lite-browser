/*
 * am62_raw_transport.c - Zero-IP Raw COBS + CRC16-CCITT PPD Wire Framing
 *
 * Implements:
 *   - 256-entry ROM lookup table CRC16-CCITT (poly 0x1021, init 0xFFFF)
 *   - Zero-allocation COBS encoder/decoder (handles 254-byte non-zero blocks,
 *     all-zero payloads, 1-byte and 1374+-byte frames cleanly)
 *   - Streaming byte-at-a-time/chunk receiver with immediate 0x00 resync
 *     across corruption, truncation, or mid-frame byte loss.
 *
 * SPDX-License-Identifier: MIT
 */

#include "am62_raw_transport.h"

#include <arpa/inet.h>
#include <string.h>

/* Precomputed 256-entry CRC16-CCITT table (polynomial 0x1021, MSB-first) */
static const uint16_t k_crc16_ccitt_tab[256] = {
    0x0000u, 0x1021u, 0x2042u, 0x3063u, 0x4084u, 0x50A5u, 0x60C6u, 0x70E7u,
    0x8108u, 0x9129u, 0xA14Au, 0xB16Bu, 0xC18Cu, 0xD1ADu, 0xE1CEu, 0xF1EFu,
    0x1231u, 0x0210u, 0x3273u, 0x2252u, 0x52B5u, 0x4294u, 0x72F7u, 0x62D6u,
    0x9339u, 0x8318u, 0xB37Bu, 0xA35Au, 0xD3BDu, 0xC39Cu, 0xF3FFu, 0xE3DEu,
    0x2462u, 0x3443u, 0x0420u, 0x1401u, 0x64E6u, 0x74C7u, 0x44A4u, 0x5485u,
    0xA56Au, 0xB54Bu, 0x8528u, 0x9509u, 0xE5EEu, 0xF5CFu, 0xC5ACu, 0xD58Du,
    0x3653u, 0x2672u, 0x1611u, 0x0630u, 0x76D7u, 0x66F6u, 0x5695u, 0x46B4u,
    0xB75Bu, 0xA77Au, 0x9719u, 0x8738u, 0xF7DFu, 0xE7FEu, 0xD79Du, 0xC7BCu,
    0x48C4u, 0x58E5u, 0x6886u, 0x78A7u, 0x0840u, 0x1861u, 0x2802u, 0x3823u,
    0xC9CCu, 0xD9EDu, 0xE98Eu, 0xF9AFu, 0x8948u, 0x9969u, 0xA90Au, 0xB92Bu,
    0x5AF5u, 0x4AD4u, 0x7AB7u, 0x6A96u, 0x1A71u, 0x0A50u, 0x3A33u, 0x2A12u,
    0xDBFDu, 0xCBDCu, 0xFBBFu, 0xEB9Eu, 0x9B79u, 0x8B58u, 0xBB3Bu, 0xAB1Au,
    0x6CA6u, 0x7C87u, 0x4CE4u, 0x5CC5u, 0x2C22u, 0x3C03u, 0x0C60u, 0x1C41u,
    0xEDAEu, 0xFD8Fu, 0xCDECu, 0xDDCDu, 0xAD2Au, 0xBD0Bu, 0x8D68u, 0x9D49u,
    0x7E97u, 0x6EB6u, 0x5ED5u, 0x4EF4u, 0x3E13u, 0x2E32u, 0x1E51u, 0x0E70u,
    0xFF9Fu, 0xEFBEu, 0xDFDDu, 0xCFFCu, 0xBF1Bu, 0xAF3Au, 0x9F59u, 0x8F78u,
    0x9188u, 0x81A9u, 0xB1CAu, 0xA1EBu, 0xD10Cu, 0xC12Du, 0xF14Eu, 0xE16Fu,
    0x1080u, 0x00A1u, 0x30C2u, 0x20E3u, 0x5004u, 0x4025u, 0x7046u, 0x6067u,
    0x83B9u, 0x9398u, 0xA3FBu, 0xB3DAu, 0xC33Du, 0xD31Cu, 0xE37Fu, 0xF35Eu,
    0x02B1u, 0x1290u, 0x22F3u, 0x32D2u, 0x4235u, 0x5214u, 0x6277u, 0x7256u,
    0xB5EAu, 0xA5CBu, 0x95A8u, 0x8589u, 0xF56Eu, 0xE54Fu, 0xD52Cu, 0xC50Du,
    0x34E2u, 0x24C3u, 0x14A0u, 0x0481u, 0x7466u, 0x6447u, 0x5424u, 0x4405u,
    0xA7DBu, 0xB7FAu, 0x8799u, 0x97B8u, 0xE75Fu, 0xF77Eu, 0xC71Du, 0xD73Cu,
    0x26D3u, 0x36F2u, 0x0691u, 0x16B0u, 0x6657u, 0x7676u, 0x4615u, 0x5634u,
    0xD94Cu, 0xC96Du, 0xF90Eu, 0xE92Fu, 0x99C8u, 0x89E9u, 0xB98Au, 0xA9ABu,
    0x5844u, 0x4865u, 0x7806u, 0x6827u, 0x18C0u, 0x08E1u, 0x3882u, 0x28A3u,
    0xCB7Du, 0xDB5Cu, 0xEB3Fu, 0xFB1Eu, 0x8BF9u, 0x9BD8u, 0xABBBu, 0xBB9Au,
    0x4A75u, 0x5A54u, 0x6A37u, 0x7A16u, 0x0AF1u, 0x1AD0u, 0x2AB3u, 0x3A92u,
    0xFD2Eu, 0xED0Fu, 0xDD6Cu, 0xCD4Du, 0xBDAAu, 0xAD8Bu, 0x9DE8u, 0x8DC9u,
    0x7C26u, 0x6C07u, 0x5C64u, 0x4C45u, 0x3CA2u, 0x2C83u, 0x1CE0u, 0x0CC1u,
    0xEF1Fu, 0xFF3Eu, 0xCF5Du, 0xDF7Cu, 0xAF9Bu, 0xBFBAu, 0x8FD9u, 0x9FF8u,
    0x6E17u, 0x7E36u, 0x4E55u, 0x5E74u, 0x2E93u, 0x3EB2u, 0x0ED1u, 0x1EF0u
};

uint16_t am62_crc16_ccitt_update(uint16_t crc, const uint8_t *data, size_t len) {
    for (size_t i = 0; i < len; i++) {
        crc = (uint16_t)((crc << 8) ^ k_crc16_ccitt_tab[((crc >> 8) ^ data[i]) & 0xFFu]);
    }
    return crc;
}

uint16_t am62_crc16_ccitt(const uint8_t *data, size_t len) {
    return am62_crc16_ccitt_update(0xFFFFu, data, len);
}

size_t am62_cobs_encode(const uint8_t *src, size_t src_len,
                        uint8_t *dst, size_t dst_cap) {
    if (!dst || (!src && src_len > 0)) {
        return 0;
    }
    const size_t worst = src_len + (src_len / 254u) + 1u;
    if (dst_cap < worst) {
        return 0;
    }
    if (src_len == 0) {
        dst[0] = 0x01u;
        return 1u;
    }

    size_t code_idx  = 0;
    size_t write_idx = 1;
    uint8_t code     = 1u;

    for (size_t i = 0; i < src_len; i++) {
        uint8_t b = src[i];
        if (b == 0x00u) {
            dst[code_idx] = code;
            code_idx = write_idx++;
            code = 1u;
        } else {
            dst[write_idx++] = b;
            code++;
            if (code == 0xFFu) {
                dst[code_idx] = code;
                if (i + 1u < src_len) {
                    code_idx = write_idx++;
                    code = 1u;
                } else {
                    return write_idx;
                }
            }
        }
    }

    dst[code_idx] = code;
    return write_idx;
}

int am62_cobs_decode(const uint8_t *src, size_t src_len,
                     uint8_t *dst, size_t dst_cap) {
    if (!src || !dst || src_len == 0) {
        return -1;
    }

    size_t read_idx  = 0;
    size_t write_idx = 0;

    while (read_idx < src_len) {
        uint8_t code = src[read_idx++];
        if (code == 0x00u) {
            return -1; /* Unexpected frame delimiter inside COBS payload */
        }

        size_t copy_len = (size_t)(code - 1u);
        if (read_idx + copy_len > src_len) {
            return -1; /* Truncated COBS block */
        }
        if (write_idx + copy_len > dst_cap) {
            return -1; /* Output buffer too small */
        }

        for (size_t i = 0; i < copy_len; i++) {
            uint8_t b = src[read_idx++];
            if (b == 0x00u) {
                return -1; /* Zero byte cannot appear inside COBS body */
            }
            dst[write_idx++] = b;
        }

        /* Emit implicit zero unless this was a full 254-byte run or end of frame */
        if (code < 0xFFu && read_idx < src_len) {
            if (write_idx >= dst_cap) {
                return -1;
            }
            dst[write_idx++] = 0x00u;
        }
    }

    return (int)write_idx;
}

size_t am62_raw_frame_encode(const uint8_t *payload, size_t payload_len,
                             uint8_t *wire_out, size_t wire_cap) {
    if (!wire_out || (!payload && payload_len > 0) || payload_len > AM62_RAW_MAX_PAYLOAD) {
        return 0;
    }
    const size_t total_raw = payload_len + AM62_RAW_CRC_LEN;
    if (wire_cap < AM62_RAW_COBS_MAX_ENC(total_raw)) {
        return 0;
    }

    /* Stream-encode payload + 2-byte big-endian CRC16 directly into COBS without
     * an intermediate memcpy of the payload (zero extra buffer copy!). */
    uint16_t crc = am62_crc16_ccitt(payload, payload_len);
    uint8_t crc_bytes[2] = { (uint8_t)(crc >> 8), (uint8_t)(crc & 0xFFu) };

    size_t code_idx  = 0;
    size_t write_idx = 1;
    uint8_t code     = 1u;

    for (size_t i = 0; i < total_raw; i++) {
        uint8_t b = (i < payload_len) ? payload[i] : crc_bytes[i - payload_len];
        if (b == 0x00u) {
            wire_out[code_idx] = code;
            code_idx = write_idx++;
            code = 1u;
        } else {
            wire_out[write_idx++] = b;
            code++;
            if (code == 0xFFu) {
                wire_out[code_idx] = code;
                if (i + 1u < total_raw) {
                    code_idx = write_idx++;
                    code = 1u;
                } else {
                    wire_out[write_idx++] = 0x00u; /* Frame delimiter */
                    return write_idx;
                }
            }
        }
    }

    wire_out[code_idx] = code;
    wire_out[write_idx++] = 0x00u; /* Frame delimiter */
    return write_idx;
}

int am62_raw_frame_decode(const uint8_t *wire_in, size_t wire_len,
                          uint8_t *payload_out, size_t payload_cap) {
    if (!wire_in || !payload_out || wire_len == 0) {
        return -1;
    }
    /* Strip single trailing 0x00 delimiter if present */
    if (wire_in[wire_len - 1u] == 0x00u) {
        wire_len--;
    }
    if (wire_len == 0) {
        return -1;
    }

    uint8_t tmp[AM62_RAW_MAX_FRAME];
    int dec_len = am62_cobs_decode(wire_in, wire_len, tmp, sizeof(tmp));
    if (dec_len < (int)AM62_RAW_CRC_LEN) {
        return -1;
    }

    size_t plen = (size_t)dec_len - AM62_RAW_CRC_LEN;
    if (plen > payload_cap) {
        return -1;
    }

    uint16_t rx_crc   = (uint16_t)(((uint16_t)tmp[plen] << 8) | tmp[plen + 1u]);
    uint16_t calc_crc = am62_crc16_ccitt(tmp, plen);
    if (rx_crc != calc_crc) {
        return -1;
    }

    if (plen > 0) {
        memcpy(payload_out, tmp, plen);
    }
    return (int)plen;
}

size_t am62_raw_encode_pkt(const am62_pkt_hdr_t *host_hdr,
                           const uint8_t *payload,
                           uint16_t payload_len,
                           uint8_t *wire_out,
                           size_t wire_cap) {
    if (!host_hdr || !wire_out || payload_len > AM62_MAX_PAYLOAD) {
        return 0;
    }
    am62_pkt_hdr_t net_hdr = *host_hdr;
    net_hdr.payload_len  = htons(host_hdr->payload_len);
    net_hdr.sym_id       = htonl(host_hdr->sym_id);
    net_hdr.win_base_off = htons(host_hdr->win_base_off);
    net_hdr.seed_or_ts   = htons(host_hdr->seed_or_ts);

    uint8_t raw[sizeof(am62_pkt_hdr_t) + AM62_MAX_PAYLOAD];
    memcpy(raw, &net_hdr, sizeof(net_hdr));
    if (payload_len > 0 && payload) {
        memcpy(raw + sizeof(net_hdr), payload, payload_len);
    }
    return am62_raw_frame_encode(raw, sizeof(net_hdr) + payload_len, wire_out, wire_cap);
}

size_t am62_raw_encode_telemetry(const am62_telemetry_t *net_telem,
                                 uint8_t *wire_out,
                                 size_t wire_cap) {
    if (!net_telem || !wire_out) {
        return 0;
    }
    return am62_raw_frame_encode((const uint8_t *)net_telem, sizeof(*net_telem),
                                 wire_out, wire_cap);
}

void am62_raw_rx_init(am62_raw_rx_t *rx) {
    if (!rx) return;
    memset(rx, 0, sizeof(*rx));
}

void am62_raw_rx_reset(am62_raw_rx_t *rx) {
    if (!rx) return;
    rx->rx_len = 0;
    rx->overflowed = false;
}

size_t am62_raw_rx_feed(am62_raw_rx_t *rx,
                        const uint8_t *bytes,
                        size_t len,
                        am62_raw_frame_cb cb,
                        void *user_ctx) {
    if (!rx || !bytes || len == 0) {
        return 0;
    }

    size_t delivered = 0;
    rx->bytes_rx += len;

    uint8_t dec_buf[AM62_RAW_MAX_FRAME];

    for (size_t i = 0; i < len; i++) {
        uint8_t b = bytes[i];
        if (b == 0x00u) {
            if (rx->overflowed) {
                rx->overflow_errors++;
                rx->overflowed = false;
                rx->rx_len = 0;
                continue;
            }
            if (rx->rx_len == 0) {
                continue; /* Ignore consecutive 0x00 sync delimiters */
            }

            int dec_len = am62_cobs_decode(rx->rx_buf, rx->rx_len, dec_buf, sizeof(dec_buf));
            rx->rx_len = 0;

            if (dec_len < (int)AM62_RAW_CRC_LEN) {
                rx->cobs_errors++;
                continue;
            }

            size_t plen = (size_t)dec_len - AM62_RAW_CRC_LEN;
            uint16_t rx_crc   = (uint16_t)(((uint16_t)dec_buf[plen] << 8) | dec_buf[plen + 1u]);
            uint16_t calc_crc = am62_crc16_ccitt(dec_buf, plen);
            if (rx_crc != calc_crc) {
                rx->crc_errors++;
                continue;
            }

            rx->frames_ok++;
            delivered++;
            if (cb) {
                cb(dec_buf, plen, user_ctx);
            }
        } else if (!rx->overflowed) {
            if (rx->rx_len < sizeof(rx->rx_buf)) {
                rx->rx_buf[rx->rx_len++] = b;
            } else {
                rx->overflowed = true;
                rx->rx_len = 0;
            }
        }
    }

    return delivered;
}
