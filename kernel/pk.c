/* BTOS — signatures à clé publique, écrites de zéro.
 * Références : FIPS 180-4 (SHA-512), RFC 8017 (RSA), FIPS 186-4 (ECDSA),
 * Montgomery « CIOS » pour la multiplication modulaire. */
#include "pk.h"
#include "crypto.h"

/* ================================================================ SHA-384 / 512 */
static const uint64_t K[80] = {
    0x428a2f98d728ae22ull, 0x7137449123ef65cdull, 0xb5c0fbcfec4d3b2full, 0xe9b5dba58189dbbcull,
    0x3956c25bf348b538ull, 0x59f111f1b605d019ull, 0x923f82a4af194f9bull, 0xab1c5ed5da6d8118ull,
    0xd807aa98a3030242ull, 0x12835b0145706fbeull, 0x243185be4ee4b28cull, 0x550c7dc3d5ffb4e2ull,
    0x72be5d74f27b896full, 0x80deb1fe3b1696b1ull, 0x9bdc06a725c71235ull, 0xc19bf174cf692694ull,
    0xe49b69c19ef14ad2ull, 0xefbe4786384f25e3ull, 0x0fc19dc68b8cd5b5ull, 0x240ca1cc77ac9c65ull,
    0x2de92c6f592b0275ull, 0x4a7484aa6ea6e483ull, 0x5cb0a9dcbd41fbd4ull, 0x76f988da831153b5ull,
    0x983e5152ee66dfabull, 0xa831c66d2db43210ull, 0xb00327c898fb213full, 0xbf597fc7beef0ee4ull,
    0xc6e00bf33da88fc2ull, 0xd5a79147930aa725ull, 0x06ca6351e003826full, 0x142929670a0e6e70ull,
    0x27b70a8546d22ffcull, 0x2e1b21385c26c926ull, 0x4d2c6dfc5ac42aedull, 0x53380d139d95b3dfull,
    0x650a73548baf63deull, 0x766a0abb3c77b2a8ull, 0x81c2c92e47edaee6ull, 0x92722c851482353bull,
    0xa2bfe8a14cf10364ull, 0xa81a664bbc423001ull, 0xc24b8b70d0f89791ull, 0xc76c51a30654be30ull,
    0xd192e819d6ef5218ull, 0xd69906245565a910ull, 0xf40e35855771202aull, 0x106aa07032bbd1b8ull,
    0x19a4c116b8d2d0c8ull, 0x1e376c085141ab53ull, 0x2748774cdf8eeb99ull, 0x34b0bcb5e19b48a8ull,
    0x391c0cb3c5c95a63ull, 0x4ed8aa4ae3418acbull, 0x5b9cca4f7763e373ull, 0x682e6ff3d6b2b8a3ull,
    0x748f82ee5defb2fcull, 0x78a5636f43172f60ull, 0x84c87814a1f0ab72ull, 0x8cc702081a6439ecull,
    0x90befffa23631e28ull, 0xa4506cebde82bde9ull, 0xbef9a3f7b2c67915ull, 0xc67178f2e372532bull,
    0xca273eceea26619cull, 0xd186b8c721c0c207ull, 0xeada7dd6cde0eb1eull, 0xf57d4f7fee6ed178ull,
    0x06f067aa72176fbaull, 0x0a637dc5a2c898a6ull, 0x113f9804bef90daeull, 0x1b710b35131c471bull,
    0x28db77f523047d84ull, 0x32caab7b40c72493ull, 0x3c9ebe0a15c9bebcull, 0x431d67c49c100d4cull,
    0x4cc5d4becb3e42b6ull, 0x597f299cfc657e2aull, 0x5fcb6fab3ad6faecull, 0x6c44198c4a475817ull };

static uint64_t rotr(uint64_t x, int n) { return (x >> n) | (x << (64 - n)); }

