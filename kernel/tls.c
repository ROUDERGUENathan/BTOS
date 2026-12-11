/* BTOS — client TLS 1.3 écrit de zéro, d'après la RFC 8446.
 * Échange de clés X25519, suites TLS_AES_128_GCM_SHA256 et TLS_CHACHA20_POLY1305_SHA256.
 *
 * Le certificat du serveur est vérifié (chaîne jusqu'à une autorité de confiance,
 * nom du site, dates) ainsi que sa signature sur la poignée de main. La
 * connexion est refusée sinon. Pas encore fait : la révocation.
 */
#include "tls.h"
#include "net.h"
#include "crypto.h"
#include "x509.h"

tls_info_t tls_info;

static struct {
    aead_t rx, tx;
    uint8_t rx_iv[12], tx_iv[12];
    uint32_t rx_seq, tx_seq;
    bool rx_enc, tx_enc;
    int suite;                       /* AEAD_* */
    sha256_t transcript;
} T;

static uint8_t rec[16384 + 512];

/* ---------------------------------------------------------------- enregistrements */
static void make_nonce(const uint8_t iv[12], uint32_t seq, uint8_t out[12]) {
    memcpy(out, iv, 12);
    out[8] ^= seq >> 24; out[9] ^= seq >> 16; out[10] ^= seq >> 8; out[11] ^= seq;
}

static bool send_record(uint8_t type, const uint8_t *data, int len) {
    static uint8_t out[16384 + 64];
    while (len > 0 || type == 20) {
        int n = len > 16000 ? 16000 : len;
        if (!T.tx_enc) {
            out[0] = type; out[1] = 3; out[2] = type == 22 ? 1 : 3; out[3] = n >> 8; out[4] = n;
            memcpy(out + 5, data, n);
            if (!tcp_send(out, 5 + n)) return false;
        } else {
            uint8_t inner[16384 + 1], nonce[12];
            memcpy(inner, data, n);
            inner[n] = type;
            int clen = n + 1 + 16;
            out[0] = 23; out[1] = 3; out[2] = 3; out[3] = clen >> 8; out[4] = clen;
            make_nonce(T.tx_iv, T.tx_seq++, nonce);
            aead_seal(&T.tx, nonce, out, 5, inner, n + 1, out + 5);
            if (!tcp_send(out, 5 + clen)) return false;
        }
        data += n; len -= n;
        if (type == 20) break;
    }
    return true;
}

/* lit un enregistrement ; renvoie le type de contenu (après déchiffrement), -1 en cas d'erreur, 0 si fermé */
static int read_record(uint8_t **data, int *len, int timeout_ms) {
    uint8_t h[5];
    int k = tcp_read(h, 1, timeout_ms);
    if (k <= 0) return 0;
    if (!tcp_read_exact(h + 1, 4, timeout_ms)) return -1;
    int n = (h[3] << 8) | h[4];
    if (n > (int)sizeof rec) return -1;
    if (!tcp_read_exact(rec, n, timeout_ms)) return -1;
    if (h[0] == 23 && T.rx_enc) {
        uint8_t nonce[12];
        make_nonce(T.rx_iv, T.rx_seq++, nonce);
        if (!aead_open(&T.rx, nonce, h, 5, rec, n, rec)) return -1;
        n -= 16;
        while (n > 0 && rec[n - 1] == 0) n--;        /* bourrage */
        if (n <= 0) return -1;
        n--;
        *data = rec; *len = n;
        return rec[n];
    }
    if (T.rx_enc && h[0] != 20) return -1;           /* en clair après le début du chiffrement */
    *data = rec; *len = n;
    return h[0];
}

/* ---------------------------------------------------------------- calcul des clés */
static void transcript_hash(uint8_t out[32]) { sha256_t c = T.transcript; sha256_final(&c, out); }

static void derive_secret(const uint8_t secret[32], const char *label, const uint8_t hash[32], uint8_t out[32]) {
    hkdf_expand_label(secret, label, hash, 32, out, 32);
}

static void set_keys(aead_t *a, uint8_t iv[12], const uint8_t secret[32]) {
    uint8_t key[32];
    int klen = T.suite == AEAD_AES128_GCM ? 16 : 32;
    hkdf_expand_label(secret, "key", 0, 0, key, klen);
    hkdf_expand_label(secret, "iv", 0, 0, iv, 12);
    aead_init(a, T.suite, key);
}

