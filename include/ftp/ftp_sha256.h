/*
 * The MIT License
 *
 * Copyright 2018 Ugo Cirmignani.
 *
 * Permission is hereby granted, free of charge, to any person obtaining a copy
 * of this software and associated documentation files (the "Software"), to deal
 * in the Software without restriction, including without limitation the rights
 * to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
 * copies of the Software, and to permit persons to whom the Software is
 * furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in
 * all copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
 * AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
 * LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
 * OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN
 * THE SOFTWARE.
 */
/* SHA-256 portions adapted from uFTP library/checksum.h at
 * 8652904d736495a61755c54f1f8cb3a36c084e99. No other algorithms are included.
 * File checksums only; this is not an authentication primitive.
 */
#ifndef FTP_SHA256_H
#define FTP_SHA256_H
#include <stddef.h>
#include <stdint.h>
#include <string.h>

typedef struct {
    uint64_t length;
    uint32_t state[8];
    unsigned char block[64];
    size_t blockUsed;
} ftp_sha256_t;

static uint32_t ftp_sha256_rotr(uint32_t x, int n) { return (x >> n) | (x << (32 - n)); }

static void ftp_sha256_block(ftp_sha256_t *c, const unsigned char *p)
{
    static const uint32_t K[64] = {
        0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5, 0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
        0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da, 0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
        0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85, 0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
        0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3, 0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2};
    uint32_t w[64], v[8];

    for (int i = 0; i < 16; i++)
        w[i] = ((uint32_t)p[i * 4] << 24) | ((uint32_t)p[i * 4 + 1] << 16) | ((uint32_t)p[i * 4 + 2] << 8) | (uint32_t)p[i * 4 + 3];
    for (int i = 16; i < 64; i++)
    {
        uint32_t s0 = ftp_sha256_rotr(w[i - 15], 7) ^ ftp_sha256_rotr(w[i - 15], 18) ^ (w[i - 15] >> 3);
        uint32_t s1 = ftp_sha256_rotr(w[i - 2], 17) ^ ftp_sha256_rotr(w[i - 2], 19) ^ (w[i - 2] >> 10);
        w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }
    memcpy(v, c->state, sizeof(v));
    for (int i = 0; i < 64; i++)
    {
        uint32_t t1 = v[7] + (ftp_sha256_rotr(v[4], 6) ^ ftp_sha256_rotr(v[4], 11) ^ ftp_sha256_rotr(v[4], 25)) + ((v[4] & v[5]) ^ (~v[4] & v[6])) + K[i] + w[i];
        uint32_t t2 = (ftp_sha256_rotr(v[0], 2) ^ ftp_sha256_rotr(v[0], 13) ^ ftp_sha256_rotr(v[0], 22)) + ((v[0] & v[1]) ^ (v[0] & v[2]) ^ (v[1] & v[2]));
        v[7] = v[6]; v[6] = v[5]; v[5] = v[4]; v[4] = v[3] + t1; v[3] = v[2]; v[2] = v[1]; v[1] = v[0]; v[0] = t1 + t2;
    }
    for (int i = 0; i < 8; i++)
        c->state[i] += v[i];
}

static void ftp_sha256_init(ftp_sha256_t *c)
{
    static const uint32_t initial[8] = {0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a, 0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19};
    memset(c, 0, sizeof(*c));
    memcpy(c->state, initial, sizeof(initial));
}

static void ftp_sha256_update(ftp_sha256_t *c, const void *data, size_t length)
{
    const unsigned char *p = (const unsigned char *)data;

    c->length += length;
    while (length > 0)
    {
        size_t take = 64 - c->blockUsed;

        if (c->blockUsed == 0 && length >= 64)
        {
            ftp_sha256_block(c, p);
            p += 64;
            length -= 64;
            continue;
        }
        if (take > length)
            take = length;
        memcpy(c->block + c->blockUsed, p, take);
        c->blockUsed += take;
        p += take;
        length -= take;
        if (c->blockUsed == 64)
        {
            ftp_sha256_block(c, c->block);
            c->blockUsed = 0;
        }
    }
}

/* Finalize once; lowercase hex output requires 65 bytes. */
static void ftp_sha256_hex(ftp_sha256_t *c, char hex[65])
{
    static const char digits[] = "0123456789abcdef";
    uint64_t bits = c->length * UINT64_C(8);
    unsigned char pad[72] = {0x80};
    size_t padLength = c->blockUsed < 56U ? 56U - c->blockUsed : 120U - c->blockUsed;
    for (unsigned int i = 0U; i < 8U; ++i)
        pad[padLength + i] = (unsigned char)(bits >> (56U - 8U * i));
    ftp_sha256_update(c, pad, padLength + 8U);
    for (unsigned int i = 0U; i < 32U; ++i) {
        unsigned char byte = (unsigned char)(c->state[i / 4U] >> (24U - 8U * (i % 4U)));
        hex[i * 2U] = digits[byte >> 4U];
        hex[i * 2U + 1U] = digits[byte & 15U];
    }
    hex[64] = '\0';
}
#endif