static void sha512_bloc(uint64_t h[8], const uint8_t *p) {
    uint64_t w[80], v[8];
    for (int i = 0; i < 16; i++) {
        w[i] = 0;
        for (int j = 0; j < 8; j++) w[i] = (w[i] << 8) | p[i * 8 + j];
    }
    for (int i = 16; i < 80; i++) {
        uint64_t s0 = rotr(w[i - 15], 1) ^ rotr(w[i - 15], 8) ^ (w[i - 15] >> 7);
        uint64_t s1 = rotr(w[i - 2], 19) ^ rotr(w[i - 2], 61) ^ (w[i - 2] >> 6);
        w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }
    for (int i = 0; i < 8; i++) v[i] = h[i];
    for (int i = 0; i < 80; i++) {
        uint64_t a = v[0], e = v[4];
        uint64_t t1 = v[7] + (rotr(e, 14) ^ rotr(e, 18) ^ rotr(e, 41)) + ((e & v[5]) ^ (~e & v[6])) + K[i] + w[i];
        uint64_t t2 = (rotr(a, 28) ^ rotr(a, 34) ^ rotr(a, 39)) + ((a & v[1]) ^ (a & v[2]) ^ (v[1] & v[2]));
        for (int j = 7; j > 0; j--) v[j] = v[j - 1];
        v[4] += t1;
        v[0] = t1 + t2;
    }
    for (int i = 0; i < 8; i++) h[i] += v[i];
}

static void sha512_calc(const uint64_t iv[8], const uint8_t *data, size_t len, uint8_t *out, int mots) {
    uint64_t h[8];
    uint8_t fin[256];
    for (int i = 0; i < 8; i++) h[i] = iv[i];
    size_t i = 0;
    for (; len - i >= 128; i += 128) sha512_bloc(h, data + i);
    size_t reste = len - i, total = reste + 17 <= 128 ? 128 : 256;
    memset(fin, 0, sizeof fin);
    memcpy(fin, data + i, reste);
    fin[reste] = 0x80;
    uint64_t bits = (uint64_t)len * 8;
    for (int j = 0; j < 8; j++) fin[total - 1 - j] = bits >> (8 * j);
    sha512_bloc(h, fin);
    if (total == 256) sha512_bloc(h, fin + 128);
    for (int m = 0; m < mots; m++)
        for (int j = 0; j < 8; j++) out[m * 8 + j] = h[m] >> (56 - 8 * j);
}

int hacher(int alg, const void *data, size_t len, uint8_t out[64]) {
    static const uint64_t iv384[8] = { 0xcbbb9d5dc1059ed8ull, 0x629a292a367cd507ull, 0x9159015a3070dd17ull, 0x152fecd8f70e5939ull,
                                       0x67332667ffc00b31ull, 0x8eb44a8768581511ull, 0xdb0c2e0d64f98fa7ull, 0x47b5481dbefa4fa4ull };
    static const uint64_t iv512[8] = { 0x6a09e667f3bcc908ull, 0xbb67ae8584caa73bull, 0x3c6ef372fe94f82bull, 0xa54ff53a5f1d36f1ull,
                                       0x510e527fade682d1ull, 0x9b05688c2b3e6c1full, 0x1f83d9abfb41bd6bull, 0x5be0cd19137e2179ull };
    if (alg == H_SHA256) { sha256(data, len, out); return 32; }
    if (alg == H_SHA384) { sha512_calc(iv384, data, len, out, 6); return 48; }
    sha512_calc(iv512, data, len, out, 8);
    return 64;
}

/* ================================================================ grands nombres */
#define MOTS 128                          /* jusqu'à 4096 bits */
typedef struct { uint32_t v[MOTS]; } gn_t;
typedef struct {
    int n;                                /* nombre de mots utiles */
    uint32_t n0;                          /* -m^-1 mod 2^32 */
    gn_t m, r2;                           /* module impair, R^2 mod m */
} mod_t;

static void gn_zero(gn_t *a) { memset(a, 0, sizeof *a); }

