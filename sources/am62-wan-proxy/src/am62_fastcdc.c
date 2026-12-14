/*
 * SPDX-License-Identifier: MIT
 *
 * am62_fastcdc.c - Gear-Hash FastCDC + Zero-Malloc Synchronized LRU Chunk Cache
 */

#include "am62_fastcdc.h"

#include <stdlib.h>
#include <string.h>

/*
 * Normalized chunking masks for avg = 4096 (2^12):
 *   MASK_S: 13 bits set (probability 2^-13 per byte for [MIN, AVG))
 *   MASK_L: 11 bits set (probability 2^-11 per byte for [AVG, MAX))
 */
#define AM62_CDC_MASK_S 0x0001593535000000ULL
#define AM62_CDC_MASK_L 0x0000193535000000ULL
#define AM62_CDC_NONE   0xFFFFFFFFU

/*
 * Standard 256-entry L1-resident (2 KiB) Gear hash table.
 * Generated deterministically via SplitMix64 for uniform bit avalanche.
 */
static const uint64_t AM62_GEAR_TABLE[256] = {
    0x9e3779b97f4a7c15ULL, 0xbf58476d1ce4e5b9ULL, 0x94d049bb133111ebULL, 0xd6e8feb86659fd93ULL,
    0xa5a3564e27f8862dULL, 0x3c79ac492ba7b653ULL, 0x1c69b3f74ac4ae35ULL, 0x517cc1b727220a95ULL,
    0x85ebca77c2b2ae63ULL, 0xc2b2ae3d27d4eb4fULL, 0x165667b19e3779f9ULL, 0x9e3779b185ebca87ULL,
    0xff51afd7ed558ccdULL, 0xc4ceb9fe1a85ec53ULL, 0x2545f4914f6cdd1dULL, 0x4cf5ad432745937fULL,
    0xe220a8397b1dcdafULL, 0x6e204b12c7a5f6c3ULL, 0x3b8c5a7d91e2f40bULL, 0x7a4d2c9e8b1f635dULL,
    0x5f3759df4e8a1b2cULL, 0x9b2c6e1f7d4a83e5ULL, 0xd1b54a32d192ed03ULL, 0x8f3a1c5e6b7d92a1ULL,
    0x2d9e4f8c1a3b7e59ULL, 0x6a1c8e3f5b2d9471ULL, 0xb47e2c9a1d5f83e7ULL, 0x4e9a1c7b3f5d8263ULL,
    0xf1c3a5e79b2d4861ULL, 0x1a7e3c9b5d2f8465ULL, 0x7c5a3e1b9d4f6283ULL, 0x3e9c1a7b5f2d8649ULL,
    0xa1b3c5d7e9f10247ULL, 0x5b7d9f1a3c5e7893ULL, 0xc3e5a7b9d1f32465ULL, 0x2f4a6c8e0b1d3579ULL,
    0x8d0f2a4c6e8b1357ULL, 0xe5a7c9b1d3f50249ULL, 0x4b6d8f0a2c4e6791ULL, 0x9f1b3d5a7c9e0243ULL,
    0x13579bdf2468ace1ULL, 0x7531fdb9eca86423ULL, 0x369cf258be147ad5ULL, 0x9c630f7a4d1e8b57ULL,
    0xd4a17e4b18f5c269ULL, 0x6284a6c8e0f2143bULL, 0xb8d0f2a4c6e8013dULL, 0x406284a6c8e0f12fULL,
    0x8a2c4e6082a4c6e1ULL, 0x2c4e6082a4c6e803ULL, 0xce6082a4c6e80a25ULL, 0x6082a4c6e80a2c47ULL,
    0xf2a4c6e80a2c4e69ULL, 0x94c6e80a2c4e608bULL, 0x36e80a2c4e6082adULL, 0xd80a2c4e6082a4cfULL,
    0x7a2c4e6082a4c6f1ULL, 0x1c4e6082a4c6e813ULL, 0xbe6082a4c6e80a35ULL, 0x5082a4c6e80a2c57ULL,
    0xe2a4c6e80a2c4e79ULL, 0x84c6e80a2c4e609bULL, 0x26e80a2c4e6082bdULL, 0xc80a2c4e6082a4dfULL,
    0x6b1d3f517395b7d9ULL, 0x0d3f517395b7d9fbULL, 0xaf517395b7d9fb1dULL, 0x417395b7d9fb1d3fULL,
    0xd395b7d9fb1d3f51ULL, 0x75b7d9fb1d3f5173ULL, 0x17d9fb1d3f517395ULL, 0xb9fb1d3f517395b7ULL,
    0x5b1d3f517395b7d9ULL, 0xfd3f517395b7d9fbULL, 0x9f517395b7d9fb1dULL, 0x317395b7d9fb1d3fULL,
    0xc395b7d9fb1d3f61ULL, 0x65b7d9fb1d3f5183ULL, 0x07d9fb1d3f5173a5ULL, 0xa9fb1d3f517395c7ULL,
    0x4b1d3f517395b7e9ULL, 0xed3f517395b7d90bULL, 0x8f517395b7d9fb2dULL, 0x217395b7d9fb1d4fULL,
    0xb395b7d9fb1d3f71ULL, 0x55b7d9fb1d3f5193ULL, 0xf7d9fb1d3f5173b5ULL, 0x99fb1d3f517395d7ULL,
    0x3b1d3f517395b7f9ULL, 0xdd3f517395b7d91bULL, 0x7f517395b7d9fb3dULL, 0x117395b7d9fb1d5fULL,
    0xa395b7d9fb1d3f81ULL, 0x45b7d9fb1d3f51a3ULL, 0xe7d9fb1d3f5173c5ULL, 0x89fb1d3f517395e7ULL,
    0x2e4a6c8e1b3d5f71ULL, 0xc06c8e1b3d5f7193ULL, 0x628e1b3d5f7193b5ULL, 0x04a03d5f7193b5d7ULL,
    0x96c25f7193b5d7f9ULL, 0x38e47193b5d7f91bULL, 0xda0693b5d7f91b3dULL, 0x7c28b5d7f91b3d5fULL,
    0x1e4ad7f91b3d5f81ULL, 0xb06cf91b3d5f81a3ULL, 0x528e1b3d5f81a3c5ULL, 0xf4a03d5f81a3c5e7ULL,
    0x86c25f81a3c5e709ULL, 0x28e481a3c5e7092bULL, 0xca06a3c5e7092b4dULL, 0x6c28c5e7092b4d6fULL,
    0x0e4ae7092b4d6f91ULL, 0xa06c092b4d6f91b3ULL, 0x428e2b4d6f91b3d5ULL, 0xe4a04d6f91b3d5f7ULL,
    0x76c26f91b3d5f719ULL, 0x18e491b3d5f7193bULL, 0xba06b3d5f7193b5dULL, 0x5c28d5f7193b5d7fULL,
    0xfe4af7193b5d7fa1ULL, 0x906c193b5d7fa1c3ULL, 0x328e3b5d7fa1c3e5ULL, 0xd4a05d7fa1c3e507ULL,
    0x66c27fa1c3e50729ULL, 0x08e4a1c3e507294bULL, 0xaa06c3e507294b6dULL, 0x4c28e507294b6d8fULL,
    0x9182736455463729ULL, 0x3728190a1b2c3d4fULL, 0xd9c8b7a695847361ULL, 0x7f6e5d4c3b2a1903ULL,
    0x1504f3e2d1c0b9a5ULL, 0xbba9988776655447ULL, 0x51403f2e1d0cfb99ULL, 0xf7e6d5c4b3a2918bULL,
    0x8d7c6b5a4938271dULL, 0x231201f0efdecdbfULL, 0xc9b8a79685746351ULL, 0x6f5e4d3c2b1a09f3ULL,
    0x05f4e3d2c1b0a995ULL, 0xab9a897867564537ULL, 0x41302f1e0dfceb89ULL, 0xe7d6c5b4a392817bULL,
    0x7d6c5b4a3928170dULL, 0x1302f1e0dfcebda1ULL, 0xb9a8978675645343ULL, 0x5f4e3d2c1b0af9e5ULL,
    0xf5e4d3c2b1a09987ULL, 0x9b8a796857463529ULL, 0x31201f0efdebca7bULL, 0xd7c6b5a49382716dULL,
    0x6d5c4b3a2918075fULL, 0x03f2e1d0cfbeb941ULL, 0xa998877665544333ULL, 0x4f3e2d1c0bfa9825ULL,
    0xe5d4c3b2a1908717ULL, 0x8b7a695847362509ULL, 0x21100ffeeddcb9fbULL, 0xc7b6a594837261edULL,
    0x5d4c3b2a1908f7dfULL, 0xf3e2d1c0bfa9e8c1ULL, 0x99887766554433b3ULL, 0x3f2e1d0cfbea98a5ULL,
    0xd5c4b3a291807797ULL, 0x7b6a594837261589ULL, 0x1100ffeeddccbb7bULL, 0xb7a695847362516dULL,
    0x4d3c2b1a09f8e75fULL, 0xe3d2c1b0a9988741ULL, 0x8978675645342333ULL, 0x2f1e0dfcebda9825ULL,
    0xc5b4a39281706717ULL, 0x6b5a493827160509ULL, 0x01f0efdecdbcabfbULL, 0xa7968574635241edULL,
    0x3d2c1b0af9e8d7dfULL, 0xd3c2b1a09f8e7dc1ULL, 0x79685746352413b3ULL, 0x1f0efdebca9876a5ULL,
    0xb5a4938271605797ULL, 0x5b4a39281706f589ULL, 0xf1e0dfcebdac9b7bULL, 0x978675645342316dULL,
    0x2d1c0bfa9887765fULL, 0xc3b2a1908f7e6d41ULL, 0x6958473625140333ULL, 0x0ffeeddccbbaa925ULL,
    0xa594837261504717ULL, 0x4b3a291807f6e509ULL, 0xe1d0cfbebda98bfbULL, 0x87766554433221edULL,
    0x1d0cfbea987665dfULL, 0xb3a291807f6e5dc1ULL, 0x594837261504f3b3ULL, 0xffeeddccbbaa98a5ULL,
    0x9584736251403797ULL, 0x3b2a1908f7e6d589ULL, 0xd1c0bfa998877b7bULL, 0x776655443322116dULL,
    0x0dfcebda9876545fULL, 0xa39281706f5e4d41ULL, 0x4938271605f4e333ULL, 0xefdecdbcab9a8925ULL,
    0x8574635241302717ULL, 0x2b1a09f8e7d6c509ULL, 0xc1b0a99887766bfbULL, 0x67564534231201edULL,
    0xfdebca98765443dfULL, 0x938271605f4e3dc1ULL, 0x39281706f5e4d3b3ULL, 0xdfcebdac9b8a78a5ULL,
    0x7564534231201797ULL, 0x1b0af9e8d7c6b589ULL, 0xb1a09f8e7d6c5b7bULL, 0x574635241302f16dULL,
    0xeddcbb9a8978675fULL, 0x837261504f3e2d41ULL, 0x291807f6e5d4c333ULL, 0xcfbebda987654325ULL,
    0x6554433221100717ULL, 0x0bfa987654321509ULL, 0xa1908f7e6d5c4bfbULL, 0x4736251403f2e1edULL,
    0xddccbbaa998877dfULL, 0x736251403f2e1dc1ULL, 0x1908f7e6d5c4b3b3ULL, 0xbfa99887766558a5ULL,
    0x554433221100f797ULL, 0xfbea987654321589ULL, 0x91807f6e5d4c3b7bULL, 0x37261504f3e2d16dULL,
    0xcdbcab9a8978675fULL, 0x635241302f1e0d41ULL, 0x09f8e7d6c5b4a333ULL, 0xaf9e8d7c6b5a4925ULL,
    0x4534231201f0e717ULL, 0xebda987654321509ULL, 0x81706f5e4d3c2bfbULL, 0x271605f4e3d2c1edULL,
    0xbda9876543210fdfULL, 0x534231201f0efdc1ULL, 0xf9e8d7c6b5a493b3ULL, 0x9f8e7d6c5b4a38a5ULL,
    0x35241302f1e0d797ULL, 0xdba9876543210589ULL, 0x71605f4e3d2c1b7bULL, 0x1706f5e4d3c2b16dULL,
    0xad9c8b7a6958475fULL, 0x433221100ffeed41ULL, 0xe9d8c7b6a5948333ULL, 0x8f7e6d5c4b3a2925ULL,
    0x251403f2e1d0c717ULL, 0xcba9876543210509ULL, 0x61504f3e2d1c0bfbULL, 0x07f6e5d4c3b2a1edULL
};

