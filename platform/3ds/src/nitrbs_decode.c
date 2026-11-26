#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>
#ifdef TEST_AUTO_FMV
#include <3ds.h>
u64 gProfNitrbsTicks = 0;
#endif

extern u_short gChromaQuant;
extern u_short gLumaQuant;
extern u_long gSignedRunLevelCodes[];

#define VLC_CODE_COUNT 111
#define MDEC_HEADER_HI 0x3800
#define MDEC_EOB       0xFE00

const u_long gNitrBsBitMasks[32] = {
    0x00000001U, 0x00000003U, 0x00000007U, 0x0000000FU,
    0x0000001FU, 0x0000003FU, 0x0000007FU, 0x000000FFU,
    0x000001FFU, 0x000003FFU, 0x000007FFU, 0x00000FFFU,
    0x00001FFFU, 0x00003FFFU, 0x00007FFFU, 0x0000FFFFU,
    0x0001FFFFU, 0x0003FFFFU, 0x0007FFFFU, 0x000FFFFFU,
    0x001FFFFFU, 0x003FFFFFU, 0x007FFFFFU, 0x00FFFFFFU,
    0x01FFFFFFU, 0x03FFFFFFU, 0x07FFFFFFU, 0x0FFFFFFFU,
    0x1FFFFFFFU, 0x3FFFFFFFU, 0x7FFFFFFFU, 0xFFFFFFFFU,
};

const u_short gNitrBsRunLevelCodes[2 * VLC_CODE_COUNT + 111] = {
    0x0001, 0x0002, 0x0401, 0x0003, 0x0004, 0x0801, 0x0005, 0x0006,
    0x0C01, 0x0402, 0x0007, 0x0008, 0x1001, 0x0009, 0x1401, 0x000A,
    0x000B, 0x0403, 0x1801, 0x000C, 0x000D, 0x1C01, 0x000E, 0x000F,
    0x0802, 0x2001, 0x0404, 0x0010, 0x0011, 0x2401, 0x0012, 0x0013,
    0x0405, 0x0014, 0x2801, 0x0015, 0x0C02, 0x3001, 0x0017, 0x0016,
    0x2C01, 0x0018, 0x001C, 0x0019, 0x0406, 0x0803, 0x001B, 0x001A,
    0x3401, 0x001D, 0x0407, 0x1002, 0x001F, 0x001E, 0x3801, 0x0020,
    0x0021, 0x0408, 0x0023, 0x0022, 0x1402, 0x0024, 0x0025, 0x0804,
    0x0409, 0x0418, 0x0026, 0x3C01, 0x0027, 0x0C03, 0x1C03, 0x0028,
    0x0029, 0x002A, 0x002B, 0x040A, 0x002C, 0x1802, 0x002D, 0x002F,
    0x002E, 0x4001, 0x0805, 0x0030, 0x040B, 0x0031, 0x0033, 0x0032,
    0x1C02, 0x0034, 0x1003, 0x0035, 0x4401, 0x040C, 0x0037, 0x0036,
    0x0038, 0x0039, 0x5401, 0x003A, 0x0C04, 0x040D, 0x5C01, 0x2002,
    0x003B, 0x0806, 0x4C01, 0x003C, 0x2402, 0x6001, 0x4801, 0x003D,
    0x040E, 0x5001, 0x003E, 0x0040, 0x003F, 0x1403, 0x0041, 0x6401,
    0x0042, 0x5801, 0x0043, 0x040F, 0x3402, 0x0044, 0x0045, 0x0807,
    0x0046, 0x0047, 0x1004, 0x0410, 0x0048, 0x0C05, 0x0049, 0x0411,
    0x004A, 0x1803, 0x004B, 0x3403, 0x2C02, 0x0808, 0x0413, 0x004C,
    0x2802, 0x6801, 0x004D, 0x004E, 0x0412, 0x004F, 0x0C06, 0x0417,
    0x0050, 0x0051, 0x1404, 0x0053, 0x0052, 0x2403, 0x0809, 0x0054,
    0x3002, 0x0414, 0x0055, 0x0056, 0x7801, 0x0057, 0x1005, 0x0058,
    0x2003, 0x0415, 0x0059, 0x1C04, 0x005A, 0x0419, 0x7001, 0x080A,
    0x005B, 0x005C, 0x6C01, 0x0416, 0x0C07, 0x0060, 0x1804, 0x0061,
    0x005E, 0x005D, 0x2404, 0x0063, 0x005F, 0x0064, 0x0062, 0x0065,
    0x080B, 0x1405, 0x7401, 0x0066, 0x0067, 0x041A, 0x0C08, 0x0068,
    0x3404, 0x0069, 0x006A, 0x2405, 0x041B, 0x3414, 0x006B, 0x1006,
    0x2004, 0x080C, 0x2406, 0x041C, 0x006C, 0x7C01, 0x2803, 0x3415,
    0x2408, 0x006D, 0x3802, 0x006E, 0x041D, 0x080D, 0x006F, 0x1805,
    0x041E, 0x0070, 0x2C03, 0x0C09, 0x8001, 0x1007, 0x0071, 0x3003,
    0x1C05, 0x1406, 0x3405, 0x0072, 0x080E, 0x1806, 0x0074, 0x041F,
    0x0077, 0x2409, 0x240A, 0x0073, 0x0075, 0x2407, 0x2005, 0x0076,
    0x007A, 0x0C0E, 0x0078, 0x3406, 0x007B, 0x0C0A, 0x080F,
};