/* lit un entier grand-boutiste ; false s'il ne tient pas sur n mots */
static bool gn_lire(gn_t *a, const uint8_t *p, int len, int n) {
    gn_zero(a);
    while (len > 0 && !*p) { p++; len--; }
    if (len > n * 4) return false;
    for (int i = 0; i < len; i++) a->v[i / 4] |= (uint32_t)p[len - 1 - i] << (8 * (i % 4));
    return true;
}

static void gn_ecrire(const gn_t *a, uint8_t *p, int len) {
    for (int i = 0; i < len; i++) p[len - 1 - i] = a->v[i / 4] >> (8 * (i % 4));
}

static int gn_comparer(const gn_t *a, const gn_t *b, int n) {
    for (int i = n - 1; i >= 0; i--)
        if (a->v[i] != b->v[i]) return a->v[i] > b->v[i] ? 1 : -1;
    return 0;
}

static bool gn_nul(const gn_t *a, int n) {
    for (int i = 0; i < n; i++) if (a->v[i]) return false;
    return true;
}

static uint32_t gn_plus(gn_t *r, const gn_t *a, const gn_t *b, int n) {
    uint64_t c = 0;
    for (int i = 0; i < n; i++) { c += (uint64_t)a->v[i] + b->v[i]; r->v[i] = (uint32_t)c; c >>= 32; }
    return (uint32_t)c;
}

static uint32_t gn_moins(gn_t *r, const gn_t *a, const gn_t *b, int n) {
    uint32_t retenue = 0;
    for (int i = 0; i < n; i++) {
        uint64_t d = (uint64_t)a->v[i] - b->v[i] - retenue;
        r->v[i] = (uint32_t)d;
        retenue = (d >> 32) & 1;
    }
    return retenue;
}

static void mod_plus(gn_t *r, const gn_t *a, const gn_t *b, const mod_t *m) {
    uint32_t c = gn_plus(r, a, b, m->n);
    if (c || gn_comparer(r, &m->m, m->n) >= 0) gn_moins(r, r, &m->m, m->n);
}

static void mod_moins(gn_t *r, const gn_t *a, const gn_t *b, const mod_t *m) {
    if (gn_moins(r, a, b, m->n)) gn_plus(r, r, &m->m, m->n);
}

/* r = a * b / R mod m (CIOS). r peut être a ou b. */
static void mont(gn_t *r, const gn_t *a, const gn_t *b, const mod_t *m) {
    uint32_t t[MOTS + 2] = { 0 };
    int n = m->n;
    for (int i = 0; i < n; i++) {
        uint64_t c = 0;
        for (int j = 0; j < n; j++) {
            c += (uint64_t)a->v[j] * b->v[i] + t[j];
            t[j] = (uint32_t)c; c >>= 32;
        }
        c += t[n]; t[n] = (uint32_t)c; t[n + 1] = c >> 32;
        uint32_t q = t[0] * m->n0;
        c = (uint64_t)q * m->m.v[0] + t[0]; c >>= 32;
        for (int j = 1; j < n; j++) {
            c += (uint64_t)q * m->m.v[j] + t[j];
            t[j - 1] = (uint32_t)c; c >>= 32;
        }
        c += t[n]; t[n - 1] = (uint32_t)c;
        t[n] = t[n + 1] + (uint32_t)(c >> 32);
    }
    gn_t res;
    gn_zero(&res);
    memcpy(res.v, t, n * 4);
    if (t[n] || gn_comparer(&res, &m->m, n) >= 0) gn_moins(&res, &res, &m->m, n);
    *r = res;
}

static bool mod_init(mod_t *m, const uint8_t *p, int len) {
    while (len > 0 && !*p) { p++; len--; }
    if (len < 4 || len > MOTS * 4 || !(p[len - 1] & 1)) return false;
    m->n = (len + 3) / 4;
    gn_lire(&m->m, p, len, m->n);
    uint32_t inv = 1;
    for (int i = 0; i < 5; i++) inv *= 2 - m->m.v[0] * inv;   /* Newton */
    m->n0 = 0u - inv;
    gn_zero(&m->r2);
    m->r2.v[0] = 1;
    for (int i = 0; i < 64 * m->n; i++) mod_plus(&m->r2, &m->r2, &m->r2, m);
    return true;
}

