/* Checked LZFSE decoder, from the one in portable/c/vmax.h, which is ported from
 * the reference implementation (github.com/lzfse/lzfse).
 *
 * Copyright (c) 2015-2016, Apple Inc. All rights reserved.
 *
 * Redistribution and use in source and binary forms, with or without modification,
 * are permitted provided that the following conditions are met:
 *
 * 1.  Redistributions of source code must retain the above copyright notice,
 *     this list of conditions and the following disclaimer.
 *
 * 2.  Redistributions in binary form must reproduce the above copyright notice,
 *     this list of conditions and the following disclaimer in the documentation
 *     and/or other materials provided with the distribution.
 *
 * 3.  Neither the name of the copyright holder(s) nor the names of any contributors
 *     may be used to endorse or promote products derived from this software without
 *     specific prior written permission.
 *
 * THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS "AS IS" AND ANY
 * EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE IMPLIED WARRANTIES
 * OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE ARE DISCLAIMED. IN NO EVENT
 * SHALL THE COPYRIGHT OWNER OR CONTRIBUTORS BE LIABLE FOR ANY DIRECT, INDIRECT,
 * INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED
 * TO, PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR
 * BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN
 * CONTRACT, STRICT LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING
 * IN ANY WAY OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY
 * OF SUCH DAMAGE.
 */

#include "VXVoxelBytes.h"
#include <stdlib.h>
#include <string.h>

#if !defined(__BYTE_ORDER__) || __BYTE_ORDER__ != __ORDER_LITTLE_ENDIAN__
#error "VXLZFSE.c loads little-endian words with memcpy"
#endif

enum {
    L_SYMBOLS = 20, M_SYMBOLS = 20, D_SYMBOLS = 64, LITERAL_SYMBOLS = 256,
    FREQ_COUNT = L_SYMBOLS + M_SYMBOLS + D_SYMBOLS + LITERAL_SYMBOLS,
    L_STATES = 64, M_STATES = 64, D_STATES = 256, LITERAL_STATES = 1024,
    MATCHES_PER_BLOCK = 10000, LITERALS_PER_BLOCK = 4 * MATCHES_PER_BLOCK, MAX_M_VALUE = 2359
};

typedef struct { int8_t k; uint8_t symbol; int16_t delta; } fse_entry;
typedef struct { uint8_t total_bits, value_bits; int16_t delta; int32_t vbase; } fse_value_entry;
typedef struct { uint64_t accum; int bits; } fse_in;

typedef struct {
    uint16_t freq[FREQ_COUNT];
    fse_value_entry l_table[L_STATES], m_table[M_STATES], d_table[D_STATES];
    fse_entry literal_table[LITERAL_STATES];
    uint8_t literals[LITERALS_PER_BLOCK + 64];
} lzfse_state;

typedef struct {
    uint32_t n_raw, n_literals, n_matches, n_literal_payload, n_lmd_payload;
    int literal_bits, lmd_bits;
    uint16_t literal_state[4], l_state, m_state, d_state;
    size_t header_size;
} lzfse_header;

typedef struct { uint8_t *p; size_t n, cap; } lzfse_out;

static const uint8_t l_extra_bits[L_SYMBOLS] = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 2, 3, 5, 8};
static const int32_t l_base_value[L_SYMBOLS] = {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 20, 28, 60};
static const uint8_t m_extra_bits[M_SYMBOLS] = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 3, 5, 8, 11};
static const int32_t m_base_value[M_SYMBOLS] = {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 24, 56, 312};
static const uint8_t d_extra_bits[D_SYMBOLS] = {
    0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 6, 6, 6, 6, 7, 7, 7, 7,
    8, 8, 8, 8, 9, 9, 9, 9, 10, 10, 10, 10, 11, 11, 11, 11, 12, 12, 12, 12, 13, 13, 13, 13, 14, 14, 14, 14, 15, 15, 15, 15};
static const int32_t d_base_value[D_SYMBOLS] = {
    0, 1, 2, 3, 4, 6, 8, 10, 12, 16, 20, 24, 28, 36, 44, 52,
    60, 76, 92, 108, 124, 156, 188, 220, 252, 316, 380, 444, 508, 636, 764, 892,
    1020, 1276, 1532, 1788, 2044, 2556, 3068, 3580, 4092, 5116, 6140, 7164, 8188, 10236, 12284, 14332,
    16380, 20476, 24572, 28668, 32764, 40956, 49148, 57340, 65532, 81916, 98300, 114684, 131068, 163836, 196604, 229372};