typedef struct {
    const u_char *src;
    uint32_t      buf;
    int           bits;
} NitrBitBuf;

typedef struct {
    uint8_t len;
    uint8_t tbl_idx;
} AcLutEntry;

/* 256-entry fast LUT for top 8 bits of AC VLC stream:
 * len == 2: EOB (10xxxxxx)
 * len > 2 : direct run/level index in gSignedRunLevelCodes[tbl_idx]
 * len == 0: slow path (0x00..0x07, 0x20..0x27)
 */
static const AcLutEntry kAcLut[256] = {
    {0,  0}, {0,  0}, {0,  0}, {0,  0}, {0,  0}, {0,  0}, {0,  0}, {0,  0},
    {8, 11}, {8,122}, {8, 12}, {8,123}, {8, 13}, {8,124}, {8, 14}, {8,125},
    {7,  7}, {7,  7}, {7,118}, {7,118}, {7,  8}, {7,  8}, {7,119}, {7,119},
    {7,  9}, {7,  9}, {7,120}, {7,120}, {7, 10}, {7, 10}, {7,121}, {7,121},
    {0,  0}, {0,  0}, {0,  0}, {0,  0}, {0,  0}, {0,  0}, {0,  0}, {0,  0},
    {6,  4}, {6,  4}, {6,  4}, {6,  4}, {6,115}, {6,115}, {6,115}, {6,115},
    {6,  5}, {6,  5}, {6,  5}, {6,  5}, {6,116}, {6,116}, {6,116}, {6,116},
    {6,  6}, {6,  6}, {6,  6}, {6,  6}, {6,117}, {6,117}, {6,117}, {6,117},
    {5,  2}, {5,  2}, {5,  2}, {5,  2}, {5,  2}, {5,  2}, {5,  2}, {5,  2},
    {5,113}, {5,113}, {5,113}, {5,113}, {5,113}, {5,113}, {5,113}, {5,113},
    {5,  3}, {5,  3}, {5,  3}, {5,  3}, {5,  3}, {5,  3}, {5,  3}, {5,  3},
    {5,114}, {5,114}, {5,114}, {5,114}, {5,114}, {5,114}, {5,114}, {5,114},
    {4,  1}, {4,  1}, {4,  1}, {4,  1}, {4,  1}, {4,  1}, {4,  1}, {4,  1},
    {4,  1}, {4,  1}, {4,  1}, {4,  1}, {4,  1}, {4,  1}, {4,  1}, {4,  1},
    {4,112}, {4,112}, {4,112}, {4,112}, {4,112}, {4,112}, {4,112}, {4,112},
    {4,112}, {4,112}, {4,112}, {4,112}, {4,112}, {4,112}, {4,112}, {4,112},
    {2,  0}, {2,  0}, {2,  0}, {2,  0}, {2,  0}, {2,  0}, {2,  0}, {2,  0},
    {2,  0}, {2,  0}, {2,  0}, {2,  0}, {2,  0}, {2,  0}, {2,  0}, {2,  0},
    {2,  0}, {2,  0}, {2,  0}, {2,  0}, {2,  0}, {2,  0}, {2,  0}, {2,  0},
    {2,  0}, {2,  0}, {2,  0}, {2,  0}, {2,  0}, {2,  0}, {2,  0}, {2,  0},
    {2,  0}, {2,  0}, {2,  0}, {2,  0}, {2,  0}, {2,  0}, {2,  0}, {2,  0},
    {2,  0}, {2,  0}, {2,  0}, {2,  0}, {2,  0}, {2,  0}, {2,  0}, {2,  0},
    {2,  0}, {2,  0}, {2,  0}, {2,  0}, {2,  0}, {2,  0}, {2,  0}, {2,  0},
    {2,  0}, {2,  0}, {2,  0}, {2,  0}, {2,  0}, {2,  0}, {2,  0}, {2,  0},
    {3,  0}, {3,  0}, {3,  0}, {3,  0}, {3,  0}, {3,  0}, {3,  0}, {3,  0},
    {3,  0}, {3,  0}, {3,  0}, {3,  0}, {3,  0}, {3,  0}, {3,  0}, {3,  0},
    {3,  0}, {3,  0}, {3,  0}, {3,  0}, {3,  0}, {3,  0}, {3,  0}, {3,  0},
    {3,  0}, {3,  0}, {3,  0}, {3,  0}, {3,  0}, {3,  0}, {3,  0}, {3,  0},
    {3,111}, {3,111}, {3,111}, {3,111}, {3,111}, {3,111}, {3,111}, {3,111},
    {3,111}, {3,111}, {3,111}, {3,111}, {3,111}, {3,111}, {3,111}, {3,111},
    {3,111}, {3,111}, {3,111}, {3,111}, {3,111}, {3,111}, {3,111}, {3,111},
    {3,111}, {3,111}, {3,111}, {3,111}, {3,111}, {3,111}, {3,111}, {3,111},
};