static void vers_mont(gn_t *r, const gn_t *a, const mod_t *m) { mont(r, a, &m->r2, m); }
static void de_mont(gn_t *r, const gn_t *a, const mod_t *m) {
    gn_t un; gn_zero(&un); un.v[0] = 1;
    mont(r, a, &un, m);
}

/* r = base^exp mod m ; base et r en représentation ordinaire */
static void puissance(gn_t *r, const gn_t *base, const uint8_t *exp, int elen, const mod_t *m) {
    gn_t b, acc, un;
    gn_zero(&un); un.v[0] = 1;
    vers_mont(&b, base, m);
    vers_mont(&acc, &un, m);
    for (int i = 0; i < elen * 8; i++) {
        mont(&acc, &acc, &acc, m);
        if (exp[i / 8] & (0x80 >> (i % 8))) mont(&acc, &acc, &b, m);
    }
    de_mont(r, &acc, m);
}

/* ================================================================ RSA */
/* em = signature^e mod n, sur nlen octets */
static bool rsa_brut(const cle_t *cle, const uint8_t *sig, int siglen, uint8_t *em) {
    if (cle->type != CLE_RSA || cle->nlen < 256 || cle->nlen > MOTS * 4 || siglen != cle->nlen) return false;
    if (cle->elen < 1 || cle->elen > 8 || !(cle->e[cle->elen - 1] & 1)) return false;
    if (cle->elen == 1 && cle->e[0] < 3) return false;
    static mod_t m;
    gn_t s, x;
    if (!mod_init(&m, cle->n, cle->nlen) || !gn_lire(&s, sig, siglen, m.n)) return false;
    if (gn_comparer(&s, &m.m, m.n) >= 0) return false;
    puissance(&x, &s, cle->e, cle->elen, &m);
    gn_ecrire(&x, em, cle->nlen);
    return true;
}

bool rsa_pkcs1(const cle_t *cle, int alg, const uint8_t *hash, const uint8_t *sig, int siglen) {
    static const uint8_t prefixe[3][19] = {
        { 0x30,0x31,0x30,0x0d,0x06,0x09,0x60,0x86,0x48,0x01,0x65,0x03,0x04,0x02,0x01,0x05,0x00,0x04,0x20 },
        { 0x30,0x41,0x30,0x0d,0x06,0x09,0x60,0x86,0x48,0x01,0x65,0x03,0x04,0x02,0x02,0x05,0x00,0x04,0x30 },
        { 0x30,0x51,0x30,0x0d,0x06,0x09,0x60,0x86,0x48,0x01,0x65,0x03,0x04,0x02,0x03,0x05,0x00,0x04,0x40 } };
    uint8_t em[MOTS * 4], attendu[MOTS * 4];
    if (alg < H_SHA256 || alg > H_SHA512 || !rsa_brut(cle, sig, siglen, em)) return false;
    int hlen = 16 + 16 * alg, k = cle->nlen, t = 19 + hlen;
    memset(attendu, 0xFF, k);
    attendu[0] = 0; attendu[1] = 1; attendu[k - t - 1] = 0;
    memcpy(attendu + k - t, prefixe[alg - 1], 19);
    memcpy(attendu + k - hlen, hash, hlen);
    return !memcmp(em, attendu, k);
}

