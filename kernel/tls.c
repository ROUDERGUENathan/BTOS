/* BTOS — client TLS 1.3 et 1.2 écrit de zéro, d'après les RFC 8446 et 5246.
 * Échange de clés X25519 (et P-256 en 1.2) ; chiffrement AES-128-GCM ou ChaCha20-Poly1305.
 * En 1.2, seules les suites ECDHE à chiffrement authentifié sont proposées (RFC 5288 et 7905), avec
 * « extended master secret » (RFC 7627).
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
    bool v12;                        /* enregistrements au format TLS 1.2 */
} T;

static uint8_t rec[16384 + 512];

/* ---------------------------------------------------------------- enregistrements */
static void make_nonce(const uint8_t iv[12], uint32_t seq, uint8_t out[12]) {
    memcpy(out, iv, 12);
    out[8] ^= seq >> 24; out[9] ^= seq >> 16; out[10] ^= seq >> 8; out[11] ^= seq;
}

/* TLS 1.2 : le numéro, le type et la longueur du texte clair sont authentifiés */
static void donnees_associees(uint32_t seq, uint8_t type, int n, uint8_t a[13]) {
    memset(a, 0, 4);
    a[4] = seq >> 24; a[5] = seq >> 16; a[6] = seq >> 8; a[7] = seq;
    a[8] = type; a[9] = 3; a[10] = 3; a[11] = n >> 8; a[12] = n;
}
/* AES-GCM : 4 octets fixes puis 8 envoyés en clair ; ChaCha20 : comme en 1.3 */
static void nonce12(const aead_t *a, const uint8_t iv[12], const uint8_t explicite[8], uint32_t seq, uint8_t out[12]) {
    if (a->alg == AEAD_AES128_GCM) { memcpy(out, iv, 4); memcpy(out + 4, explicite, 8); }
    else make_nonce(iv, seq, out);
}

static bool envoyer12(uint8_t type, const uint8_t *data, int n, uint8_t *out) {
    uint8_t nonce[12], a[13], explicite[8] = { 0 };
    int e = T.tx.alg == AEAD_AES128_GCM ? 8 : 0;
    explicite[4] = T.tx_seq >> 24; explicite[5] = T.tx_seq >> 16; explicite[6] = T.tx_seq >> 8; explicite[7] = T.tx_seq;
    nonce12(&T.tx, T.tx_iv, explicite, T.tx_seq, nonce);
    donnees_associees(T.tx_seq++, type, n, a);
    int clen = e + n + 16;
    out[0] = type; out[1] = 3; out[2] = 3; out[3] = clen >> 8; out[4] = clen;
    memcpy(out + 5, explicite, e);
    aead_seal(&T.tx, nonce, a, 13, data, n, out + 5 + e);
    return tcp_send(out, 5 + clen);
}