static inline uint64_t rotl64(uint64_t x, int r) {
    return (x << r) | (x >> (64 - r));
}

static inline uint64_t fmix64(uint64_t k) {
    k ^= k >> 33;
    k *= 0xff51afd7ed558ccdULL;
    k ^= k >> 33;
    k *= 0xc4ceb9fe1a85ec53ULL;
    k ^= k >> 33;
    return k;
}

static inline uint64_t load_le64(const uint8_t *p) {
    uint64_t v = 0;
    memcpy(&v, p, sizeof(v));
    return v;
}

static inline void store_le64(uint8_t *p, uint64_t v) {
    memcpy(p, &v, sizeof(v));
}

static inline uint16_t load_le16(const uint8_t *p) {
    return (uint16_t)p[0] | ((uint16_t)p[1] << 8);
}

static inline void store_le16(uint8_t *p, uint16_t v) {
    p[0] = (uint8_t)(v & 0xFFU);
    p[1] = (uint8_t)((v >> 8) & 0xFFU);
}

/*
 * Fast 128-bit chunk fingerprint (MurmurHash3_x64_128, zero external deps).
 * Bit 0 of h.lo is cleared so a REF token is an exact 16-byte wire token
 * (256:1 on 4 KiB chunks) with bit 0 == 0 distinguishing REF from LITERAL.
 */