bool rsa_pss(const cle_t *cle, int alg, const uint8_t *hash, const uint8_t *sig, int siglen) {
    uint8_t brut[MOTS * 4], db[MOTS * 4], masque[64], graine[68], h2[64], m2[8 + 64 + 64];
    if (alg < H_SHA256 || alg > H_SHA512 || !rsa_brut(cle, sig, siglen, brut)) return false;
    int hlen = 16 + 16 * alg;
    const uint8_t *p = cle->n;
    int nl = cle->nlen;
    while (nl && !*p) { p++; nl--; }
    int bits = nl * 8;
    for (uint8_t t = p[0]; !(t & 0x80); t <<= 1) bits--;
    int embits = bits - 1, emlen = (embits + 7) / 8;
    const uint8_t *em = brut + (cle->nlen - emlen);
    for (int i = 0; i < cle->nlen - emlen; i++) if (brut[i]) return false;
    if (emlen < 2 * hlen + 2 || em[emlen - 1] != 0xBC) return false;
    int dblen = emlen - hlen - 1, zeros = 8 * emlen - embits;
    if (zeros && (em[0] >> (8 - zeros))) return false;
    const uint8_t *h = em + dblen;
    /* MGF1 */
    memcpy(graine, h, hlen);
    for (int pos = 0, c = 0; pos < dblen; c++) {
        graine[hlen] = c >> 24; graine[hlen + 1] = c >> 16; graine[hlen + 2] = c >> 8; graine[hlen + 3] = c;
        hacher(alg, graine, hlen + 4, masque);
        for (int i = 0; i < hlen && pos < dblen; i++, pos++) db[pos] = em[pos] ^ masque[i];
    }
    if (zeros) db[0] &= 0xFF >> zeros;
    int ps = dblen - hlen - 1;                     /* sel de la taille de l'empreinte */
    for (int i = 0; i < ps; i++) if (db[i]) return false;
    if (db[ps] != 1) return false;
    memset(m2, 0, 8);
    memcpy(m2 + 8, hash, hlen);
    memcpy(m2 + 8 + hlen, db + ps + 1, hlen);
    hacher(alg, m2, 8 + 2 * hlen, h2);
    return !memcmp(h2, h, hlen);
}

/* ================================================================ courbes P-256 et P-384 */
typedef struct { int len; const char *p, *b, *gx, *gy, *n; } courbe_t;
static const courbe_t P256 = { 32,
    "ffffffff00000001000000000000000000000000ffffffffffffffffffffffff",
    "5ac635d8aa3a93e7b3ebbd55769886bc651d06b0cc53b0f63bce3c3e27d2604b",
    "6b17d1f2e12c4247f8bce6e563a440f277037d812deb33a0f4a13945d898c296",
    "4fe342e2fe1a7f9b8ee7eb4a7c0f9e162bce33576b315ececbb6406837bf51f5",
    "ffffffff00000000ffffffffffffffffbce6faada7179e84f3b9cac2fc632551" };
static const courbe_t P384 = { 48,
    "fffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffeffffffff0000000000000000ffffffff",
    "b3312fa7e23ee7e4988e056be3f82d19181d9c6efe8141120314088f5013875ac656398d8a2ed19d2a85c8edd3ec2aef",
    "aa87ca22be8b05378eb1c71ef320ad746e1d3b628ba79b9859f741e082542a385502f25dbf55296c3a545e3872760ab7",
    "3617de4a96262c6f5d9e98bf9292dc29f8f41dbd289a147ce9da3113b5f0b8c00a60b1ce1d7e819d7a431d7c90ea0e5f",
    "ffffffffffffffffffffffffffffffffffffffffffffffffc7634d81f4372ddf581a0db248b0a77aecec196accc52973" };

static void hexa(const char *s, uint8_t *out, int len) {
    for (int i = 0; i < 2 * len; i++) {
        int v = s[i] <= '9' ? s[i] - '0' : s[i] - 'a' + 10;
        out[i / 2] = i & 1 ? out[i / 2] | v : v << 4;
    }
}

typedef struct { gn_t x, y, z; } point_t;          /* jacobiennes, forme de Montgomery */