static const char *alert_text(int d) {
    switch (d) {
    case 40: return "le serveur refuse les paramètres de chiffrement proposés";
    case 42: case 43: case 44: case 45: case 46: return "problème de certificat";
    case 47: return "paramètre invalide";
    case 50: return "message mal formé";
    case 51: return "erreur de déchiffrement";
    case 70: return "version du protocole refusée";
    case 71: return "sécurité insuffisante";
    case 80: return "erreur interne du serveur";
    case 112: return "nom de site non reconnu (SNI)";
    }
    return "erreur inconnue";
}

/* ---------------------------------------------------------------- lecture du certificat (nom du site) */
static void cert_subject(const uint8_t *c, int len) {
    /* cherche l'OID commonName (2.5.4.3) dans le premier certificat et garde la dernière occurrence (sujet) */
    tls_info.subject[0] = 0;
    for (int i = 0; i + 7 < len; i++)
        if (c[i] == 0x06 && c[i + 1] == 3 && c[i + 2] == 0x55 && c[i + 3] == 4 && c[i + 4] == 3) {
            int l = c[i + 6];
            if (l > 90 || i + 7 + l > len) continue;
            memcpy(tls_info.subject, c + i + 7, l);
            tls_info.subject[l] = 0;
        }
}

/* ---------------------------------------------------------------- messages du serveur */
/* ServerHello : renvoie false si le message est tronqué ou incohérent.
 * « cle » reste nul si le serveur ne propose pas de clé X25519. */
static bool lire_server_hello(const uint8_t *m, int ml, int *suite, int *ver, const uint8_t **cle) {
    *ver = 0x0303; *cle = 0;
    int p = 2 + 32;                                      /* version, aléa */
    if (ml < p + 1) return false;
    p += 1 + m[p];                                       /* identifiant de session */
    if (ml < p + 5) return false;
    *suite = (m[p] << 8) | m[p + 1]; p += 3;
    int fin = p + 2 + ((m[p] << 8) | m[p + 1]); p += 2;
    if (fin > ml) return false;
    while (p + 4 <= fin) {
        int et = (m[p] << 8) | m[p + 1], elen = (m[p + 2] << 8) | m[p + 3];
        if (elen > fin - p - 4) return false;
        if (et == 0x2b && elen >= 2) *ver = (m[p + 4] << 8) | m[p + 5];
        if (et == 0x33 && elen >= 36 && m[p + 4] == 0 && m[p + 5] == 0x1d) *cle = m + p + 8;
        p += 4 + elen;
    }
    return true;
}

/* ---------------------------------------------------------------- certificats */
#define CHAINE_MAX 8
static uint8_t message_certs[65536];    /* copie : les certificats y pointent */
static cert_t chaine[CHAINE_MAX];
static int nchaine;

/* Message Certificate : contexte vide, puis une liste de (certificat, extensions). */
static bool lire_chaine(const uint8_t *m, int ml) {
    nchaine = 0;
    if (ml < 4 || ml > (int)sizeof message_certs || m[0] != 0) return false;
    memcpy(message_certs, m, ml);
    const uint8_t *c = message_certs;
    int total = (c[1] << 16) | (c[2] << 8) | c[3];
    if (total != ml - 4) return false;
    for (int p = 4; p < ml;) {
        if (ml - p < 3) return false;
        int cl = (c[p] << 16) | (c[p + 1] << 8) | c[p + 2];
        p += 3;
        if (cl < 1 || cl > ml - p) return false;
        if (nchaine < CHAINE_MAX) {
            if (x509_lire(c + p, cl, &chaine[nchaine])) {
                if (!nchaine) cert_subject(c + p, cl);
                nchaine++;
            } else if (!nchaine) return false;       /* le premier doit être lisible */
        }
        p += cl;
        if (ml - p < 2) return false;
        int el = (c[p] << 8) | c[p + 1];
        p += 2;
        if (el > ml - p) return false;
        p += el;
    }
    return nchaine > 0;
}