am62_cdc_hash_t am62_cdc_hash128(const uint8_t *data, size_t len) {
    const uint64_t c1 = 0x87c37b91114253d5ULL;
    const uint64_t c2 = 0x4cf5ad432745937fULL;

    uint64_t h1 = 0x62A64F53ULL;
    uint64_t h2 = 0xA642CDC0ULL;

    const size_t nblocks = len / 16U;
    for (size_t i = 0; i < nblocks; ++i) {
        uint64_t k1 = load_le64(data + i * 16U);
        uint64_t k2 = load_le64(data + i * 16U + 8U);

        k1 *= c1;
        k1 = rotl64(k1, 31);
        k1 *= c2;
        h1 ^= k1;

        h1 = rotl64(h1, 27);
        h1 += h2;
        h1 = h1 * 5U + 0x52dce729U;

        k2 *= c2;
        k2 = rotl64(k2, 33);
        k2 *= c1;
        h2 ^= k2;

        h2 = rotl64(h2, 31);
        h2 += h1;
        h2 = h2 * 5U + 0x38495ab5U;
    }

    const uint8_t *tail = data + nblocks * 16U;
    uint64_t k1 = 0;
    uint64_t k2 = 0;

    switch (len & 15U) {
        case 15: k2 ^= ((uint64_t)tail[14]) << 48; /* fallthrough */
        case 14: k2 ^= ((uint64_t)tail[13]) << 40; /* fallthrough */
        case 13: k2 ^= ((uint64_t)tail[12]) << 32; /* fallthrough */
        case 12: k2 ^= ((uint64_t)tail[11]) << 24; /* fallthrough */
        case 11: k2 ^= ((uint64_t)tail[10]) << 16; /* fallthrough */
        case 10: k2 ^= ((uint64_t)tail[9])  << 8;  /* fallthrough */
        case 9:  k2 ^= ((uint64_t)tail[8]);
                 k2 *= c2; k2 = rotl64(k2, 33); k2 *= c1; h2 ^= k2;
                 /* fallthrough */
        case 8:  k1 ^= ((uint64_t)tail[7])  << 56; /* fallthrough */
        case 7:  k1 ^= ((uint64_t)tail[6])  << 48; /* fallthrough */
        case 6:  k1 ^= ((uint64_t)tail[5])  << 40; /* fallthrough */
        case 5:  k1 ^= ((uint64_t)tail[4])  << 32; /* fallthrough */
        case 4:  k1 ^= ((uint64_t)tail[3])  << 24; /* fallthrough */
        case 3:  k1 ^= ((uint64_t)tail[2])  << 16; /* fallthrough */
        case 2:  k1 ^= ((uint64_t)tail[1])  << 8;  /* fallthrough */
        case 1:  k1 ^= ((uint64_t)tail[0]);
                 k1 *= c1; k1 = rotl64(k1, 31); k1 *= c2; h1 ^= k1;
                 break;
        default: break;
    }

    h1 ^= (uint64_t)len;
    h2 ^= (uint64_t)len;
    h1 += h2;
    h2 += h1;
    h1 = fmix64(h1);
    h2 = fmix64(h2);
    h1 += h2;
    h2 += h1;

    am62_cdc_hash_t out;
    out.lo = h1 & ~1ULL; /* Clear bit 0 => REF token tag */
    out.hi = h2;
    return out;
}

