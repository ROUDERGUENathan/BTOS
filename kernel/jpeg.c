/* BTOS — décodeur JPEG « baseline » écrit de zéro (ITU-T T.81).
 * Huffman, quantification, IDCT 8x8, sous-échantillonnage des couleurs, YCbCr -> RGB.
 * Le JPEG progressif n'est pas encore pris en charge. */
#include "jpeg.h"

#ifdef JPEG_TEST
#include <string.h>
#include <stdlib.h>
#define kmalloc malloc
#define kcalloc(n) calloc(1, n)
#define kfree free
#else
#include "kernel.h"
#endif

typedef struct { uint8_t len[257]; uint16_t code[257]; uint8_t val[256]; int n;
                 int maxcode[18], valptr[17], mincode[17]; } huff_t;
typedef struct { int id, h, v, tq, td, ta; int dc; int bw, bh; uint8_t *px; } comp_t;

typedef struct {
    const uint8_t *p, *end;
    uint32_t bits; int nbits;
    uint16_t q[4][64];
    huff_t hdc[4], hac[4];
    comp_t c[3]; int nc;
    int w, h, hmax, vmax, restart;
    bool progressive;
} dec_t;

static const uint8_t ZZ[64] = {
    0, 1, 8, 16, 9, 2, 3, 10, 17, 24, 32, 25, 18, 11, 4, 5, 12, 19, 26, 33, 40, 48, 41, 34, 27, 20, 13, 6, 7, 14, 21,
    28, 35, 42, 49, 56, 57, 50, 43, 36, 29, 22, 15, 23, 30, 37, 44, 51, 58, 59, 52, 45, 38, 31, 39, 46, 53, 60, 61,
    54, 47, 55, 62, 63 };

static int u16(const uint8_t *p) { return (p[0] << 8) | p[1]; }

static void build_huff(huff_t *h, const uint8_t counts[16], const uint8_t *vals) {
    int k = 0, code = 0;
    for (int l = 1; l <= 16; l++) {
        h->valptr[l] = k;
        h->mincode[l] = code;
        for (int i = 0; i < counts[l - 1]; i++) { h->val[k] = vals[k]; k++; code++; }
        h->maxcode[l] = counts[l - 1] ? code - 1 : -1;
        code <<= 1;
    }
    h->maxcode[17] = 0x7fffffff;
    h->n = k;
}

/* ---- lecture bit à bit (gère les octets 0xFF00 de « bourrage ») ---- */
static int getbit(dec_t *d) {
    if (!d->nbits) {
        uint8_t b = 0;
        if (d->p < d->end) {
            b = *d->p++;
            if (b == 0xFF) {
                uint8_t n = d->p < d->end ? *d->p : 0;
                if (n == 0) d->p++;
                else if (n >= 0xD0 && n <= 0xD7) { b = 0; }        /* marqueur RST rencontré : on rend des zéros */
                else { b = 0; d->p--; }
            }
        }
        d->bits = b; d->nbits = 8;
    }
    d->nbits--;
    return (d->bits >> d->nbits) & 1;
}

static int getbits(dec_t *d, int n) { int v = 0; while (n--) v = (v << 1) | getbit(d); return v; }

static int decode_huff(dec_t *d, huff_t *h) {
    int code = 0;
    for (int l = 1; l <= 16; l++) {
        code = (code << 1) | getbit(d);
        if (h->maxcode[l] >= 0 && code <= h->maxcode[l] && code >= h->mincode[l])
            return h->val[h->valptr[l] + code - h->mincode[l]];
    }
    return -1;
}

static int extend(int v, int t) { return v < (1 << (t - 1)) ? v - (1 << t) + 1 : v; }

/* ---- IDCT 8x8 (séparable, en virgule fixe) ---- */
static int clamp(int v) { return v < 0 ? 0 : v > 255 ? 255 : v; }