static uint32_t le16(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8; }
static uint32_t le32(const uint8_t *p) { return le16(p) | le16(p + 2) << 16; }
static uint64_t le64(const uint8_t *p) { return (uint64_t)le32(p) | (uint64_t)le32(p + 4) << 32; }

static int freq_ok(const uint16_t *freq, int symbols, int states) {
    int i, sum = 0;
    for (i = 0; i < symbols; ++i) sum += freq[i];
    return sum <= states;
}

static void fse_table(int states, int symbols, const uint16_t *freq, fse_entry *t) {
    int n_clz = __builtin_clz((unsigned)states), i, at = 0;
    memset(t, 0, sizeof *t * (size_t)states);
    for (i = 0; i < symbols; ++i) {
        int f = freq[i], k, j0, j;
        if (!f) continue;
        k = __builtin_clz((unsigned)f) - n_clz;
        j0 = ((2 * states) >> k) - f;
        for (j = 0; j < f; ++j, ++at) {
            t[at].symbol = (uint8_t)i;
            if (j < j0) {
                t[at].k = (int8_t)k;
                t[at].delta = (int16_t)(((f + j) << k) - states);
            } else {
                t[at].k = (int8_t)(k - 1);
                t[at].delta = (int16_t)((j - j0) << (k - 1));
            }
        }
    }
}

static void fse_value_table(int states, int symbols, const uint16_t *freq, const uint8_t *vbits, const int32_t *vbase,
                            fse_value_entry *t) {
    int n_clz = __builtin_clz((unsigned)states), i, at = 0;
    memset(t, 0, sizeof *t * (size_t)states);
    for (i = 0; i < symbols; ++i) {
        int f = freq[i], k, j0, j;
        if (!f) continue;
        k = __builtin_clz((unsigned)f) - n_clz;
        j0 = ((2 * states) >> k) - f;
        for (j = 0; j < f; ++j, ++at) {
            t[at].value_bits = vbits[i];
            t[at].vbase = vbase[i];
            if (j < j0) {
                t[at].total_bits = (uint8_t)(k + vbits[i]);
                t[at].delta = (int16_t)(((f + j) << k) - states);
            } else {
                t[at].total_bits = (uint8_t)(k - 1 + vbits[i]);
                t[at].delta = (int16_t)((j - j0) << (k - 1));
            }
        }
    }
}

static int fse_init(fse_in *s, int n, const uint8_t *base, size_t *pos, size_t lower) {
    if (n < -8 || n > 0) return 0;
    if (n) {
        if (*pos < lower || *pos - lower < 8) return 0;
        *pos -= 8;
        s->accum = le64(base + *pos);
        s->bits = n + 64;
    } else {
        size_t i;
        if (*pos < lower || *pos - lower < 7) return 0;
        *pos -= 7;
        s->accum = 0;
        for (i = 7; i-- > 0;) s->accum = s->accum << 8 | base[*pos + i];
        s->bits = 56;
    }
    return !(s->accum >> s->bits);
}

static inline __attribute__((always_inline)) int fse_flush(fse_in *s, const uint8_t *base, size_t *pos, size_t lower) {
    int nbits = (63 - s->bits) & -8;
    size_t nbytes = (size_t)nbits >> 3;
    uint64_t word;
    if (*pos - lower < nbytes) return 0;
    *pos -= nbytes;
    if (nbits) {
        memcpy(&word, base + *pos, 8);
        s->accum = s->accum << nbits | (word & ((UINT64_C(1) << nbits) - 1));
    }
    s->bits += nbits;
    return 1;
}

static inline __attribute__((always_inline)) uint64_t fse_pull(fse_in *s, int n) {
    s->bits -= n;
    return (s->accum >> s->bits) & ((UINT64_C(1) << n) - 1);
}

static inline __attribute__((always_inline)) uint8_t fse_decode(uint16_t *state, const fse_entry *t, fse_in *in) {
    fse_entry e = t[*state];
    *state = (uint16_t)((uint16_t)e.delta + (uint16_t)fse_pull(in, e.k));
    return e.symbol;
}