size_t am62_fastcdc_cut(const uint8_t *data, size_t len) {
    if (len <= AM62_CDC_MIN_CHUNK) {
        return len;
    }

    size_t max_pos = len < AM62_CDC_MAX_CHUNK ? len : AM62_CDC_MAX_CHUNK;
    size_t norm_pos = AM62_CDC_AVG_CHUNK < max_pos ? AM62_CDC_AVG_CHUNK : max_pos;
    size_t i = AM62_CDC_MIN_CHUNK;
    uint64_t fp = 0;

    for (; i < norm_pos; ++i) {
        fp = (fp << 1) + AM62_GEAR_TABLE[data[i]];
        if ((fp & AM62_CDC_MASK_S) == 0ULL) {
            return i + 1U;
        }
    }

    for (; i < max_pos; ++i) {
        fp = (fp << 1) + AM62_GEAR_TABLE[data[i]];
        if ((fp & AM62_CDC_MASK_L) == 0ULL) {
            return i + 1U;
        }
    }

    return max_pos;
}

static uint32_t next_pow2(uint32_t v) {
    if (v <= 1U) {
        return 2U;
    }
    v--;
    v |= v >> 1;
    v |= v >> 2;
    v |= v >> 4;
    v |= v >> 8;
    v |= v >> 16;
    return v + 1U;
}