typedef struct {
    u_short val;
    uint8_t len;
    uint8_t pad;
} AcFastEntry;

static AcFastEntry sAcFastLut[256];
static int sAcFastLutInited = 0;

/* Precondition: bits >= 1, so bits < 17 implies bits <= 16 and 0 <= 16 - bits <= 15.
 * Refilling 16 bits yields 17 <= bits <= 32, enough for all non-escape symbols. */
#define NITR_REFILL16(src, buf, bits) \
    do { \
        if ((bits) < 17) { \
            uint32_t _nitr_hw = ((uint32_t)(src)[0] << 8) | (uint32_t)(src)[1]; \
            (buf) |= _nitr_hw << (16 - (bits)); \
            (src) += 2; \
            (bits) += 16; \
        } \
    } while (0)

#define NITR_LOAD16_IF_ZERO(src, buf, bits) \
    do { \
        if ((bits) == 0) { \
            (buf) = ((uint32_t)(src)[0] << 24) | ((uint32_t)(src)[1] << 16); \
            (src) += 2; \
            (bits) = 16; \
        } \
    } while (0)

static inline void decode_ac_block(NitrBitBuf *br, const u_short *tbl,
                                   u_short **dst_ptr, int *rem_halfwords)
{
    const u_char *src = br->src;
    uint32_t buf = br->buf;
    int bits = br->bits;
    u_short *dst = *dst_ptr;
    int rem = *rem_halfwords;

    for (;;) {
        NITR_REFILL16(src, buf, bits);
        uint32_t peek = buf >> 24;
        rem--;

        AcFastEntry e = sAcFastLut[peek];
        if (e.len > 2) {
            *dst++ = e.val;
            buf <<= e.len;
            bits -= e.len;
        } else if (e.len == 2) {
            *dst++ = MDEC_EOB;
            buf <<= 2;
            bits -= 2;
            break;
        } else if (peek == 0) {
            uint32_t peek2 = (buf >> 16) & 0xFFU;
            if (peek2 & 0x80U) {
                int idx = (int)((peek2 >> 3) & 0x0FU) + 47;
                *dst++ = tbl[idx + ((peek2 & 0x04U) ? VLC_CODE_COUNT : 0)];
                buf <<= 14;
                bits -= 14;
            } else if (peek2 & 0x40U) {
                int idx = (int)((peek2 >> 2) & 0x0FU) + 63;
                *dst++ = tbl[idx + ((peek2 & 0x02U) ? VLC_CODE_COUNT : 0)];
                buf <<= 15;
                bits -= 15;
            } else if (peek2 & 0x20U) {
                int idx = (int)((peek2 >> 1) & 0x0FU) + 79;
                *dst++ = tbl[idx + ((peek2 & 0x01U) ? VLC_CODE_COUNT : 0)];
                buf <<= 16;
                bits -= 16;
            } else {
                int idx = (int)(peek2 & 0x0FU) + 95;
                uint32_t sign = (buf >> 15) & 1U;
                *dst++ = tbl[idx + (sign ? VLC_CODE_COUNT : 0)];
                buf <<= 17;
                bits -= 17;
                NITR_LOAD16_IF_ZERO(src, buf, bits);
            }
        } else if (peek >= 0x20U) {
            int idx = (int)(peek & 7U) + 15;
            uint32_t sign = (buf >> 23) & 1U;
            *dst++ = tbl[idx + (sign ? VLC_CODE_COUNT : 0)];
            buf <<= 9;
            bits -= 9;
        } else if (peek & 0x04U) {
            /* Escape: 6-bit prefix (000001) + 6-bit run + 8-bit level (+ optional 8-bit ext) */
            buf <<= 6;
            bits -= 6;
            if (bits < 14) {
                uint32_t _nitr_hw = ((uint32_t)src[0] << 8) | (uint32_t)src[1];
                buf |= _nitr_hw << (16 - bits);
                src += 2;
                bits += 16;
            }
            uint32_t code = buf >> 18;
            uint32_t run = code >> 8;
            uint32_t level = code & 0xFFU;
            buf <<= 14;
            bits -= 14;
            if (level == 0) {
                if (bits < 8) {
                    uint32_t _nitr_hw = ((uint32_t)src[0] << 8) | (uint32_t)src[1];
                    buf |= _nitr_hw << (16 - bits);
                    src += 2;
                    bits += 16;
                }
                level = buf >> 24;
                buf <<= 8;
                bits -= 8;
            } else if (level == 128U) {
                if (bits < 8) {
                    uint32_t _nitr_hw = ((uint32_t)src[0] << 8) | (uint32_t)src[1];
                    buf |= _nitr_hw << (16 - bits);
                    src += 2;
                    bits += 16;
                }
                level = (uint32_t)(-(int)(256U - (buf >> 24)));
                buf <<= 8;
                bits -= 8;
            } else if (level & 0x80U) {
                level |= 0xFFFFFF00U;
            }
            NITR_LOAD16_IF_ZERO(src, buf, bits);
            *dst++ = (u_short)((run << 10) | (level & 0x3FFU));
        } else if (peek & 0x02U) {
            uint32_t code = (buf >> 21) & 0x0FU;
            int idx = (int)(code >> 1) + 23;
            *dst++ = tbl[idx + ((code & 1U) ? VLC_CODE_COUNT : 0)];
            buf <<= 11;
            bits -= 11;
        } else {
            uint32_t code = (buf >> 19) & 0x1FU;
            int idx = (int)(code >> 1) + 31;
            *dst++ = tbl[idx + ((code & 1U) ? VLC_CODE_COUNT : 0)];
            buf <<= 13;
            bits -= 13;
        }
    }

    br->src = src;
    br->buf = buf;
    br->bits = bits;
    *dst_ptr = dst;
    *rem_halfwords = rem;
}