/* Message CertificateVerify : le serveur prouve qu'il détient la clé privée. */
static bool verifier_preuve(const uint8_t *m, int ml, const uint8_t empreinte[32]) {
    static const char contexte[] = "TLS 1.3, server CertificateVerify";
    uint8_t signe[64 + sizeof contexte + 32], h[64];
    if (ml < 4 || ((m[2] << 8) | m[3]) != ml - 4) return false;
    memset(signe, 0x20, 64);
    memcpy(signe + 64, contexte, sizeof contexte);             /* avec le zéro final */
    memcpy(signe + 64 + sizeof contexte, empreinte, 32);
    int algo = (m[0] << 8) | m[1];
    const cle_t *cle = &chaine[0].cle;
    const uint8_t *sig = m + 4;
    int siglen = ml - 4, n;
    if (algo == 0x0403 && cle->type == CLE_P256) {
        n = hacher(H_SHA256, signe, sizeof signe, h);
        return ecdsa_verifier(cle, h, n, sig, siglen);
    }
    if (algo == 0x0503 && cle->type == CLE_P384) {
        n = hacher(H_SHA384, signe, sizeof signe, h);
        return ecdsa_verifier(cle, h, n, sig, siglen);
    }
    if (algo >= 0x0804 && algo <= 0x0806 && cle->type == CLE_RSA) {
        int alg = H_SHA256 + (algo - 0x0804);
        hacher(alg, signe, sizeof signe, h);
        return rsa_pss(cle, alg, h, sig, siglen);
    }
    return false;
}

static uint64_t maintenant(void) {
    rtc_time_t t;
    rtc_read(&t);
    return t.year * 10000000000ull + t.month * 100000000ull + t.day * 1000000ull
         + t.hour * 10000u + t.min * 100u + t.sec;
}

/* ---------------------------------------------------------------- poignée de main */
#define FAIL(...) do { snprintf(err, errlen, __VA_ARGS__); return false; } while (0)

