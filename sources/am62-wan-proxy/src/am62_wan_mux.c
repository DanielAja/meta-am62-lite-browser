/*
 * SPDX-License-Identifier: MIT
 *
 * am62_wan_mux.c - Priority-Multiplexed Wire Framer + Hardware CRC32C + Optional Zstd
 */

#include "am62_wan_mux.h"

#include <string.h>
#include <sys/socket.h>
#include <netinet/in.h>

#if defined(__ARM_FEATURE_CRC32)
#include <arm_acle.h>
#endif

#ifdef HAVE_ZSTD
#include <zstd.h>
#endif

static inline void store_le16(uint8_t *p, uint16_t v) {
    p[0] = (uint8_t)(v & 0xFFU);
    p[1] = (uint8_t)((v >> 8) & 0xFFU);
}

static inline uint16_t load_le16(const uint8_t *p) {
    return (uint16_t)p[0] | ((uint16_t)p[1] << 8);
}

static inline void store_le32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v & 0xFFU);
    p[1] = (uint8_t)((v >> 8) & 0xFFU);
    p[2] = (uint8_t)((v >> 16) & 0xFFU);
    p[3] = (uint8_t)((v >> 24) & 0xFFU);
}

static inline uint32_t load_le32(const uint8_t *p) {
    return (uint32_t)p[0] |
           ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

#if !defined(__ARM_FEATURE_CRC32)
/* Standard 256-entry Castagnoli (0x82F63B78) CRC32C lookup table */
static const uint32_t AM62_CRC32C_TABLE[256] = {
    0x00000000U, 0xF26B8303U, 0xE13B70F7U, 0x1350F3F4U,
    0xC79A971FU, 0x35F1141CU, 0x26A1E7E8U, 0xD4CA64EBU,
    0x8AD958CFU, 0x78B2DBCCU, 0x6BE22838U, 0x9989AB3BU,
    0x4D43CFD0U, 0xBF284CD3U, 0xAC78BF27U, 0x5E133C24U,
    0x105EC76FU, 0xE235446CU, 0xF165B798U, 0x030E349BU,
    0xD7C45070U, 0x25AFD373U, 0x36FF2087U, 0xC494A384U,
    0x9A879FA0U, 0x68EC1CA3U, 0x7BBCEF57U, 0x89D76C54U,
    0x5D1D08BFU, 0xAF768BBCU, 0xBC267848U, 0x4E4DFB4BU,
    0x20BD8EDEU, 0xD2D60DDDU, 0xC186FE29U, 0x33ED7D2AU,
    0xE72719C1U, 0x154C9AC2U, 0x061C6936U, 0xF477EA35U,
    0xAA64D611U, 0x580F5512U, 0x4B5FA6E6U, 0xB93425E5U,
    0x6DFE410EU, 0x9F95C20DU, 0x8CC531F9U, 0x7EAEB2FAU,
    0x30E349B1U, 0xC288CAB2U, 0xD1D83946U, 0x23B3BA45U,
    0xF779DEAEU, 0x05125DADU, 0x1642AE59U, 0xE4292D5AU,
    0xBA3A117EU, 0x4851927DU, 0x5B016189U, 0xA96AE28AU,
    0x7DA08661U, 0x8FCB0562U, 0x9C9BF696U, 0x6EF07595U,
    0x417B1DBCU, 0xB3109EBFU, 0xA0406D4BU, 0x522BEE48U,
    0x86E18AA3U, 0x748A09A0U, 0x67DAFA54U, 0x95B17957U,
    0xCBA24573U, 0x39C9C670U, 0x2A993584U, 0xD8F2B687U,
    0x0C38D26CU, 0xFE53516FU, 0xED03A29BU, 0x1F682198U,
    0x5125DAD3U, 0xA34E59D0U, 0xB01EAA24U, 0x42752927U,
    0x96BF4DCCU, 0x64D4CECFU, 0x77843D3BU, 0x85EFBE38U,
    0xDBFC821CU, 0x2997011FU, 0x3AC7F2EBU, 0xC8AC71E8U,
    0x1C661503U, 0xEE0D9600U, 0xFD5D65F4U, 0x0F36E6F7U,
    0x61C69362U, 0x93AD1061U, 0x80FDE395U, 0x72966096U,
    0xA65C047DU, 0x5437877EU, 0x4767748AU, 0xB50CF789U,
    0xEB1FCBADU, 0x197448AEU, 0x0A24BB5AU, 0xF84F3859U,
    0x2C855CB2U, 0xDEEEDFB1U, 0xCDBE2C45U, 0x3FD5AF46U,
    0x7198540DU, 0x83F3D70EU, 0x90A324FAU, 0x62C8A7F9U,
    0xB602C312U, 0x44694011U, 0x5739B3E5U, 0xA55230E6U,
    0xFB410CC2U, 0x092A8FC1U, 0x1A7A7C35U, 0xE811FF36U,
    0x3CDB9BDDU, 0xCEB018DEU, 0xDDE0EB2AU, 0x2F8B6829U,
    0x82F63B78U, 0x709DB87BU, 0x63CD4B8FU, 0x91A6C88CU,
    0x456CAC67U, 0xB7072F64U, 0xA457DC90U, 0x563C5F93U,
    0x082F63B7U, 0xFA44E0B4U, 0xE9141340U, 0x1B7F9043U,
    0xCFB5F4A8U, 0x3DDE77ABU, 0x2E8E845FU, 0xDCE5075CU,
    0x92A8FC17U, 0x60C37F14U, 0x73938CE0U, 0x81F80FE3U,
    0x55326B08U, 0xA759E80BU, 0xB4091BFFU, 0x466298FCU,
    0x1871A4D8U, 0xEA1A27DBU, 0xF94AD42FU, 0x0B21572CU,
    0xDFEB33C7U, 0x2D80B0C4U, 0x3ED04330U, 0xCCBBC033U,
    0xA24BB5A6U, 0x502036A5U, 0x4370C551U, 0xB11B4652U,
    0x65D122B9U, 0x97BAA1BAU, 0x84EA524EU, 0x7681D14DU,
    0x2892ED69U, 0xDAF96E6AU, 0xC9A99D9EU, 0x3BC21E9DU,
    0xEF087A76U, 0x1D63F975U, 0x0E330A81U, 0xFC588982U,
    0xB21572C9U, 0x407EF1CAU, 0x532E023EU, 0xA145813DU,
    0x758FE5D6U, 0x87E466D5U, 0x94B49521U, 0x66DF1622U,
    0x38CC2A06U, 0xCAA7A905U, 0xD9F75AF1U, 0x2B9CD9F2U,
    0xFF56BD19U, 0x0D3D3E1AU, 0x1E6DCDEEU, 0xEC064EEDU,
    0xC38D26C4U, 0x31E6A5C7U, 0x22B65633U, 0xD0DDD530U,
    0x0417B1DBU, 0xF67C32D8U, 0xE52CC12CU, 0x1747422FU,
    0x49547E0BU, 0xBB3FFD08U, 0xA86F0EFCU, 0x5A048DFFU,
    0x8ECEE914U, 0x7CA56A17U, 0x6FF599E3U, 0x9D9E1AE0U,
    0xD3D3E1ABU, 0x21B862A8U, 0x32E8915CU, 0xC083125FU,
    0x144976B4U, 0xE622F5B7U, 0xF5720643U, 0x07198540U,
    0x590AB964U, 0xAB613A67U, 0xB831C993U, 0x4A5A4A90U,
    0x9E902E7BU, 0x6CFBAD78U, 0x7FAB5E8CU, 0x8DC0DD8FU,
    0xE330A81AU, 0x115B2B19U, 0x020BD8EDU, 0xF0605BEEU,
    0x24AA3F05U, 0xD6C1BC06U, 0xC5914FF2U, 0x37FACCF1U,
    0x69E9F0D5U, 0x9B8273D6U, 0x88D28022U, 0x7AB90321U,
    0xAE7367CAU, 0x5C18E4C9U, 0x4F48173DU, 0xBD23943EU,
    0xF36E6F75U, 0x0105EC76U, 0x12551F82U, 0xE03E9C81U,
    0x34F4F86AU, 0xC69F7B69U, 0xD5CF889DU, 0x27A40B9EU,
    0x79B737BAU, 0x8BDCB4B9U, 0x988C474DU, 0x6AE7C44EU,
    0xBE2DA0A5U, 0x4C4623A6U, 0x5F16D052U, 0xAD7D5351U
};
#endif

uint32_t am62_crc32c_update(uint32_t crc, const uint8_t *data, size_t len) {
    uint32_t c = ~crc;
    size_t i = 0U;

#if defined(__ARM_FEATURE_CRC32)
    for (; i + 8U <= len; i += 8U) {
        uint64_t v = 0;
        memcpy(&v, data + i, sizeof(v));
        c = __crc32cd(c, v);
    }
    for (; i < len; ++i) {
        c = __crc32cb(c, data[i]);
    }
#else
    for (; i < len; ++i) {
        c = AM62_CRC32C_TABLE[(c ^ data[i]) & 0xFFU] ^ (c >> 8);
    }
#endif

    return ~c;
}

uint32_t am62_crc32c(const uint8_t *data, size_t len) {
    return am62_crc32c_update(0U, data, len);
}

void am62_mux_scheduler_init(am62_mux_scheduler_t *sched) {
    if (!sched) {
        return;
    }
    memset(sched, 0, sizeof(*sched));
}

am62_mux_status_t am62_mux_enqueue(
    am62_mux_scheduler_t *sched,
    am62_prio_t           prio,
    uint8_t               flags,
    uint16_t              stream_id,
    const uint8_t        *payload,
    uint16_t              payload_len
) {
    if (!sched || prio < 0 || prio >= AM62_PRIO_COUNT || (!payload && payload_len > 0U)) {
        return AM62_MUX_ERR_ARG;
    }

    am62_mux_ring_t *q = &sched->queues[prio];
    if (q->count >= AM62_MUX_QUEUE_CAP) {
        return AM62_MUX_ERR_FULL;
    }

    am62_mux_frame_t *slot = &q->slots[q->tail];
    slot->prio = prio;
    slot->flags = (uint8_t)(flags & (uint8_t)~AM62_MUX_PRIO_MASK);
    slot->stream_id = stream_id;
    slot->seq = sched->next_seq[prio]++;
    slot->payload = payload;
    slot->payload_len = payload_len;

    q->tail = (q->tail + 1U) % AM62_MUX_QUEUE_CAP;
    q->count++;
    return AM62_MUX_OK;
}

am62_mux_status_t am62_mux_dequeue(
    am62_mux_scheduler_t *sched,
    am62_mux_frame_t     *out_frame
) {
    if (!sched || !out_frame) {
        return AM62_MUX_ERR_ARG;
    }

    /* Strict priority preemption: check Priority 0 -> 1 -> 2 */
    for (int p = 0; p < AM62_PRIO_COUNT; ++p) {
        am62_mux_ring_t *q = &sched->queues[p];
        if (q->count > 0U) {
            *out_frame = q->slots[q->head];
            q->head = (q->head + 1U) % AM62_MUX_QUEUE_CAP;
            q->count--;
            return AM62_MUX_OK;
        }
    }

    return AM62_MUX_ERR_EMPTY;
}

uint32_t am62_mux_pending(const am62_mux_scheduler_t *sched, am62_prio_t prio) {
    if (!sched || prio < 0 || prio >= AM62_PRIO_COUNT) {
        return 0U;
    }
    return sched->queues[prio].count;
}

am62_mux_status_t am62_mux_encode_frame(
    const am62_mux_frame_t *frame,
    uint8_t                *wire_buf,
    size_t                  wire_cap,
    size_t                 *wire_len
) {
    if (!frame || !wire_buf || !wire_len || frame->prio < 0 || frame->prio >= AM62_PRIO_COUNT ||
        (!frame->payload && frame->payload_len > 0U)) {
        return AM62_MUX_ERR_ARG;
    }

    if (wire_cap < AM62_MUX_OVERHEAD) {
        return AM62_MUX_ERR_OVERFLOW;
    }

    uint8_t flags = (uint8_t)(frame->flags & (uint8_t)~AM62_MUX_PRIO_MASK);
    size_t out_payload_len = frame->payload_len;
    uint8_t *payload_dst = wire_buf + AM62_MUX_HDR_SIZE;
    size_t payload_avail = wire_cap - AM62_MUX_OVERHEAD;

#ifdef HAVE_ZSTD
    if ((flags & AM62_MUX_FLAG_ZSTD) && frame->payload_len > 0U) {
        size_t zres = ZSTD_compress(payload_dst, payload_avail, frame->payload, frame->payload_len, 1);
        if (!ZSTD_isError(zres) && zres < frame->payload_len && zres <= AM62_MUX_MAX_PAYLOAD) {
            out_payload_len = zres;
        } else {
            /* Fall back to uncompressed if Zstd didn't shrink payload */
            flags = (uint8_t)(flags & (uint8_t)~AM62_MUX_FLAG_ZSTD);
            if (frame->payload_len > payload_avail) {
                return AM62_MUX_ERR_OVERFLOW;
            }
            memcpy(payload_dst, frame->payload, frame->payload_len);
            out_payload_len = frame->payload_len;
        }
    } else
#endif
    {
        flags = (uint8_t)(flags & (uint8_t)~AM62_MUX_FLAG_ZSTD);
        if (frame->payload_len > payload_avail) {
            return AM62_MUX_ERR_OVERFLOW;
        }
        if (frame->payload_len > 0U) {
            memcpy(payload_dst, frame->payload, frame->payload_len);
        }
        out_payload_len = frame->payload_len;
    }

    /* 8-byte compact wire header */
    wire_buf[0] = (uint8_t)AM62_MUX_MAGIC;
    wire_buf[1] = (uint8_t)((uint8_t)frame->prio | flags);
    store_le16(wire_buf + 2, frame->stream_id);
    store_le16(wire_buf + 4, (uint16_t)out_payload_len);
    store_le16(wire_buf + 6, frame->seq);

    /* 4-byte Castagnoli CRC32C over header + payload */
    size_t body_len = AM62_MUX_HDR_SIZE + out_payload_len;
    uint32_t crc = am62_crc32c(wire_buf, body_len);
    store_le32(wire_buf + body_len, crc);

    *wire_len = body_len + AM62_MUX_CRC_SIZE;
    return AM62_MUX_OK;
}

am62_mux_status_t am62_mux_decode_frame(
    const uint8_t  *wire_buf,
    size_t          wire_len,
    am62_mux_hdr_t *out_hdr,
    uint8_t        *payload_out,
    size_t          payload_cap,
    size_t         *payload_len,
    size_t         *wire_consumed
) {
    if (!wire_buf || !out_hdr || !payload_len || !wire_consumed) {
        return AM62_MUX_ERR_ARG;
    }

    if (wire_len < AM62_MUX_OVERHEAD) {
        return AM62_MUX_ERR_TRUNC;
    }

    if (wire_buf[0] != (uint8_t)AM62_MUX_MAGIC) {
        return AM62_MUX_ERR_MAGIC;
    }

    am62_mux_hdr_t hdr;
    hdr.magic = wire_buf[0];
    hdr.prio_flags = wire_buf[1];
    hdr.stream_id = load_le16(wire_buf + 2);
    hdr.payload_len = load_le16(wire_buf + 4);
    hdr.seq = load_le16(wire_buf + 6);

    size_t total_frame = AM62_MUX_HDR_SIZE + (size_t)hdr.payload_len + AM62_MUX_CRC_SIZE;
    if (wire_len < total_frame) {
        return AM62_MUX_ERR_TRUNC;
    }

    uint32_t expected_crc = load_le32(wire_buf + AM62_MUX_HDR_SIZE + hdr.payload_len);
    uint32_t actual_crc = am62_crc32c(wire_buf, AM62_MUX_HDR_SIZE + (size_t)hdr.payload_len);
    if (expected_crc != actual_crc) {
        return AM62_MUX_ERR_CRC;
    }

    const uint8_t *raw_payload = wire_buf + AM62_MUX_HDR_SIZE;
    if (hdr.prio_flags & AM62_MUX_FLAG_ZSTD) {
#ifdef HAVE_ZSTD
        size_t dlen = ZSTD_decompress(payload_out, payload_cap, raw_payload, hdr.payload_len);
        if (ZSTD_isError(dlen)) {
            return AM62_MUX_ERR_ZSTD;
        }
        *payload_len = dlen;
#else
        return AM62_MUX_ERR_ZSTD;
#endif
    } else {
        if (hdr.payload_len > payload_cap) {
            return AM62_MUX_ERR_OVERFLOW;
        }
        if (hdr.payload_len > 0U && payload_out) {
            memcpy(payload_out, raw_payload, hdr.payload_len);
        }
        *payload_len = hdr.payload_len;
    }

    *out_hdr = hdr;
    *wire_consumed = total_frame;
    return AM62_MUX_OK;
}

int am62_mux_dscp_for_prio(am62_prio_t prio) {
    switch (prio) {
        case AM62_PRIO_INTERACTIVE: return AM62_DSCP_EF;
        case AM62_PRIO_ASSET:       return AM62_DSCP_AF21;
        case AM62_PRIO_BULK:        return AM62_DSCP_AF41;
        default:                    return 0;
    }
}

int am62_mux_set_socket_dscp(int sockfd, am62_prio_t prio) {
    int tos = am62_mux_dscp_for_prio(prio);
    return setsockopt(sockfd, IPPROTO_IP, IP_TOS, &tos, sizeof(tos));
}