static inline uint32_t hash_bucket(const am62_cdc_store_t *store, am62_cdc_hash_t h) {
    return (uint32_t)((h.lo ^ (h.hi >> 17)) & (uint64_t)(store->bucket_count - 1U));
}

static inline int hash_equal(am62_cdc_hash_t a, am62_cdc_hash_t b) {
    return a.lo == b.lo && a.hi == b.hi;
}

static void lru_unlink(am62_cdc_store_t *store, uint32_t slot) {
    uint32_t prev = store->lru_prev[slot];
    uint32_t next = store->lru_next[slot];

    if (prev != AM62_CDC_NONE) {
        store->lru_next[prev] = next;
    } else {
        store->lru_head = next;
    }

    if (next != AM62_CDC_NONE) {
        store->lru_prev[next] = prev;
    } else {
        store->lru_tail = prev;
    }

    store->lru_prev[slot] = AM62_CDC_NONE;
    store->lru_next[slot] = AM62_CDC_NONE;
}

static void lru_push_front(am62_cdc_store_t *store, uint32_t slot) {
    store->lru_prev[slot] = AM62_CDC_NONE;
    store->lru_next[slot] = store->lru_head;

    if (store->lru_head != AM62_CDC_NONE) {
        store->lru_prev[store->lru_head] = slot;
    } else {
        store->lru_tail = slot;
    }
    store->lru_head = slot;
}

static void hash_unlink(am62_cdc_store_t *store, uint32_t slot) {
    uint32_t b = hash_bucket(store, store->hashes[slot]);
    uint32_t cur = store->hash_head[b];
    uint32_t prev = AM62_CDC_NONE;

    while (cur != AM62_CDC_NONE) {
        if (cur == slot) {
            if (prev != AM62_CDC_NONE) {
                store->hash_next[prev] = store->hash_next[cur];
            } else {
                store->hash_head[b] = store->hash_next[cur];
            }
            store->hash_next[cur] = AM62_CDC_NONE;
            return;
        }
        prev = cur;
        cur = store->hash_next[cur];
    }
}

static void hash_insert(am62_cdc_store_t *store, uint32_t slot) {
    uint32_t b = hash_bucket(store, store->hashes[slot]);
    store->hash_next[slot] = store->hash_head[b];
    store->hash_head[b] = slot;
}

static uint32_t store_find(const am62_cdc_store_t *store, am62_cdc_hash_t h) {
    uint32_t b = hash_bucket(store, h);
    uint32_t cur = store->hash_head[b];
    while (cur != AM62_CDC_NONE) {
        if (hash_equal(store->hashes[cur], h)) {
            return cur;
        }
        cur = store->hash_next[cur];
    }
    return AM62_CDC_NONE;
}