static inline __attribute__((always_inline)) int32_t fse_take(const fse_value_entry *e, uint64_t accum, int at, uint16_t *state) {
    uint32_t bits = (uint32_t)((accum >> at) & ((UINT64_C(1) << e->total_bits) - 1));
    *state = (uint16_t)(e->delta + (int32_t)(bits >> e->value_bits));
    return e->vbase + (int32_t)(bits & ((UINT32_C(1) << e->value_bits) - 1));
}

static int freq_value(uint32_t bits, int *nbits) {
    static const int8_t nbits_table[32] = {2, 3, 2, 5, 2, 3, 2, 8, 2, 3, 2, 5, 2, 3, 2, 14,
                                           2, 3, 2, 5, 2, 3, 2, 8, 2, 3, 2, 5, 2, 3, 2, 14};
    static const int8_t value_table[32] = {0, 2, 1, 4, 0, 3, 1, -1, 0, 2, 1, 5, 0, 3, 1, -1,
                                           0, 2, 1, 6, 0, 3, 1, -1, 0, 2, 1, 7, 0, 3, 1, -1};
    uint32_t b = bits & 31;
    int n = nbits_table[b];
    *nbits = n;
    if (n == 8) return 8 + (int)((bits >> 4) & 0xf);
    if (n == 14) return 24 + (int)((bits >> 4) & 0x3ff);
    return value_table[b];
}

static uint32_t field(uint64_t v, int offset, int nbits) {
    return (uint32_t)((v >> offset) & ((UINT64_C(1) << nbits) - 1));
}

static const char *v2_header(const uint8_t *p, size_t avail, lzfse_header *h, lzfse_state *s) {
    uint64_t v0, v1, v2;
    size_t at = 32, end;
    uint32_t accum = 0;
    int accum_bits = 0, i;
    if (avail < 32) return "truncated LZFSE block header";
    v0 = le64(p + 8);
    v1 = le64(p + 16);
    v2 = le64(p + 24);
    h->n_raw = le32(p + 4);
    h->n_literals = field(v0, 0, 20);
    h->n_literal_payload = field(v0, 20, 20);
    h->n_matches = field(v0, 40, 20);
    h->literal_bits = (int)field(v0, 60, 3) - 7;
    for (i = 0; i < 4; ++i) h->literal_state[i] = (uint16_t)field(v1, 10 * i, 10);
    h->n_lmd_payload = field(v1, 40, 20);
    h->lmd_bits = (int)field(v1, 60, 3) - 7;
    h->header_size = field(v2, 0, 32);
    h->l_state = (uint16_t)field(v2, 32, 10);
    h->m_state = (uint16_t)field(v2, 42, 10);
    h->d_state = (uint16_t)field(v2, 52, 10);
    end = h->header_size;
    if (end > avail) return "truncated LZFSE block header";
    memset(s->freq, 0, sizeof s->freq);
    if (end == 32) return NULL;
    if (end < 32) return "invalid LZFSE header size";
    for (i = 0; i < FREQ_COUNT; ++i) {
        int nbits = 0;
        while (at < end && accum_bits + 8 <= 32) {
            accum |= (uint32_t)p[at++] << accum_bits;
            accum_bits += 8;
        }
        s->freq[i] = (uint16_t)freq_value(accum, &nbits);
        if (nbits > accum_bits) return "invalid LZFSE frequency table";
        accum >>= nbits;
        accum_bits -= nbits;
    }
    if (accum_bits >= 8 || at != end) return "invalid LZFSE frequency table";
    return NULL;
}

static const char *v1_header(const uint8_t *p, size_t avail, lzfse_header *h, lzfse_state *s) {
    int i;
    if (avail < 772) return "truncated LZFSE block header";
    h->n_raw = le32(p + 4);
    h->n_literals = le32(p + 12);
    h->n_matches = le32(p + 16);
    h->n_literal_payload = le32(p + 20);
    h->n_lmd_payload = le32(p + 24);
    h->literal_bits = (int32_t)le32(p + 28);
    for (i = 0; i < 4; ++i) h->literal_state[i] = (uint16_t)le16(p + 32 + 2 * i);
    h->lmd_bits = (int32_t)le32(p + 40);
    h->l_state = (uint16_t)le16(p + 44);
    h->m_state = (uint16_t)le16(p + 46);
    h->d_state = (uint16_t)le16(p + 48);
    for (i = 0; i < FREQ_COUNT; ++i) s->freq[i] = (uint16_t)le16(p + 50 + 2 * i);
    h->header_size = 772;
    return NULL;
}