bool tls_handshake(const char *host, char *err, int errlen) {
    memset(&T, 0, sizeof T);
    memset(&tls_info, 0, sizeof tls_info);
    sha256_init(&T.transcript);

    uint8_t priv[32], pub[32], rnd[32], sid[32];
    random_bytes(priv, 32); random_bytes(rnd, 32); random_bytes(sid, 32);
    x25519_base(pub, priv);

    /* ----- ClientHello ----- */
    uint8_t ch[1024]; int n = 4;
    ch[n++] = 3; ch[n++] = 3;
    memcpy(ch + n, rnd, 32); n += 32;
    ch[n++] = 32; memcpy(ch + n, sid, 32); n += 32;
    ch[n++] = 0; ch[n++] = 4; ch[n++] = 0x13; ch[n++] = 0x01; ch[n++] = 0x13; ch[n++] = 0x03;
    ch[n++] = 1; ch[n++] = 0;
    int ext_at = n; n += 2;
    uint32_t dummy;
    int hl = strlen(host);
    if (!ip_parse(host, &dummy) && hl < 250) {             /* server_name (SNI) */
        ch[n++] = 0; ch[n++] = 0; ch[n++] = 0; ch[n++] = hl + 5;
        ch[n++] = 0; ch[n++] = hl + 3; ch[n++] = 0; ch[n++] = 0; ch[n++] = hl;
        memcpy(ch + n, host, hl); n += hl;
    }
    static const uint8_t groups[] = { 0x00, 0x0a, 0, 4, 0, 2, 0x00, 0x1d };
    memcpy(ch + n, groups, sizeof groups); n += sizeof groups;
    static const uint8_t sigalgs[] = { 0x00, 0x0d, 0, 18, 0, 16, 4,3, 8,4, 4,1, 5,3, 8,5, 5,1, 8,6, 6,1 };
    memcpy(ch + n, sigalgs, sizeof sigalgs); n += sizeof sigalgs;
    static const uint8_t versions[] = { 0x00, 0x2b, 0, 3, 2, 3, 4 };
    memcpy(ch + n, versions, sizeof versions); n += sizeof versions;
    static const uint8_t alpn[] = { 0x00, 0x10, 0, 11, 0, 9, 8, 'h','t','t','p','/','1','.','1' };
    memcpy(ch + n, alpn, sizeof alpn); n += sizeof alpn;
    static const uint8_t pskm[] = { 0x00, 0x2d, 0, 2, 1, 1 };
    memcpy(ch + n, pskm, sizeof pskm); n += sizeof pskm;
    ch[n++] = 0x00; ch[n++] = 0x33; ch[n++] = 0; ch[n++] = 38; ch[n++] = 0; ch[n++] = 36;
    ch[n++] = 0x00; ch[n++] = 0x1d; ch[n++] = 0; ch[n++] = 32;
    memcpy(ch + n, pub, 32); n += 32;
    int ext_len = n - ext_at - 2;
    ch[ext_at] = ext_len >> 8; ch[ext_at + 1] = ext_len;
    ch[0] = 1; ch[1] = (n - 4) >> 16; ch[2] = (n - 4) >> 8; ch[3] = n - 4;
    sha256_update(&T.transcript, ch, n);
    if (!send_record(22, ch, n)) FAIL("Connexion interrompue (envoi).");

    /* ----- lecture des messages de la poignée de main ----- */
    static uint8_t hs[65536]; int hs_len = 0;
    uint8_t hs_secret[32], c_hs[32], s_hs[32], shared[32];
    bool got_sh = false, preuve = false;
    nchaine = 0;
    for (;;) {
        uint8_t *d; int len;
        int type = read_record(&d, &len, 10000);
        if (type == 0) FAIL("Le serveur a fermé la connexion pendant l'établissement du chiffrement.");
        if (type < 0) FAIL("Échec de la connexion chiffrée (données invalides).");
        if (type == 20) continue;                             /* ChangeCipherSpec de compatibilité */
        if (type == 21) FAIL("Le serveur a refusé la connexion chiffrée : %s.", len >= 2 ? alert_text(d[1]) : "?");
        if (type != 22) FAIL("Réponse TLS inattendue (type %d).", type);
        if (hs_len + len > (int)sizeof hs) FAIL("Poignée de main trop grande.");
        memcpy(hs + hs_len, d, len); hs_len += len;

        int pos = 0;
        while (hs_len - pos >= 4) {
            int mt = hs[pos], ml = (hs[pos + 1] << 16) | (hs[pos + 2] << 8) | hs[pos + 3];
            if (hs_len - pos < 4 + ml) break;
            uint8_t *m = hs + pos + 4;

            if (!got_sh) {
                if (mt != 2) FAIL("Réponse inattendue du serveur.");
                static const uint8_t hrr[32] = { 0xCF,0x21,0xAD,0x74,0xE5,0x9A,0x61,0x11,0xBE,0x1D,0x8C,0x02,0x1E,0x65,0xB8,0x91,
                                                 0xC2,0xA2,0x11,0x16,0x7A,0xBB,0x8C,0x5E,0x07,0x9E,0x09,0xE2,0xC8,0xA8,0x33,0x9C };
                if (ml >= 34 && !memcmp(m + 2, hrr, 32)) FAIL("Le serveur demande un autre type d'échange de clés (pas encore pris en charge).");
                int suite, ver; const uint8_t *key;
                if (!lire_server_hello(m, ml, &suite, &ver, &key)) FAIL("Réponse du serveur mal formée.");
                if (ver != 0x0304) FAIL("Ce site utilise une ancienne version du chiffrement (TLS 1.2), pas encore prise en charge.");
                if (!key) FAIL("Échange de clés X25519 refusé par le serveur.");
                if (suite == 0x1301) { T.suite = AEAD_AES128_GCM; strcpy(tls_info.cipher, "TLS 1.3, AES-128-GCM"); }
                else if (suite == 0x1303) { T.suite = AEAD_CHACHA20_POLY1305; strcpy(tls_info.cipher, "TLS 1.3, ChaCha20-Poly1305"); }
                else FAIL("Suite de chiffrement inattendue (%x).", suite);
                sha256_update(&T.transcript, hs + pos, 4 + ml);
                got_sh = true;

                /* calendrier des clés (RFC 8446 §7.1) */
                x25519(shared, priv, key);
                uint8_t zero[32] = {0}, early[32], empty_hash[32], derived[32], h[32];
                hkdf_extract(0, 0, zero, 32, early);
                sha256("", 0, empty_hash);
                derive_secret(early, "derived", empty_hash, derived);
                hkdf_extract(derived, 32, shared, 32, hs_secret);
                transcript_hash(h);
                derive_secret(hs_secret, "c hs traffic", h, c_hs);
                derive_secret(hs_secret, "s hs traffic", h, s_hs);
                set_keys(&T.rx, T.rx_iv, s_hs); T.rx_enc = true; T.rx_seq = 0;
                set_keys(&T.tx, T.tx_iv, c_hs);
                pos += 4 + ml;
                continue;
            }

            if (mt == 11) {                                   /* Certificate */
                if (nchaine || !lire_chaine(m, ml)) FAIL("Certificat du serveur illisible.");
            }
            if (mt == 15) {                                   /* CertificateVerify */
                uint8_t h[32];
                transcript_hash(h);                           /* jusqu'au certificat inclus */
                if (!nchaine || preuve || !verifier_preuve(m, ml, h))
                    FAIL("Connexion refusée : le serveur ne prouve pas son identité.");
                const char *raison = x509_verifier(chaine, nchaine, host, maintenant());
                if (raison) FAIL("Connexion refusée : %s.", raison);
                preuve = true;
            }
            if (mt == 20) {                                   /* Finished du serveur */
                if (!preuve) FAIL("Connexion refusée : certificat absent ou non vérifié.");
                uint8_t fk[32], expect[32], h[32];
                hkdf_expand_label(s_hs, "finished", 0, 0, fk, 32);
                transcript_hash(h);
                hmac_sha256(fk, 32, h, 32, expect);
                if (ml != 32 || memcmp(expect, m, 32)) FAIL("Vérification de la poignée de main échouée.");
                sha256_update(&T.transcript, hs + pos, 4 + ml);

                uint8_t th[32], derived[32], master[32], c_ap[32], s_ap[32], empty_hash[32], zero[32] = {0};
                transcript_hash(th);
                sha256("", 0, empty_hash);
                derive_secret(hs_secret, "derived", empty_hash, derived);
                hkdf_extract(derived, 32, zero, 32, master);
                derive_secret(master, "c ap traffic", th, c_ap);
                derive_secret(master, "s ap traffic", th, s_ap);

                /* notre Finished */
                uint8_t cfk[32], fin[36];
                hkdf_expand_label(c_hs, "finished", 0, 0, cfk, 32);
                fin[0] = 20; fin[1] = 0; fin[2] = 0; fin[3] = 32;
                hmac_sha256(cfk, 32, th, 32, fin + 4);
                uint8_t ccs = 1;
                send_record(20, &ccs, 1);
                T.tx_enc = true; T.tx_seq = 0;
                if (!send_record(22, fin, 36)) FAIL("Connexion interrompue (Finished).");
                sha256_update(&T.transcript, fin, 36);

                set_keys(&T.tx, T.tx_iv, c_ap); T.tx_seq = 0;
                set_keys(&T.rx, T.rx_iv, s_ap); T.rx_seq = 0;
                tls_info.active = tls_info.cert_checked = true;
                kprintf("TLS : %s avec %s (%s)\n", tls_info.cipher, host, tls_info.subject);
                return true;
            }
            sha256_update(&T.transcript, hs + pos, 4 + ml);
            pos += 4 + ml;
        }
        memmove(hs, hs + pos, hs_len - pos);
        hs_len -= pos;
    }
}

bool tls_write(const void *data, int len) { return send_record(23, data, len); }

int tls_read_all(uint8_t **out, int max, int timeout_ms) {
    int cap = 65536, len = 0;
    uint8_t *buf = kmalloc(cap + 1);
    if (!buf) { *out = 0; return 0; }
    for (;;) {
        uint8_t *d; int n;
        int type = read_record(&d, &n, timeout_ms);
        if (type == 0) break;                               /* connexion fermée */
        if (type < 0) { if (len) break; kfree(buf); *out = 0; return 0; }
        if (type == 21) break;                              /* close_notify ou alerte */
        if (type != 23) continue;                           /* tickets de session, etc. */
        if (len + n > cap) {
            if (cap >= max) break;
            int nc = cap * 2; while (nc < len + n) nc *= 2;
            uint8_t *nb = kmalloc(nc + 1);
            if (!nb) break;                                 /* on garde ce qui est déjà reçu */
            memcpy(nb, buf, len); kfree(buf);
            buf = nb; cap = nc;
        }
        memcpy(buf + len, d, n);
        len += n;
    }
    buf[len] = 0;
    *out = buf;
    return len;
}