static void idct(int *in, uint8_t *out, int stride) {
    /* cos((2x+1)uπ/16) * 4096, avec le facteur 1/sqrt(2) pour u = 0 */
    static int T[8][8];
    static bool init;
    if (!init) {
        static const int C[8] = { 4096, 4017, 3784, 3406, 2896, 2276, 1567, 799 };   /* 4096·cos(kπ/16) */
        for (int x = 0; x < 8; x++)
            for (int u = 0; u < 8; u++) {
                int k = ((2 * x + 1) * u) % 32, s = 1;
                if (k > 16) k = 32 - k;
                if (k > 8) { k = 16 - k; s = -1; }
                int c = k == 8 ? 0 : C[k] * s;
                T[x][u] = u == 0 ? 2896 : c;
            }
        init = true;
    }
    int tmp[64];
    for (int y = 0; y < 8; y++)                 /* lignes */
        for (int x = 0; x < 8; x++) {
            int s = 0;
            for (int u = 0; u < 8; u++) s += in[y * 8 + u] * T[x][u];
            tmp[y * 8 + x] = s >> 10;
        }
    for (int x = 0; x < 8; x++)                 /* colonnes */
        for (int y = 0; y < 8; y++) {
            int s = 0;
            for (int v = 0; v < 8; v++) s += tmp[v * 8 + x] * T[y][v];
            out[y * stride + x] = clamp(((s >> 14) + 128 * 4 + 2) >> 2);
        }
}

static bool decode_block(dec_t *d, comp_t *c, uint8_t *out, int stride) {
    int blk[64] = {0};
    int t = decode_huff(d, &d->hdc[c->td]);
    if (t < 0 || t > 16) return false;
    int diff = t ? extend(getbits(d, t), t) : 0;
    c->dc += diff;
    blk[0] = c->dc * d->q[c->tq][0];
    for (int k = 1; k < 64;) {
        int rs = decode_huff(d, &d->hac[c->ta]);
        if (rs < 0) return false;
        int r = rs >> 4, s = rs & 15;
        if (!s) { if (r == 15) { k += 16; continue; } break; }
        k += r;
        if (k > 63) break;
        blk[ZZ[k]] = extend(getbits(d, s), s) * d->q[c->tq][k];
        k++;
    }
    idct(blk, out, stride);
    return true;
}

static bool decode_scan(dec_t *d) {
    int mw = 8 * d->hmax, mh = 8 * d->vmax;
    int mx = (d->w + mw - 1) / mw, my = (d->h + mh - 1) / mh;
    for (int i = 0; i < d->nc; i++) {
        comp_t *c = &d->c[i];
        c->bw = mx * c->h * 8; c->bh = my * c->v * 8;
        c->px = kmalloc(c->bw * c->bh);
        if (!c->px) return false;
        c->dc = 0;
    }
    int count = 0;
    for (int y = 0; y < my; y++)
        for (int x = 0; x < mx; x++) {
            if (d->restart && count && count % d->restart == 0) {
                d->nbits = 0;
                while (d->p + 1 < d->end && !(d->p[0] == 0xFF && d->p[1] >= 0xD0 && d->p[1] <= 0xD7)) d->p++;
                if (d->p + 1 < d->end) d->p += 2;
                for (int i = 0; i < d->nc; i++) d->c[i].dc = 0;
            }
            for (int i = 0; i < d->nc; i++) {
                comp_t *c = &d->c[i];
                for (int by = 0; by < c->v; by++)
                    for (int bx = 0; bx < c->h; bx++) {
                        int ox = (x * c->h + bx) * 8, oy = (y * c->v + by) * 8;
                        if (!decode_block(d, c, c->px + oy * c->bw + ox, c->bw)) return false;
                    }
            }
            count++;
        }
    return true;
}