static inline __attribute__((always_inline)) void copy16(uint8_t *p, const uint8_t *q, size_t n) {
    size_t i;
    memcpy(p, q, 16);
    for (i = 16; i < n; i += 16) memcpy(p + i, q + i, 16);
}

static inline __attribute__((always_inline)) void copy8(uint8_t *p, size_t D, size_t n) {
    size_t i;
    memcpy(p, p - D, 8);
    for (i = 8; i < n; i += 8) memcpy(p + i, p + i - D, 8);
}

static void exact_match(uint8_t *p, size_t D, size_t M) {
    if (D == 1) {
        memset(p, p[-1], M);
        return;
    }
    for (; M > D; p += D, M -= D, D += D) memcpy(p, p - D, D);
    memcpy(p, p - D, M);
}

static inline __attribute__((always_inline)) void copy_match(uint8_t *p, size_t D, size_t M) {
    static const uint8_t steps[8] = {0, 8, 8, 9, 8, 10, 12, 14};
    size_t i, step;
    uint8_t v[16];
    if (D >= 16) {
        copy16(p, p - D, M);
    } else if (D >= 8) {
        copy8(p, D, M);
    } else {
        step = steps[D];
        for (i = 0; i < step - D; ++i) p[i] = (p - D)[i];
        for (; i < M && i < 16; i += 8) memcpy(p + i, p + i - step, 8);
        if (i < M) {
            memcpy(v, p, 16);
            for (i = 16 - 16 % D; i < M; i += 16 - 16 % D) memcpy(p + i, v, 16);
        }
    }
}

static int reserve(lzfse_out *out, size_t extra) {
    size_t need = out->n + extra + VX_LZFSE_SLACK, cap = out->cap ? out->cap : 256;
    uint8_t *p;
    if (out->p && need <= out->cap) return 1;
    while (cap < need) cap *= 2;
    if (!(p = (uint8_t *)realloc(out->p, cap))) return 0;
    out->p = p;
    out->cap = cap;
    return 1;
}