static void doubler(point_t *r, const point_t *a, const mod_t *p) {
    gn_t delta, gamma, beta, alpha, t, u, x3, y3, z3;
    if (gn_nul(&a->z, p->n)) { *r = *a; return; }
    mont(&delta, &a->z, &a->z, p);
    mont(&gamma, &a->y, &a->y, p);
    mont(&beta, &a->x, &gamma, p);
    mod_moins(&t, &a->x, &delta, p);
    mod_plus(&u, &a->x, &delta, p);
    mont(&t, &t, &u, p);
    mod_plus(&alpha, &t, &t, p); mod_plus(&alpha, &alpha, &t, p);        /* 3 (x - delta)(x + delta) */
    mod_plus(&t, &beta, &beta, p); mod_plus(&t, &t, &t, p);              /* 4 beta */
    mod_plus(&u, &t, &t, p);                                             /* 8 beta */
    mont(&x3, &alpha, &alpha, p); mod_moins(&x3, &x3, &u, p);
    mod_plus(&z3, &a->y, &a->z, p); mont(&z3, &z3, &z3, p);
    mod_moins(&z3, &z3, &gamma, p); mod_moins(&z3, &z3, &delta, p);
    mod_moins(&t, &t, &x3, p); mont(&y3, &alpha, &t, p);
    mont(&u, &gamma, &gamma, p);
    mod_plus(&u, &u, &u, p); mod_plus(&u, &u, &u, p); mod_plus(&u, &u, &u, p);
    mod_moins(&y3, &y3, &u, p);
    r->x = x3; r->y = y3; r->z = z3;
}

static void ajouter(point_t *r, const point_t *a, const point_t *b, const mod_t *p) {
    gn_t z1, z2, u1, u2, s1, s2, h, rr, hh, hhh, v, x3, y3, z3;
    if (gn_nul(&a->z, p->n)) { *r = *b; return; }
    if (gn_nul(&b->z, p->n)) { *r = *a; return; }
    mont(&z1, &a->z, &a->z, p); mont(&z2, &b->z, &b->z, p);
    mont(&u1, &a->x, &z2, p);   mont(&u2, &b->x, &z1, p);
    mont(&s1, &a->y, &b->z, p); mont(&s1, &s1, &z2, p);
    mont(&s2, &b->y, &a->z, p); mont(&s2, &s2, &z1, p);
    mod_moins(&h, &u2, &u1, p); mod_moins(&rr, &s2, &s1, p);
    if (gn_nul(&h, p->n)) {
        if (gn_nul(&rr, p->n)) doubler(r, a, p);
        else gn_zero(&r->z);                                    /* point à l'infini */
        return;
    }
    mont(&hh, &h, &h, p); mont(&hhh, &h, &hh, p); mont(&v, &u1, &hh, p);
    mont(&x3, &rr, &rr, p); mod_moins(&x3, &x3, &hhh, p); mod_moins(&x3, &x3, &v, p); mod_moins(&x3, &x3, &v, p);
    mod_moins(&y3, &v, &x3, p); mont(&y3, &rr, &y3, p);
    mont(&s1, &s1, &hhh, p); mod_moins(&y3, &y3, &s1, p);
    mont(&z3, &a->z, &b->z, p); mont(&z3, &z3, &h, p);
    r->x = x3; r->y = y3; r->z = z3;
}

