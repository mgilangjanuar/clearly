#include "wav.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static uint32_t le32(const unsigned char* p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }
static uint16_t le16(const unsigned char* p) { return (uint16_t)(p[0] | p[1] << 8); }

int wav_read_mono(const char* path, float** out, int* frames, double* rate, char* err, int errlen) {
    FILE* f = fopen(path, "rb");
    if (!f) {
        snprintf(err, (size_t)errlen, "cannot open %s", path);
        return -1;
    }
    unsigned char hdr[12];
    if (fread(hdr, 1, 12, f) != 12 || memcmp(hdr, "RIFF", 4) || memcmp(hdr + 8, "WAVE", 4)) {
        snprintf(err, (size_t)errlen, "%s is not a RIFF/WAVE file", path);
        fclose(f);
        return -1;
    }
    int fmt = 0, ch = 0, bits = 0;
    uint32_t sr = 0;
    unsigned char* data = NULL;
    uint32_t data_len = 0;
    unsigned char ck[8];
    while (fread(ck, 1, 8, f) == 8) {
        uint32_t len = le32(ck + 4);
        if (!memcmp(ck, "fmt ", 4)) {
            unsigned char b[64] = {0};
            size_t take = len < sizeof(b) ? len : sizeof(b);
            if (fread(b, 1, take, f) != take) break;
            if (len > take) fseek(f, (long)(len - take), SEEK_CUR);
            fmt = le16(b);
            ch = le16(b + 2);
            sr = le32(b + 4);
            bits = le16(b + 14);
            if (fmt == 0xFFFE && len >= 26) fmt = le16(b + 24);
        } else if (!memcmp(ck, "data", 4)) {
            data = malloc(len ? len : 1);
            data_len = (uint32_t)fread(data, 1, len, f);
            break;
        } else {
            fseek(f, (long)(len + (len & 1)), SEEK_CUR);
        }
    }
    fclose(f);
    if (!data || ch <= 0 || sr == 0 || !((fmt == 1 && (bits == 16 || bits == 24 || bits == 32)) || (fmt == 3 && bits == 32))) {
        snprintf(err, (size_t)errlen, "%s: unsupported WAV (format %d, %d bits)", path, fmt, bits);
        free(data);
        return -1;
    }
    int bps = bits / 8;
    int n = (int)(data_len / (uint32_t)(bps * ch));
    float* x = calloc((size_t)(n ? n : 1), sizeof(float));
    for (int i = 0; i < n; i++) {
        float acc = 0;
        for (int c = 0; c < ch; c++) {
            const unsigned char* p = data + ((size_t)i * ch + c) * bps;
            float v;
            if (fmt == 3) {
                memcpy(&v, p, 4);
            } else if (bits == 16) {
                v = (int16_t)le16(p) / 32768.0f;
            } else if (bits == 24) {
                int32_t s = (int32_t)((uint32_t)p[0] << 8 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 24) >> 8;
                v = s / 8388608.0f;
            } else {
                v = (int32_t)le32(p) / 2147483648.0f;
            }
            acc += v;
        }
        x[i] = acc / ch;
    }
    free(data);
    *out = x;
    *frames = n;
    *rate = sr;
    return 0;
}

static void put32(unsigned char* p, uint32_t v) { p[0] = v; p[1] = v >> 8; p[2] = v >> 16; p[3] = v >> 24; }
static void put16(unsigned char* p, uint16_t v) { p[0] = v; p[1] = v >> 8; }

int wav_write_mono16(const char* path, const float* x, int frames, int rate) {
    FILE* f = fopen(path, "wb");
    if (!f) return -1;
    unsigned char h[44];
    memcpy(h, "RIFF", 4);
    put32(h + 4, 36 + (uint32_t)frames * 2);
    memcpy(h + 8, "WAVEfmt ", 8);
    put32(h + 16, 16);
    put16(h + 20, 1);
    put16(h + 22, 1);
    put32(h + 24, (uint32_t)rate);
    put32(h + 28, (uint32_t)rate * 2);
    put16(h + 32, 2);
    put16(h + 34, 16);
    memcpy(h + 36, "data", 4);
    put32(h + 40, (uint32_t)frames * 2);
    int ok = fwrite(h, 1, 44, f) == 44;
    for (int i = 0; ok && i < frames; i++) {
        float v = x[i] * 32767.0f;
        if (v > 32767.0f) v = 32767.0f;
        if (v < -32768.0f) v = -32768.0f;
        unsigned char b[2];
        put16(b, (uint16_t)(int16_t)v);
        ok = fwrite(b, 1, 2, f) == 2;
    }
    return fclose(f) == 0 && ok ? 0 : -1;
}