static bool send_record(uint8_t type, const uint8_t *data, int len) {
    static uint8_t out[16384 + 64];
    while (len > 0 || type == 20) {
        int n = len > 16000 ? 16000 : len;
        if (!T.tx_enc) {
            out[0] = type; out[1] = 3; out[2] = type == 22 && !T.v12 ? 1 : 3;        /* « 3,1 » : premier message seulement */ out[3] = n >> 8; out[4] = n;
            memcpy(out + 5, data, n);
            if (!tcp_send(out, 5 + n)) return false;
        } else if (T.v12) {
            if (!envoyer12(type, data, n, out)) return false;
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
    if (T.v12 && (h[1] != 3 || h[2] != 3)) return -1;
    if (!tcp_read_exact(rec, n, timeout_ms)) return -1;
    if (T.rx_enc && T.v12) {                         /* en 1.2 tout est chiffré après ChangeCipherSpec */
        uint8_t nonce[12], a[13];
        int e = T.rx.alg == AEAD_AES128_GCM ? 8 : 0;
        if (n < e + 16 || n - e - 16 > 16384) return -1;
        nonce12(&T.rx, T.rx_iv, rec, T.rx_seq, nonce);
        donnees_associees(T.rx_seq++, h[0], n - e - 16, a);
        if (!aead_open(&T.rx, nonce, a, 13, rec + e, n - e, rec)) return -1;
        *data = rec; *len = n - e - 16;
        return h[0];
    }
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
    if (ml < p + 3) return false;
    *suite = (m[p] << 8) | m[p + 1];
    if (m[p + 2] != 0) return false;                      /* jamais de compression */
    p += 3;
    if (ml == p) return true;
    if (ml < p + 2) return false;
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

/* Message Certificate. En 1.3 : contexte vide, puis (certificat, extensions) ; en 1.2 : les certificats seuls. */
static bool lire_certificats(const uint8_t *m, int ml, bool v13) {
    nchaine = 0;
    int debut = v13 ? 4 : 3;
    if (ml < debut || ml > (int)sizeof message_certs || (v13 && m[0] != 0)) return false;
    memcpy(message_certs, m, ml);
    const uint8_t *c = message_certs;
    int total = (c[debut - 3] << 16) | (c[debut - 2] << 8) | c[debut - 1];
    if (total != ml - debut) return false;
    for (int p = debut; p < ml;) {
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
        if (!v13) continue;
        if (ml - p < 2) return false;
        int el = (c[p] << 8) | c[p + 1];
        p += 2;
        if (el > ml - p) return false;
        p += el;
    }
    return nchaine > 0;
}
static bool lire_chaine(const uint8_t *m, int ml) { return lire_certificats(m, ml, true); }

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

static uint8_t hs[65536];               /* messages de poignée de main en cours de réception */
static int hs_len;

/* ================================================================ TLS 1.2 */
/* fonction pseudo-aléatoire de TLS 1.2 (RFC 5246 §5), avec SHA-256 */
static void prf(const uint8_t *secret, int slen, const char *etiquette, const uint8_t *graine, int glen, uint8_t *out, int n) {
    uint8_t s[32 + 128], a[32], b[32];
    int l = strlen(etiquette);
    memcpy(s + 32, etiquette, l);
    memcpy(s + 32 + l, graine, glen);
    hmac_sha256(secret, slen, s + 32, l + glen, a);
    while (n > 0) {
        memcpy(s, a, 32);
        hmac_sha256(secret, slen, s, 32 + l + glen, b);
        int k = n < 32 ? n : 32;
        memcpy(out, b, k); out += k; n -= k;
        hmac_sha256(secret, slen, a, 32, b);
        memcpy(a, b, 32);
    }
}

/* le ServerHello (déjà validé) contient-il cette extension ? */
static bool extension_presente(const uint8_t *m, int ml, int type) {
    int p = 34;
    if (ml < p + 1) return false;
    p += 1 + m[p] + 3;
    if (ml < p + 2) return false;
    int fin = p + 2 + ((m[p] << 8) | m[p + 1]); p += 2;
    if (fin > ml) return false;
    while (p + 4 <= fin) {
        if (((m[p] << 8) | m[p + 1]) == type) return true;
        p += 4 + ((m[p + 2] << 8) | m[p + 3]);
    }
    return false;
}

/* longueur de la clé publique d'une courbe gérée (X25519 ou P-256), 0 sinon */
static int longueur_cle(int courbe) { return courbe == 0x1d ? 32 : courbe == 0x17 ? 65 : 0; }

/* ServerKeyExchange : la clé du serveur (X25519 ou P-256), signée avec celle de son certificat */
static bool lire_cle_signee(const uint8_t *m, int ml, const uint8_t alea_client[32], const uint8_t alea_serveur[32],
                            bool ecdsa, int *courbe, uint8_t cle_serveur[65]) {
    if (ml < 4 || m[0] != 3 || m[1] != 0) return false;                       /* courbe nommée */
    int lc = longueur_cle(m[2]), tete = 4 + lc;
    if (!lc || m[3] != lc || ml < tete + 4) return false;
    int algo = (m[tete] << 8) | m[tete + 1], siglen = (m[tete + 2] << 8) | m[tete + 3];
    if (siglen != ml - tete - 4) return false;
    uint8_t signe[32 + 32 + 4 + 65], h[64];
    memcpy(signe, alea_client, 32);
    memcpy(signe + 32, alea_serveur, 32);
    memcpy(signe + 64, m, tete);
    int ns = 64 + tete;
    const cle_t *cle = &chaine[0].cle;
    const uint8_t *sig = m + tete + 4;
    bool ok = false;
    if (ecdsa) {                                        /* la suite annonce le type de clé : on l'impose */
        if ((cle->type == CLE_P256 || cle->type == CLE_P384) && (algo == 0x0403 || algo == 0x0503)) {
            int n = hacher(algo == 0x0403 ? H_SHA256 : H_SHA384, signe, ns, h);
            ok = ecdsa_verifier(cle, h, n, sig, siglen);
        }
    } else if (cle->type == CLE_RSA) {
        if (algo == 0x0401 || algo == 0x0501 || algo == 0x0601) {
            int alg = algo == 0x0401 ? H_SHA256 : algo == 0x0501 ? H_SHA384 : H_SHA512;
            hacher(alg, signe, ns, h);
            ok = rsa_pkcs1(cle, alg, h, sig, siglen);
        } else if (algo >= 0x0804 && algo <= 0x0806) {
            int alg = H_SHA256 + (algo - 0x0804);
            hacher(alg, signe, ns, h);
            ok = rsa_pss(cle, alg, h, sig, siglen);
        }
    }
    if (ok) { *courbe = m[2]; memcpy(cle_serveur, m + 4, lc); }
    return ok;
}

/* envoie un message de poignée de main et l'ajoute à l'empreinte */
static bool envoyer_message(const uint8_t *m, int n) {
    sha256_update(&T.transcript, m, n);
    return send_record(22, m, n);
}

/* suite de la poignée de main après un ServerHello 1.2 (déjà compté dans l'empreinte et retiré de « hs ») */
static bool poignee12(const char *host, int suite, bool ems, const uint8_t alea_client[32], const uint8_t alea_serveur[32],
                      const uint8_t priv[32], const uint8_t pub[32], char *err, int errlen) {
    bool ecdsa = suite == 0xC02B || suite == 0xCCA9, gcm = suite == 0xC02B || suite == 0xC02F;
    enum { ATTEND_CERTIFICAT, ATTEND_CLE, ATTEND_FIN_HELLO, ATTEND_CHIFFREMENT, ATTEND_FINISHED } etat = ATTEND_CERTIFICAT;
    uint8_t cle_serveur[65], maitre[48], attendu[12];
    int courbe = 0;
    bool certificat_demande = false;
    T.v12 = true;
    for (;;) {
        int pos = 0;
        while (hs_len - pos >= 4) {
            int mt = hs[pos], ml = (hs[pos + 1] << 16) | (hs[pos + 2] << 8) | hs[pos + 3];
            if (hs_len - pos < 4 + ml) break;
            const uint8_t *m = hs + pos + 4;
            if (etat == ATTEND_CERTIFICAT && mt == 11) {
                if (!lire_certificats(m, ml, false)) FAIL("Certificat du serveur illisible.");
                etat = ATTEND_CLE;
            } else if (etat == ATTEND_CLE && mt == 12) {
                if (ml >= 3 && m[0] == 3 && (m[1] || !longueur_cle(m[2]))) FAIL("Le serveur demande un autre type d'échange de clés (pas encore pris en charge).");
                if (!lire_cle_signee(m, ml, alea_client, alea_serveur, ecdsa, &courbe, cle_serveur))
                    FAIL("Connexion refusée : le serveur ne prouve pas son identité.");
                const char *raison = x509_verifier(chaine, nchaine, host, maintenant());
                if (raison) FAIL("Connexion refusée : %s.", raison);
                etat = ATTEND_FIN_HELLO;
            } else if (etat == ATTEND_FIN_HELLO && mt == 13 && !certificat_demande) {
                certificat_demande = true;              /* nous n'avons pas de certificat : liste vide */
            } else if (etat == ATTEND_FIN_HELLO && mt == 14 && ml == 0) {
                sha256_update(&T.transcript, hs + pos, 4);
                if (pos + 4 != hs_len) FAIL("Réponse TLS inattendue.");
                static const uint8_t vide[7] = { 11, 0, 0, 3, 0, 0, 0 };
                if (certificat_demande && !envoyer_message(vide, sizeof vide)) FAIL("Connexion interrompue (envoi).");
                uint8_t pm[32], graine[64], h[32], bloc[88], zero = 0;
                int lp = longueur_cle(courbe);
                uint8_t cke[5 + 65] = { 16, 0, 0, (uint8_t)(lp + 1), (uint8_t)lp };
                if (courbe == 0x17) {                            /* P-256 : une clé neuve pour cette courbe */
                    uint8_t k[32], secret[65];
                    random_bytes(k, 32);
                    if (!p256_multiplier(k, 0, cke + 5) || !p256_multiplier(k, cle_serveur, secret))
                        FAIL("Clé du serveur invalide.");
                    memcpy(pm, secret + 1, 32);                  /* le secret partagé est l'abscisse */
                } else {
                    memcpy(cke + 5, pub, 32);
                    x25519(pm, priv, cle_serveur);
                }
                for (int i = 0; i < 32; i++) zero |= pm[i];
                if (!zero) FAIL("Clé du serveur invalide.");      /* point d'ordre faible */
                if (!envoyer_message(cke, 5 + lp)) FAIL("Connexion interrompue (envoi).");
                if (ems) { transcript_hash(h); prf(pm, 32, "extended master secret", h, 32, maitre, 48); }
                else {
                    memcpy(graine, alea_client, 32); memcpy(graine + 32, alea_serveur, 32);
                    prf(pm, 32, "master secret", graine, 64, maitre, 48);
                }
                memcpy(graine, alea_serveur, 32); memcpy(graine + 32, alea_client, 32);
                int lc = gcm ? 16 : 32, li = gcm ? 4 : 12;
                prf(maitre, 48, "key expansion", graine, 64, bloc, 2 * (lc + li));
                aead_init(&T.tx, gcm ? AEAD_AES128_GCM : AEAD_CHACHA20_POLY1305, bloc);
                aead_init(&T.rx, gcm ? AEAD_AES128_GCM : AEAD_CHACHA20_POLY1305, bloc + lc);
                memcpy(T.tx_iv, bloc + 2 * lc, li);
                memcpy(T.rx_iv, bloc + 2 * lc + li, li);

                uint8_t ccs = 1, fin[16] = { 20, 0, 0, 12 };
                if (!send_record(20, &ccs, 1)) FAIL("Connexion interrompue (envoi).");
                T.tx_enc = true; T.tx_seq = 0;
                transcript_hash(h);
                prf(maitre, 48, "client finished", h, 32, fin + 4, 12);
                if (!envoyer_message(fin, sizeof fin)) FAIL("Connexion interrompue (Finished).");
                transcript_hash(h);
                prf(maitre, 48, "server finished", h, 32, attendu, 12);
                etat = ATTEND_CHIFFREMENT;
                pos = hs_len = 0;
                continue;
            } else if (etat == ATTEND_FINISHED && mt == 20) {
                uint8_t diff = ml != 12;
                for (int i = 0; !diff && i < 12; i++) diff |= m[i] ^ attendu[i];
                if (diff) FAIL("Vérification de la poignée de main échouée.");
                tls_info.active = tls_info.cert_checked = true;
                kprintf("TLS : %s avec %s (%s)\n", tls_info.cipher, host, tls_info.subject);
                return true;
            } else FAIL("Réponse TLS inattendue (message %d).", mt);
            sha256_update(&T.transcript, hs + pos, 4 + ml);
            pos += 4 + ml;
        }
        memmove(hs, hs + pos, hs_len - pos);
        hs_len -= pos;

        uint8_t *d; int len;
        int type = read_record(&d, &len, 10000);
        if (type == 0) FAIL("Le serveur a fermé la connexion pendant l'établissement du chiffrement.");
        if (type < 0) FAIL("Échec de la connexion chiffrée (données invalides).");
        if (type == 21) FAIL("Le serveur a refusé la connexion chiffrée : %s.", len >= 2 ? alert_text(d[1]) : "?");
        if (type == 20) {
            /* accepté seulement après notre Finished : plus tôt, les clés ne seraient pas établies */
            if (etat != ATTEND_CHIFFREMENT || hs_len || len != 1 || d[0] != 1) FAIL("Réponse TLS inattendue.");
            T.rx_enc = true; T.rx_seq = 0;
            etat = ATTEND_FINISHED;
            continue;
        }
        if (type != 22 || etat == ATTEND_CHIFFREMENT) FAIL("Réponse TLS inattendue (type %d).", type);
        if (hs_len + len > (int)sizeof hs) FAIL("Poignée de main trop grande.");
        memcpy(hs + hs_len, d, len); hs_len += len;
    }
}

/* ================================================================ début commun et TLS 1.3 */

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
    static const uint8_t suites[] = { 0x00,12, 0x13,0x01, 0x13,0x03, 0xC0,0x2B, 0xC0,0x2F, 0xCC,0xA9, 0xCC,0xA8 };
    memcpy(ch + n, suites, sizeof suites); n += sizeof suites;
    ch[n++] = 1; ch[n++] = 0;
    int ext_at = n; n += 2;
    uint32_t dummy;
    int hl = strlen(host);
    if (!ip_parse(host, &dummy) && hl < 250) {             /* server_name (SNI) */
        ch[n++] = 0; ch[n++] = 0; ch[n++] = 0; ch[n++] = hl + 5;
        ch[n++] = 0; ch[n++] = hl + 3; ch[n++] = 0; ch[n++] = 0; ch[n++] = hl;
        memcpy(ch + n, host, hl); n += hl;
    }
    /* X25519 pour l'échange de clés ; P-256 et P-384 sont annoncées pour les certificats ECDSA (RFC 8422) */
    static const uint8_t groups[] = { 0x00, 0x0a, 0, 8, 0, 6, 0x00,0x1d, 0x00,0x17, 0x00,0x18 };
    memcpy(ch + n, groups, sizeof groups); n += sizeof groups;
    static const uint8_t sigalgs[] = { 0x00, 0x0d, 0, 18, 0, 16, 4,3, 8,4, 4,1, 5,3, 8,5, 5,1, 8,6, 6,1 };
    memcpy(ch + n, sigalgs, sizeof sigalgs); n += sizeof sigalgs;
    /* formats de points, « extended master secret » et renégociation sûre : pour les serveurs TLS 1.2 */
    static const uint8_t pour12[] = { 0x00,0x0b, 0,2, 1,0,  0x00,0x17, 0,0,  0xff,0x01, 0,1, 0 };
    memcpy(ch + n, pour12, sizeof pour12); n += sizeof pour12;
    static const uint8_t versions[] = { 0x00, 0x2b, 0, 5, 4, 3, 4, 3, 3 };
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
    hs_len = 0;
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
                if (ver == 0x0303) {                              /* le serveur choisit TLS 1.2 */
                    if (ml < 35 || m[0] != 3 || m[1] != 3) FAIL("Ce site utilise une version trop ancienne du chiffrement.");
                    /* un serveur 1.3 honnête marque son aléa quand on le fait redescendre (RFC 8446 §4.1.3) */
                    if (!memcmp(m + 26, "DOWNGRD", 7) && m[33] <= 1) FAIL("Connexion refusée : version du chiffrement rétrogradée.");
                    if (m[34] == 32 && ml >= 67 && !memcmp(m + 35, sid, 32)) FAIL("Réponse du serveur mal formée.");
                    if (suite == 0xC02B || suite == 0xC02F) strcpy(tls_info.cipher, "TLS 1.2, AES-128-GCM");
                    else if (suite == 0xCCA9 || suite == 0xCCA8) strcpy(tls_info.cipher, "TLS 1.2, ChaCha20-Poly1305");
                    else FAIL("Suite de chiffrement inattendue (%x).", suite);
                    bool ems = extension_presente(m, ml, 0x0017);
                    uint8_t alea_serveur[32];
                    memcpy(alea_serveur, m + 2, 32);
                    sha256_update(&T.transcript, hs + pos, 4 + ml);
                    pos += 4 + ml;
                    memmove(hs, hs + pos, hs_len - pos);
                    hs_len -= pos;
                    return poignee12(host, suite, ems, rnd, alea_serveur, priv, pub, err, errlen);
                }
                if (ver != 0x0304) FAIL("Ce site utilise une version trop ancienne du chiffrement.");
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