static __attribute__((noinline)) const char *lzfse_block(const uint8_t *src, size_t n, size_t at, lzfse_header *h, lzfse_state *s, lzfse_out *out) {
    size_t lit_end, lit_pos, lmd_start, lmd_pos, used = 0, start = out->n, o = out->n, block_end, i, lit_limit;
    const uint16_t *l_freq = s->freq, *m_freq = l_freq + L_SYMBOLS, *d_freq = m_freq + M_SYMBOLS, *literal_freq = d_freq + D_SYMBOLS;
    uint8_t *dst, *literals = s->literals;
    const fse_entry *literal_table = s->literal_table;
    const fse_value_entry *l_table = s->l_table, *m_table = s->m_table, *d_table = s->d_table;
    const uint32_t n_literals = h->n_literals, n_matches = h->n_matches;
    fse_in in;
    uint16_t state[4], l_state, m_state, d_state;
    int32_t D = -1;
    if (h->n_literals > LITERALS_PER_BLOCK || h->n_matches > MATCHES_PER_BLOCK ||
        h->literal_state[0] >= LITERAL_STATES || h->literal_state[1] >= LITERAL_STATES ||
        h->literal_state[2] >= LITERAL_STATES || h->literal_state[3] >= LITERAL_STATES ||
        h->l_state >= L_STATES || h->m_state >= M_STATES || h->d_state >= D_STATES ||
        !freq_ok(l_freq, L_SYMBOLS, L_STATES) || !freq_ok(m_freq, M_SYMBOLS, M_STATES) ||
        !freq_ok(d_freq, D_SYMBOLS, D_STATES) || !freq_ok(literal_freq, LITERAL_SYMBOLS, LITERAL_STATES))
        return "invalid LZFSE block header";
    if ((uint64_t)h->n_raw > (uint64_t)h->n_literals + (uint64_t)h->n_matches * MAX_M_VALUE)
        return "LZFSE block larger than its matches allow";
    lit_end = at + h->header_size + h->n_literal_payload;
    lmd_start = lit_end;
    if (h->header_size > n - at || h->n_literal_payload > n - at - h->header_size || h->n_lmd_payload > n - lit_end)
        return "truncated LZFSE block";
    if (!reserve(out, h->n_raw)) return "out of memory";
    dst = out->p;
    fse_table(LITERAL_STATES, LITERAL_SYMBOLS, literal_freq, s->literal_table);
    fse_value_table(L_STATES, L_SYMBOLS, l_freq, l_extra_bits, l_base_value, s->l_table);
    fse_value_table(M_STATES, M_SYMBOLS, m_freq, m_extra_bits, m_base_value, s->m_table);
    fse_value_table(D_STATES, D_SYMBOLS, d_freq, d_extra_bits, d_base_value, s->d_table);

    lit_pos = lit_end;
    if (!fse_init(&in, h->literal_bits, src, &lit_pos, 0)) return "invalid LZFSE literal stream";
    memcpy(state, h->literal_state, sizeof state);
    for (i = 0; i < n_literals; i += 4) {
        if (!fse_flush(&in, src, &lit_pos, 0)) return "invalid LZFSE literal stream";
        literals[i + 0] = fse_decode(&state[0], literal_table, &in);
        literals[i + 1] = fse_decode(&state[1], literal_table, &in);
        literals[i + 2] = fse_decode(&state[2], literal_table, &in);
        literals[i + 3] = fse_decode(&state[3], literal_table, &in);
    }

    lmd_pos = lmd_start + h->n_lmd_payload;
    if (!fse_init(&in, h->lmd_bits, src, &lmd_pos, lmd_start)) return "invalid LZFSE match stream";
    l_state = h->l_state;
    m_state = h->m_state;
    d_state = h->d_state;
    lit_limit = (n_literals + 3) & ~(size_t)3;
    block_end = start + h->n_raw;
    for (i = 0; i < n_matches; ++i) {
        const fse_value_entry *el = &l_table[l_state], *em = &m_table[m_state], *ed = &d_table[d_state];
        int nbits = (63 - in.bits) & -8, at_d, at_m;
        int32_t L, M, new_d;
        uint64_t word;
        memcpy(&word, src + lmd_pos - 8, 8);
        if (lmd_pos - lmd_start < (size_t)nbits >> 3) return "invalid LZFSE match stream";
        lmd_pos -= (size_t)nbits >> 3;
        in.accum = in.accum << nbits | (word >> 1 >> (63 - nbits));
        at_d = in.bits + nbits - (el->total_bits + em->total_bits + ed->total_bits);
        at_m = at_d + ed->total_bits;
        in.bits = at_d;
        L = fse_take(el, in.accum, at_m + em->total_bits, &l_state);
        M = fse_take(em, in.accum, at_m, &m_state);
        new_d = fse_take(ed, in.accum, at_d, &d_state);
        D = new_d ? new_d : D;
        if (((size_t)L > lit_limit - used) | ((size_t)D > o + (size_t)L) | ((size_t)L + (size_t)M > block_end - o)) {
            if ((size_t)L > lit_limit - used) return "LZFSE literal beyond the block";
            if ((size_t)D > o + (size_t)L) return "LZFSE match distance outside the output";
            return "LZFSE block larger than declared";
        }
        if ((L <= 16) & (M <= 16) & (D >= 16)) {
            memcpy(dst + o, literals + used, 16);
            memcpy(dst + o + L, dst + o + L - D, 16);
        } else {
            copy16(dst + o, literals + used, (size_t)L);
            copy_match(dst + o + L, (size_t)D, (size_t)M);
        }
        used += (size_t)L;
        o += (size_t)L + (size_t)M;
    }
    out->n = o;
    if (o != block_end) return "LZFSE block shorter than declared";
    return NULL;
}