bool p256_multiplier(const uint8_t k[32], const uint8_t *point, uint8_t resultat[65]) {
    static mod_t p, q;
    uint8_t tmp[32], gx[32], gy[32];
    gn_t s, x, y, b, gauche, droite, t, e, deux, un, z2, z3, inv;
    hexa(P256.p, tmp, 32); mod_init(&p, tmp, 32);
    hexa(P256.n, tmp, 32); mod_init(&q, tmp, 32);
    if (!gn_lire(&s, k, 32, q.n)) return false;
    if (gn_comparer(&s, &q.m, q.n) >= 0) gn_moins(&s, &s, &q.m, q.n);
    if (gn_nul(&s, q.n)) return false;

    if (point && point[0] != 4) return false;
    if (!point) { hexa(P256.gx, gx, 32); hexa(P256.gy, gy, 32); }
    if (!gn_lire(&x, point ? point + 1 : gx, 32, p.n) || !gn_lire(&y, point ? point + 33 : gy, 32, p.n)) return false;
    if (gn_comparer(&x, &p.m, p.n) >= 0 || gn_comparer(&y, &p.m, p.n) >= 0) return false;
    point_t a, r;
    gn_zero(&un); un.v[0] = 1;
    vers_mont(&a.x, &x, &p); vers_mont(&a.y, &y, &p); vers_mont(&a.z, &un, &p);
    /* un point hors de la courbe pourrait faire fuir la clé : y² = x³ - 3x + b */
    hexa(P256.b, tmp, 32); gn_lire(&b, tmp, 32, p.n); vers_mont(&b, &b, &p);
    mont(&gauche, &a.y, &a.y, &p);
    mont(&droite, &a.x, &a.x, &p); mont(&droite, &droite, &a.x, &p);
    mod_plus(&t, &a.x, &a.x, &p); mod_plus(&t, &t, &a.x, &p);
    mod_moins(&droite, &droite, &t, &p); mod_plus(&droite, &droite, &b, &p);
    if (gn_comparer(&gauche, &droite, p.n)) return false;

    gn_zero(&r.x); gn_zero(&r.y); gn_zero(&r.z);
    for (int i = 255; i >= 0; i--) {
        doubler(&r, &r, &p);
        if (s.v[i / 32] >> (i % 32) & 1) ajouter(&r, &r, &a, &p);
    }
    if (gn_nul(&r.z, p.n)) return false;

    /* retour aux coordonnées ordinaires : X / Z² et Y / Z³ */
    mont(&z2, &r.z, &r.z, &p); mont(&z3, &z2, &r.z, &p);
    gn_zero(&deux); deux.v[0] = 2;
    gn_zero(&e); gn_moins(&e, &p.m, &deux, p.n);
    gn_ecrire(&e, tmp, 32);
    resultat[0] = 4;
    for (int c = 0; c < 2; c++) {
        gn_t n, v;
        de_mont(&n, c ? &z3 : &z2, &p);
        puissance(&inv, &n, tmp, 32, &p);
        vers_mont(&inv, &inv, &p);
        de_mont(&v, c ? &r.y : &r.x, &p);
        mont(&v, &v, &inv, &p);
        gn_ecrire(&v, resultat + 1 + 32 * c, 32);
    }
    return true;
}

/* lit un INTEGER DER positif */
static bool der_entier(const uint8_t **p, const uint8_t *fin, gn_t *a, int n) {
    if (fin - *p < 2 || (*p)[0] != 0x02 || (*p)[1] > 127) return false;
    int l = (*p)[1];
    if (l < 1 || l > fin - *p - 2 || ((*p)[2] & 0x80)) return false;
    if (!gn_lire(a, *p + 2, l, n)) return false;
    *p += 2 + l;
    return true;
}