#define NITR_CACHE_SETS        64
#define NITR_CACHE_WAYS        2
#define NITR_CACHE_MAX_SRC     24576U
#define NITR_CACHE_MAX_UNPACK  65536U

typedef struct {
    bool      valid;
    uint32_t  src_bytes;
    uint32_t  unpacked_bytes;
    int       frame_halfwords;
    uint32_t  comp_w0;
    uint16_t  chroma_q;
    uint16_t  luma_q;
    uint32_t  last_use;
    uint8_t  *comp_buf;
    uint32_t  comp_cap;
    uint16_t *out_buf;
    uint32_t  out_cap;
} NitrUnpackCacheSlot;

static NitrUnpackCacheSlot sNitrCache[NITR_CACHE_SETS][NITR_CACHE_WAYS];
static uint32_t sNitrCacheTick = 0;

void UnpackNitrBsFrame(void *src_payload, void *dst_mdec)
{
#ifdef TEST_AUTO_FMV
    u64 t0 = svcGetSystemTick();
#endif
    const u_long *src32 = (const u_long *)src_payload;
    u_short *dst16 = (u_short *)dst_mdec;
    const u_short *tbl = (const u_short *)gSignedRunLevelCodes;

    int frame_halfwords = (int)src32[0];
    u_short chroma_q = (u_short)(gChromaQuant << 10);
    u_short luma_q   = (u_short)(gLumaQuant << 10);
    const uint8_t *comp_src = (const uint8_t *)(src32 + 1);
    uint32_t comp_w0 = 0;
    if (frame_halfwords > 0) {
        memcpy(&comp_w0, comp_src, sizeof(comp_w0));
    }

    uint32_t set_hash = ((uint32_t)frame_halfwords * 0x9E3779B1U) ^
                        (comp_w0 * 0x85EBCA77U) ^
                        ((uint32_t)chroma_q << 16) ^
                        (uint32_t)luma_q;
    set_hash ^= set_hash >> 16;
    set_hash ^= set_hash >> 6;
    uint32_t set_idx = set_hash & (NITR_CACHE_SETS - 1U);
    NitrUnpackCacheSlot *set = sNitrCache[set_idx];

    for (int w = 0; w < NITR_CACHE_WAYS; w++) {
        NitrUnpackCacheSlot *slot = &set[w];
        if (!slot->valid ||
            slot->frame_halfwords != frame_halfwords ||
            slot->chroma_q != chroma_q ||
            slot->luma_q != luma_q) {
            continue;
        }
        if (slot->src_bytes >= 4U && slot->comp_w0 != comp_w0) {
            continue;
        }
        if (slot->src_bytes == 0U || memcmp(comp_src, slot->comp_buf, slot->src_bytes) == 0) {
            memcpy(dst_mdec, slot->out_buf, slot->unpacked_bytes);
            slot->last_use = ++sNitrCacheTick;
#ifdef TEST_AUTO_FMV
            gProfNitrbsTicks += (svcGetSystemTick() - t0);
#endif
            return;
        }
    }

    if (!sAcFastLutInited) {
        for (int i = 0; i < 256; i++) {
            uint8_t len = kAcLut[i].len;
            if (len > 2) {
                sAcFastLut[i].val = tbl[kAcLut[i].tbl_idx];
                sAcFastLut[i].len = len;
            } else if (len == 2) {
                sAcFastLut[i].val = MDEC_EOB;
                sAcFastLut[i].len = 2;
            } else {
                sAcFastLut[i].val = 0;
                sAcFastLut[i].len = 0;
            }
            sAcFastLut[i].pad = 0;
        }
        sAcFastLutInited = 1;
    }

    int rem_halfwords = frame_halfwords;
    int padded_halfwords = (frame_halfwords & 0x3F) ? ((frame_halfwords & ~0x3F) + 64) : frame_halfwords;

    dst16[0] = (u_short)(padded_halfwords >> 1);
    dst16[1] = MDEC_HEADER_HI;
    dst16 += 2;

    NitrBitBuf br;
    br.src = (const u_char *)(src32 + 1);
    br.buf = 0;
    br.bits = 0;

    if (rem_halfwords > 0) {
        br.buf = ((uint32_t)br.src[0] << 24) | ((uint32_t)br.src[1] << 16);
        br.src += 2;
        br.bits = 16;
    }

    while (rem_halfwords > 0) {
        for (int c = 0; c < 2; c++) {
            NITR_REFILL16(br.src, br.buf, br.bits);
            u_short dc = (u_short)(br.buf >> 22);
            br.buf <<= 10;
            br.bits -= 10;
            *dst16++ = dc | chroma_q;
            rem_halfwords--;
            decode_ac_block(&br, tbl, &dst16, &rem_halfwords);
        }
        for (int y = 0; y < 4; y++) {
            NITR_REFILL16(br.src, br.buf, br.bits);
            u_short dc = (u_short)(br.buf >> 22);
            br.buf <<= 10;
            br.bits -= 10;
            *dst16++ = dc | luma_q;
            rem_halfwords--;
            decode_ac_block(&br, tbl, &dst16, &rem_halfwords);
        }
    }

    int pad_count = padded_halfwords - frame_halfwords;
    for (int i = 0; i < pad_count; i++) {
        *dst16++ = MDEC_EOB;
    }

    uint32_t src_bytes = (uint32_t)(br.src - (const u_char *)(src32 + 1));
    uint32_t unpacked_bytes = (uint32_t)((const u_char *)dst16 - (const u_char *)dst_mdec);
    if (src_bytes <= NITR_CACHE_MAX_SRC && unpacked_bytes <= NITR_CACHE_MAX_UNPACK) {
        int victim = (!set[0].valid) ? 0 :
                     (!set[1].valid) ? 1 :
                     (set[0].last_use <= set[1].last_use ? 0 : 1);
        NitrUnpackCacheSlot *slot = &set[victim];
        slot->valid = false;
        bool ok = true;
        if (src_bytes > slot->comp_cap) {
            uint8_t *nb = (uint8_t *)realloc(slot->comp_buf, src_bytes);
            if (!nb) {
                ok = false;
            } else {
                slot->comp_buf = nb;
                slot->comp_cap = src_bytes;
            }
        }
        if (ok && unpacked_bytes > slot->out_cap) {
            uint16_t *ob = (uint16_t *)realloc(slot->out_buf, unpacked_bytes);
            if (!ob) {
                ok = false;
            } else {
                slot->out_buf = ob;
                slot->out_cap = unpacked_bytes;
            }
        }
        if (ok) {
            if (src_bytes > 0U) {
                memcpy(slot->comp_buf, comp_src, src_bytes);
            }
            if (unpacked_bytes > 0U) {
                memcpy(slot->out_buf, dst_mdec, unpacked_bytes);
            }
            slot->src_bytes = src_bytes;
            slot->unpacked_bytes = unpacked_bytes;
            slot->frame_halfwords = frame_halfwords;
            slot->comp_w0 = comp_w0;
            slot->chroma_q = chroma_q;
            slot->luma_q = luma_q;
            slot->last_use = ++sNitrCacheTick;
            slot->valid = true;
        }
    }
#ifdef TEST_AUTO_FMV
    gProfNitrbsTicks += (svcGetSystemTick() - t0);
#endif
}