static const char *lzvn_block(const uint8_t *src, size_t n, lzfse_out *out, size_t size) {
    size_t i = 0, end = out->n + size, D = 0;
    for (;;) {
        unsigned op;
        size_t opc_len = 1, L = 0, M = 0;
        int literal_only = 0;
        if (i >= n) return "LZVN stream without end marker";
        op = src[i];
        if (op == 6) {
            if (n - i < 8) return "truncated LZVN end marker";
            if (i + 8 != n || out->n != end) return "LZVN block length mismatch";
            return NULL;
        }
        if (op == 14 || op == 22) {
            ++i;
            continue;
        }
        if ((op >= 0x70 && op < 0x80) || (op >= 0xd0 && op < 0xe0) || (op < 0x40 && (op & 7) == 6))
            return "invalid LZVN opcode";
        if (op >= 0xe0) {
            if (op == 0xe0 || op == 0xf0) {
                if (n - i < 2) return "truncated LZVN opcode";
                opc_len = 2;
            }
            if (op < 0xf0) {
                literal_only = 1;
                L = op == 0xe0 ? (size_t)src[i + 1] + 16 : (op & 15);
            } else {
                M = op == 0xf0 ? (size_t)src[i + 1] + 16 : (op & 15);
            }
        } else if (op >= 0xa0 && op < 0xc0) {
            uint32_t opc23;
            opc_len = 3;
            if (n - i < 3) return "truncated LZVN opcode";
            opc23 = le16(src + i + 1);
            L = (op >> 3) & 3;
            M = (((op & 7) << 2) | (opc23 & 3)) + 3;
            D = opc23 >> 2;
        } else {
            L = op >> 6;
            M = ((op >> 3) & 7) + 3;
            if ((op & 7) == 7) {
                opc_len = 3;
                if (n - i < 3) return "truncated LZVN opcode";
                D = le16(src + i + 1);
            } else if ((op & 7) != 6) {
                opc_len = 2;
                if (n - i < 2) return "truncated LZVN opcode";
                D = (size_t)(op & 7) << 8 | src[i + 1];
            }
        }
        if (L > n - i - opc_len) return "truncated LZVN literal";
        if (L > end - out->n) return "LZVN block larger than declared";
        memcpy(out->p + out->n, src + i + opc_len, L);
        out->n += L;
        i += opc_len + L;
        if (literal_only) continue;
        if (!D || D > out->n) return "LZVN match distance outside the output";
        if (M > end - out->n) return "LZVN block larger than declared";
        exact_match(out->p + out->n, D, M);
        out->n += M;
    }
}

const char *vx_lzfse_decode(const uint8_t *src, size_t n, size_t limit, uint8_t **buffer, size_t *capacity, size_t *produced,
                            size_t *end) {
    size_t at = 0;
    lzfse_state *s = NULL;
    lzfse_out out = {*buffer, 0, *capacity};
    const char *error = NULL;
    for (;;) {
        uint32_t magic;
        if (n - at < 4) { error = "truncated LZFSE stream"; break; }
        magic = le32(src + at);
        if (magic == UINT32_C(0x24787662)) {
            *end = at + 4;
            break;
        }
        if (magic == UINT32_C(0x2d787662)) {
            uint32_t raw;
            if (n - at < 8) { error = "truncated LZFSE block header"; break; }
            raw = le32(src + at + 4);
            if (raw > n - at - 8) { error = "truncated LZFSE raw block"; break; }
            if (raw > limit - out.n) { error = "LZFSE output exceeds its limit"; break; }
            if (!reserve(&out, raw)) { error = "out of memory"; break; }
            if (raw) memcpy(out.p + out.n, src + at + 8, raw);
            out.n += raw;
            at += 8 + (size_t)raw;
        } else if (magic == UINT32_C(0x6e787662)) {
            uint32_t raw, payload;
            if (n - at < 12) { error = "truncated LZFSE block header"; break; }
            raw = le32(src + at + 4);
            payload = le32(src + at + 8);
            if (payload > n - at - 12) { error = "truncated LZVN block"; break; }
            if (raw > limit - out.n) { error = "LZFSE output exceeds its limit"; break; }
            if ((uint64_t)raw > (uint64_t)payload * 271) { error = "LZVN block larger than its payload allows"; break; }
            if (!reserve(&out, raw)) { error = "out of memory"; break; }
            if ((error = lzvn_block(src + at + 12, payload, &out, raw))) break;
            at += 12 + (size_t)payload;
        } else if (magic == UINT32_C(0x31787662) || magic == UINT32_C(0x32787662)) {
            lzfse_header h;
            if (!s && !(s = (lzfse_state *)malloc(sizeof *s))) { error = "out of memory"; break; }
            error = magic == UINT32_C(0x32787662) ? v2_header(src + at, n - at, &h, s) : v1_header(src + at, n - at, &h, s);
            if (error) break;
            if (h.n_raw > limit - out.n) { error = "LZFSE output exceeds its limit"; break; }
            if ((error = lzfse_block(src, n, at, &h, s, &out))) break;
            at += h.header_size + h.n_literal_payload + h.n_lmd_payload;
        } else {
            error = "invalid LZFSE block";
            break;
        }
    }
    free(s);
    *buffer = out.p;
    *capacity = out.cap;
    *produced = out.n;
    return error;
}