bool ecdsa_verifier(const cle_t *cle, const uint8_t *hash, int hlen, const uint8_t *sig, int siglen) {
    const courbe_t *c = cle->type == CLE_P256 ? &P256 : cle->type == CLE_P384 ? &P384 : 0;
    if (!c || cle->plen != 1 + 2 * c->len || cle->point[0] != 4) return false;
    uint8_t tmp[48];
    static mod_t p, q;
    gn_t r, s, z, w, u1, u2, b, x, y;
    hexa(c->p, tmp, c->len); mod_init(&p, tmp, c->len);
    hexa(c->n, tmp, c->len); mod_init(&q, tmp, c->len);

    /* SEQUENCE { INTEGER r, INTEGER s } */
    if (siglen < 8 || sig[0] != 0x30) return false;
    const uint8_t *d = sig + 2, *fin = sig + siglen;
    if (sig[1] == 0x81) { if (sig[2] != siglen - 3) return false; d++; }
    else if (sig[1] != siglen - 2) return false;
    if (!der_entier(&d, fin, &r, q.n) || !der_entier(&d, fin, &s, q.n) || d != fin) return false;
    if (gn_nul(&r, q.n) || gn_comparer(&r, &q.m, q.n) >= 0) return false;
    if (gn_nul(&s, q.n) || gn_comparer(&s, &q.m, q.n) >= 0) return false;

    gn_lire(&z, hash, hlen < c->len ? hlen : c->len, q.n);
    if (gn_comparer(&z, &q.m, q.n) >= 0) gn_moins(&z, &z, &q.m, q.n);
    /* w = s^-1 mod n (petit théorème de Fermat) */
    gn_t deux; gn_zero(&deux); deux.v[0] = 2;
    gn_t e; gn_zero(&e); gn_moins(&e, &q.m, &deux, q.n);
    gn_ecrire(&e, tmp, c->len);
    puissance(&w, &s, tmp, c->len, &q);
    vers_mont(&w, &w, &q);
    mont(&u1, &z, &w, &q);                 /* z * s^-1 mod n */
    mont(&u2, &r, &w, &q);                 /* r * s^-1 mod n */

    /* clé publique : doit être un point de la courbe */
    if (!gn_lire(&x, cle->point + 1, c->len, p.n) || !gn_lire(&y, cle->point + 1 + c->len, c->len, p.n)) return false;
    if (gn_comparer(&x, &p.m, p.n) >= 0 || gn_comparer(&y, &p.m, p.n) >= 0) return false;
    point_t g, k, somme;
    gn_t un; gn_zero(&un); un.v[0] = 1;
    vers_mont(&k.x, &x, &p); vers_mont(&k.y, &y, &p); vers_mont(&k.z, &un, &p);
    hexa(c->b, tmp, c->len); gn_lire(&b, tmp, c->len, p.n); vers_mont(&b, &b, &p);
    gn_t gauche, droite, t;
    mont(&gauche, &k.y, &k.y, &p);
    mont(&droite, &k.x, &k.x, &p); mont(&droite, &droite, &k.x, &p);
    mod_plus(&t, &k.x, &k.x, &p); mod_plus(&t, &t, &k.x, &p);
    mod_moins(&droite, &droite, &t, &p); mod_plus(&droite, &droite, &b, &p);
    if (gn_comparer(&gauche, &droite, p.n)) return false;

    hexa(c->gx, tmp, c->len); gn_lire(&x, tmp, c->len, p.n); vers_mont(&g.x, &x, &p);
    hexa(c->gy, tmp, c->len); gn_lire(&y, tmp, c->len, p.n); vers_mont(&g.y, &y, &p);
    g.z = k.z;

    /* R = u1 G + u2 Q */
    gn_zero(&somme.x); gn_zero(&somme.y); gn_zero(&somme.z);
    for (int i = c->len * 8 - 1; i >= 0; i--) {
        doubler(&somme, &somme, &p);
        if (u1.v[i / 32] >> (i % 32) & 1) ajouter(&somme, &somme, &g, &p);
        if (u2.v[i / 32] >> (i % 32) & 1) ajouter(&somme, &somme, &k, &p);
    }
    if (gn_nul(&somme.z, p.n)) return false;

    /* x affine = X / Z^2, puis comparaison avec r modulo n */
    gn_t z2, inv;
    mont(&z2, &somme.z, &somme.z, &p);
    de_mont(&z2, &z2, &p);
    gn_zero(&e); gn_moins(&e, &p.m, &deux, p.n);
    gn_ecrire(&e, tmp, c->len);
    puissance(&inv, &z2, tmp, c->len, &p);
    vers_mont(&inv, &inv, &p);
    de_mont(&x, &somme.x, &p);
    mont(&x, &x, &inv, &p);
    if (gn_comparer(&x, &q.m, q.n) >= 0) gn_moins(&x, &x, &q.m, q.n);
    return !gn_comparer(&x, &r, q.n);
}