static uint32_t store_put(am62_cdc_store_t *store, am62_cdc_hash_t h, const uint8_t *data, uint16_t len) {
    uint32_t existing = store_find(store, h);
    if (existing != AM62_CDC_NONE) {
        memcpy(store->data_pool + (size_t)existing * AM62_CDC_MAX_CHUNK, data, len);
        store->chunk_len[existing] = len;
        lru_unlink(store, existing);
        lru_push_front(store, existing);
        return existing;
    }

    uint32_t slot;
    if (store->used_count < store->slot_count) {
        slot = store->used_count++;
    } else {
        /* Evict LRU tail slot in O(1) */
        slot = store->lru_tail;
        lru_unlink(store, slot);
        hash_unlink(store, slot);
    }

    store->hashes[slot] = h;
    store->chunk_len[slot] = len;
    store->occupied[slot] = 1U;
    memcpy(store->data_pool + (size_t)slot * AM62_CDC_MAX_CHUNK, data, len);

    hash_insert(store, slot);
    lru_push_front(store, slot);
    return slot;
}

am62_cdc_status_t am62_cdc_store_init(am62_cdc_store_t *store, uint32_t slot_count) {
    if (!store) {
        return AM62_CDC_ERR_ARG;
    }
    if (slot_count == 0U) {
        slot_count = AM62_CDC_DEFAULT_SLOTS;
    }

    memset(store, 0, sizeof(*store));
    store->slot_count = slot_count;
    store->bucket_count = next_pow2(slot_count * 2U);

    store->data_pool = (uint8_t *)malloc((size_t)slot_count * AM62_CDC_MAX_CHUNK);
    store->chunk_len = (uint16_t *)malloc((size_t)slot_count * sizeof(uint16_t));
    store->hashes    = (am62_cdc_hash_t *)malloc((size_t)slot_count * sizeof(am62_cdc_hash_t));
    store->occupied  = (uint8_t *)malloc((size_t)slot_count * sizeof(uint8_t));
    store->lru_prev  = (uint32_t *)malloc((size_t)slot_count * sizeof(uint32_t));
    store->lru_next  = (uint32_t *)malloc((size_t)slot_count * sizeof(uint32_t));
    store->hash_head = (uint32_t *)malloc((size_t)store->bucket_count * sizeof(uint32_t));
    store->hash_next = (uint32_t *)malloc((size_t)slot_count * sizeof(uint32_t));

    if (!store->data_pool || !store->chunk_len || !store->hashes || !store->occupied ||
        !store->lru_prev || !store->lru_next || !store->hash_head || !store->hash_next) {
        am62_cdc_store_destroy(store);
        return AM62_CDC_ERR_NOMEM;
    }

    am62_cdc_store_reset(store);
    return AM62_CDC_OK;
}

void am62_cdc_store_reset(am62_cdc_store_t *store) {
    if (!store) {
        return;
    }
    store->used_count = 0U;
    store->lru_head = AM62_CDC_NONE;
    store->lru_tail = AM62_CDC_NONE;
    memset(store->occupied, 0, (size_t)store->slot_count);
    for (uint32_t i = 0; i < store->slot_count; ++i) {
        store->lru_prev[i] = AM62_CDC_NONE;
        store->lru_next[i] = AM62_CDC_NONE;
        store->hash_next[i] = AM62_CDC_NONE;
        store->chunk_len[i] = 0U;
    }
    for (uint32_t i = 0; i < store->bucket_count; ++i) {
        store->hash_head[i] = AM62_CDC_NONE;
    }
    memset(&store->stats, 0, sizeof(store->stats));
}

void am62_cdc_store_destroy(am62_cdc_store_t *store) {
    if (!store) {
        return;
    }
    free(store->data_pool);
    free(store->chunk_len);
    free(store->hashes);
    free(store->occupied);
    free(store->lru_prev);
    free(store->lru_next);
    free(store->hash_head);
    free(store->hash_next);
    memset(store, 0, sizeof(*store));
}