uint32_t *jpeg_decode(const uint8_t *data, int len, int *w, int *h) {
    dec_t *d = kcalloc(sizeof *d);
    uint32_t *out = 0;
    if (!d || len < 4 || data[0] != 0xFF || data[1] != 0xD8) goto done;
    d->p = data + 2; d->end = data + len;
    while (d->p + 4 <= d->end) {
        if (d->p[0] != 0xFF) { d->p++; continue; }
        int m = d->p[1];
        if (m == 0xD8 || m == 0x01 || (m >= 0xD0 && m <= 0xD7) || m == 0xFF) { d->p += (m == 0xFF) ? 1 : 2; continue; }
        if (m == 0xD9) break;
        int l = u16(d->p + 2);
        const uint8_t *s = d->p + 4, *e = d->p + 2 + l;
        if (l < 2 || e > d->end) goto done;        /* longueur annoncée incohérente */
        if (m == 0xDB) {                                     /* tables de quantification */
            while (s < e) {
                int pq = *s >> 4, tq = *s & 3; s++;
                if (e - s < (pq ? 128 : 64)) goto done;
                for (int i = 0; i < 64; i++) { d->q[tq][i] = pq ? u16(s) : *s; s += pq ? 2 : 1; }
            }
        } else if (m == 0xC4) {                              /* tables de Huffman */
            while (s + 17 <= e) {
                int tc = *s >> 4, th = *s & 3; s++;
                const uint8_t *counts = s; s += 16;
                int n = 0; for (int i = 0; i < 16; i++) n += counts[i];
                if (n > 256 || s + n > e) goto done;
                build_huff(tc ? &d->hac[th] : &d->hdc[th], counts, s);
                s += n;
            }
        } else if (m == 0xC0 || m == 0xC1) {                 /* début d'image (baseline) */
            if (d->w || e - s < 6) goto done;                 /* une seule image */
            d->h = u16(s + 1); d->w = u16(s + 3); d->nc = s[5];
            if (d->nc != 1 && d->nc != 3) goto done;
            if (d->w <= 0 || d->h <= 0 || d->w > 4096 || d->h > 4096) goto done;
            s += 6;
            if (e - s < 3 * d->nc) goto done;
            for (int i = 0; i < d->nc; i++, s += 3) {
                d->c[i].id = s[0]; d->c[i].h = s[1] >> 4; d->c[i].v = s[1] & 15; d->c[i].tq = s[2] & 3;
                if (!d->c[i].h || !d->c[i].v || d->c[i].h > 2 || d->c[i].v > 2) goto done;
                if (d->c[i].h > d->hmax) d->hmax = d->c[i].h;
                if (d->c[i].v > d->vmax) d->vmax = d->c[i].v;
            }
        } else if (m == 0xC2) { d->progressive = true; goto done; }
        else if (m == 0xDD) { if (e - s < 2) goto done; d->restart = u16(s); }
        else if (m == 0xDA) {                                /* début des données */
            if (e - s < 1 || e - s < 1 + 2 * s[0]) goto done;
            int ns = s[0];
            for (int i = 0; i < ns; i++)
                for (int j = 0; j < d->nc; j++)
                    if (d->c[j].id == s[1 + 2 * i]) { d->c[j].td = (s[2 + 2 * i] >> 4) & 3; d->c[j].ta = s[2 + 2 * i] & 3; }
            d->p = e;
            if (!d->w || !decode_scan(d)) goto done;
            break;
        }
        d->p = e;
    }
    if (!d->c[0].px) goto done;

    out = kmalloc(d->w * d->h * 4);
    if (!out) goto done;
    for (int y = 0; y < d->h; y++)
        for (int x = 0; x < d->w; x++) {
            int Y = d->c[0].px[(y * d->c[0].v / d->vmax) * d->c[0].bw + x * d->c[0].h / d->hmax];
            int r = Y, g = Y, b = Y;
            if (d->nc == 3) {
                comp_t *cb = &d->c[1], *cr = &d->c[2];
                int Cb = cb->px[(y * cb->v / d->vmax) * cb->bw + x * cb->h / d->hmax] - 128;
                int Cr = cr->px[(y * cr->v / d->vmax) * cr->bw + x * cr->h / d->hmax] - 128;
                r = clamp(Y + ((91881 * Cr) >> 16));
                g = clamp(Y - ((22554 * Cb + 46802 * Cr) >> 16));
                b = clamp(Y + ((116130 * Cb) >> 16));
            }
            out[y * d->w + x] = 0xFF000000u | (r << 16) | (g << 8) | b;
        }
    *w = d->w; *h = d->h;
done:
    if (d) { for (int i = 0; i < 3; i++) if (d->c[i].px) kfree(d->c[i].px); kfree(d); }
    return out;
}