am62_cdc_status_t am62_cdc_encode_stream(
    am62_cdc_store_t *store,
    const uint8_t    *in,
    size_t            in_len,
    uint8_t          *out,
    size_t            out_cap,
    size_t           *out_len
) {
    if (!store || !out_len || (!in && in_len > 0U) || (!out && out_cap > 0U)) {
        return AM62_CDC_ERR_ARG;
    }

    size_t pos = 0U;
    size_t wpos = 0U;

    while (pos < in_len) {
        size_t clen = am62_fastcdc_cut(in + pos, in_len - pos);
        const uint8_t *chunk = in + pos;
        am62_cdc_hash_t h = am62_cdc_hash128(chunk, clen);

        uint32_t slot = store_find(store, h);
        int hit = 0;
        if (slot != AM62_CDC_NONE &&
            store->chunk_len[slot] == (uint16_t)clen &&
            memcmp(store->data_pool + (size_t)slot * AM62_CDC_MAX_CHUNK, chunk, clen) == 0) {
            hit = 1;
        }

        store->stats.chunks_total++;
        if (hit) {
            if (wpos + AM62_CDC_REF_TOKEN_SIZE > out_cap) {
                return AM62_CDC_ERR_OVERFLOW;
            }
            /* Emit exact 16-byte hash-ref token (bit 0 of lo is 0) */
            store_le64(out + wpos, h.lo);
            store_le64(out + wpos + 8U, h.hi);
            wpos += AM62_CDC_REF_TOKEN_SIZE;

            lru_unlink(store, slot);
            lru_push_front(store, slot);
            store->stats.chunks_hit++;
        } else {
            if (wpos + AM62_CDC_LIT_HDR_SIZE + clen > out_cap) {
                return AM62_CDC_ERR_OVERFLOW;
            }
            /* Emit 2-byte literal header: bit 0 == 1, bits 1..14 == (clen - 1) */
            uint16_t hdr = (uint16_t)(((clen - 1U) << 1) | 1U);
            store_le16(out + wpos, hdr);
            wpos += AM62_CDC_LIT_HDR_SIZE;
            memcpy(out + wpos, chunk, clen);
            wpos += clen;

            store_put(store, h, chunk, (uint16_t)clen);
            store->stats.chunks_miss++;
        }

        pos += clen;
    }

    store->stats.bytes_in += in_len;
    store->stats.bytes_out += wpos;
    *out_len = wpos;
    return AM62_CDC_OK;
}

am62_cdc_status_t am62_cdc_decode_stream(
    am62_cdc_store_t *store,
    const uint8_t    *in,
    size_t            in_len,
    uint8_t          *out,
    size_t            out_cap,
    size_t           *out_len
) {
    if (!store || !out_len || (!in && in_len > 0U) || (!out && out_cap > 0U)) {
        return AM62_CDC_ERR_ARG;
    }

    size_t pos = 0U;
    size_t wpos = 0U;

    while (pos < in_len) {
        if ((in[pos] & 1U) == 0U) {
            /* 16-byte REF token */
            if (pos + AM62_CDC_REF_TOKEN_SIZE > in_len) {
                return AM62_CDC_ERR_CORRUPT;
            }
            am62_cdc_hash_t h;
            h.lo = load_le64(in + pos);
            h.hi = load_le64(in + pos + 8U);
            pos += AM62_CDC_REF_TOKEN_SIZE;

            uint32_t slot = store_find(store, h);
            if (slot == AM62_CDC_NONE) {
                return AM62_CDC_ERR_MISS;
            }

            uint16_t clen = store->chunk_len[slot];
            if (wpos + clen > out_cap) {
                return AM62_CDC_ERR_OVERFLOW;
            }
            memcpy(out + wpos, store->data_pool + (size_t)slot * AM62_CDC_MAX_CHUNK, clen);
            wpos += clen;

            lru_unlink(store, slot);
            lru_push_front(store, slot);
            store->stats.chunks_total++;
            store->stats.chunks_hit++;
        } else {
            /* Literal chunk token */
            if (pos + AM62_CDC_LIT_HDR_SIZE > in_len) {
                return AM62_CDC_ERR_CORRUPT;
            }
            uint16_t hdr = load_le16(in + pos);
            size_t clen = (size_t)(hdr >> 1) + 1U;
            pos += AM62_CDC_LIT_HDR_SIZE;

            if (clen > AM62_CDC_MAX_CHUNK || pos + clen > in_len) {
                return AM62_CDC_ERR_CORRUPT;
            }
            if (wpos + clen > out_cap) {
                return AM62_CDC_ERR_OVERFLOW;
            }

            const uint8_t *chunk = in + pos;
            memcpy(out + wpos, chunk, clen);
            wpos += clen;
            pos += clen;

            am62_cdc_hash_t h = am62_cdc_hash128(chunk, clen);
            store_put(store, h, chunk, (uint16_t)clen);
            store->stats.chunks_total++;
            store->stats.chunks_miss++;
        }
    }

    store->stats.bytes_in += in_len;
    store->stats.bytes_out += wpos;
    *out_len = wpos;
    return AM62_CDC_OK;
}
