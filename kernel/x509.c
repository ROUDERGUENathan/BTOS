/* BTOS — certificats X.509 écrits de zéro d'après la RFC 5280.
 * Tout vient du réseau : chaque longueur est vérifiée.
 * Pas encore fait : révocation (CRL, OCSP) et contraintes de noms (une chaîne
 * qui les marque « critiques » est refusée). */
#include "x509.h"
#include "net.h"
#include "racines.h"

const racine_t *x509_racines = racines_integrees;
int x509_nracines = sizeof racines_integrees / sizeof *racines_integrees;

/* ---------------------------------------------------------------- DER */
typedef struct { const uint8_t *p, *fin; } curseur_t;
typedef struct { uint8_t tag; const uint8_t *v; int len; const uint8_t *tout; int tout_len; } elem_t;

static bool suivant(curseur_t *c, elem_t *e) {
    const uint8_t *p = c->p;
    if (c->fin - p < 2) return false;
    e->tout = p;
    e->tag = *p++;
    int l = *p++;
    if (l & 0x80) {
        int n = l & 0x7F;
        if (n < 1 || n > 3 || c->fin - p < n) return false;
        for (l = 0; n; n--) l = (l << 8) | *p++;
    }
    if (l > c->fin - p) return false;
    e->v = p; e->len = l;
    e->tout_len = (p - e->tout) + l;
    c->p = p + l;
    return true;
}

static bool attendre(curseur_t *c, elem_t *e, uint8_t tag) { return suivant(c, e) && e->tag == tag; }
static curseur_t dedans(const elem_t *e) { return (curseur_t){ e->v, e->v + e->len }; }

#define OID(e, ...) ((e).len == sizeof (uint8_t[]){ __VA_ARGS__ } && \
                     !memcmp((e).v, (uint8_t[]){ __VA_ARGS__ }, (e).len))

/* UTCTime (AAMMJJhhmmssZ) ou GeneralizedTime (AAAAMMJJhhmmssZ) */
static bool lire_date(const elem_t *e, uint64_t *out) {
    int annee = e->tag == 0x17 ? 2 : e->tag == 0x18 ? 4 : 0;
    if (!annee || e->len != annee + 11 || e->v[e->len - 1] != 'Z') return false;
    uint64_t v = 0;
    for (int i = 0; i < e->len - 1; i++) {
        if (e->v[i] < '0' || e->v[i] > '9') return false;
        v = v * 10 + e->v[i] - '0';
    }
    if (annee == 2) v += (e->v[0] >= '5' ? 19000000000000ull : 20000000000000ull);
    *out = v;
    return true;
}

static bool lire_spki(const elem_t *spki, cle_t *k) {
    curseur_t c = dedans(spki);
    elem_t alg, bits, oid;
    memset(k, 0, sizeof *k);
    if (!attendre(&c, &alg, 0x30) || !attendre(&c, &bits, 0x03) || bits.len < 2 || bits.v[0]) return false;
    curseur_t a = dedans(&alg);
    if (!attendre(&a, &oid, 0x06)) return false;
    if (OID(oid, 0x2A,0x86,0x48,0x86,0xF7,0x0D,0x01,0x01,0x01)) {           /* rsaEncryption */
        curseur_t b = { bits.v + 1, bits.v + bits.len };
        elem_t seq, n, e;
        if (!attendre(&b, &seq, 0x30)) return false;
        curseur_t s = dedans(&seq);
        if (!attendre(&s, &n, 0x02) || !attendre(&s, &e, 0x02)) return false;
        while (n.len && !*n.v) { n.v++; n.len--; }
        while (e.len && !*e.v) { e.v++; e.len--; }
        k->type = CLE_RSA; k->n = n.v; k->nlen = n.len; k->e = e.v; k->elen = e.len;
    } else if (OID(oid, 0x2A,0x86,0x48,0xCE,0x3D,0x02,0x01)) {               /* ecPublicKey */
        elem_t courbe;
        if (!attendre(&a, &courbe, 0x06)) return false;
        if (OID(courbe, 0x2A,0x86,0x48,0xCE,0x3D,0x03,0x01,0x07)) k->type = CLE_P256;
        else if (OID(courbe, 0x2B,0x81,0x04,0x00,0x22)) k->type = CLE_P384;
        k->point = bits.v + 1; k->plen = bits.len - 1;
    }
    return true;                  /* un type inconnu reste à 0 : aucune signature ne passera */
}

static void lire_algorithme(const elem_t *alg, cert_t *c) {
    curseur_t a = dedans(alg);
    elem_t oid;
    c->sig_hash = 0;
    if (!attendre(&a, &oid, 0x06)) return;
    if (oid.len == 9 && !memcmp(oid.v, (uint8_t[]){ 0x2A,0x86,0x48,0x86,0xF7,0x0D,0x01,0x01 }, 8)) {
        c->sig_rsa = true;
        c->sig_hash = oid.v[8] == 0x0B ? H_SHA256 : oid.v[8] == 0x0C ? H_SHA384 : oid.v[8] == 0x0D ? H_SHA512 : 0;
    } else if (oid.len == 8 && !memcmp(oid.v, (uint8_t[]){ 0x2A,0x86,0x48,0xCE,0x3D,0x04,0x03 }, 7)) {
        c->sig_rsa = false;
        c->sig_hash = oid.v[7] == 2 ? H_SHA256 : oid.v[7] == 3 ? H_SHA384 : oid.v[7] == 4 ? H_SHA512 : 0;
    }
}

static bool lire_extensions(curseur_t liste, cert_t *c) {
    elem_t ext;
    while (liste.p < liste.fin) {
        if (!attendre(&liste, &ext, 0x30)) return false;
        curseur_t x = dedans(&ext);
        elem_t oid, val, critique = { 0 };
        if (!attendre(&x, &oid, 0x06) || !suivant(&x, &val)) return false;
        if (val.tag == 0x01) { critique = val; if (!suivant(&x, &val)) return false; }
        if (val.tag != 0x04) return false;
        curseur_t v = dedans(&val);
        elem_t e;
        if (OID(oid, 0x55,0x1D,0x13)) {                                   /* basicConstraints */
            if (!attendre(&v, &e, 0x30)) return false;
            curseur_t s = dedans(&e);
            elem_t f;
            if (suivant(&s, &f)) {
                if (f.tag == 0x01) {
                    c->ca = f.len == 1 && f.v[0];
                    if (!suivant(&s, &f)) continue;
                }
                if (f.tag == 0x02 && f.len == 1 && f.v[0] < 128) c->max_chemin = f.v[0];
            }
        } else if (OID(oid, 0x55,0x1D,0x0F)) {                            /* keyUsage */
            if (!attendre(&v, &e, 0x03) || e.len < 2) return false;
            c->peut_signer = e.v[1] & 0x04;                                /* keyCertSign */
        } else if (OID(oid, 0x55,0x1D,0x25)) {                            /* extKeyUsage */
            if (!attendre(&v, &e, 0x30)) return false;
            curseur_t s = dedans(&e);
            elem_t f;
            c->serveur = false;
            while (attendre(&s, &f, 0x06))
                if (OID(f, 0x2B,0x06,0x01,0x05,0x05,0x07,0x03,0x01) || OID(f, 0x55,0x1D,0x25,0x00)) c->serveur = true;
        } else if (OID(oid, 0x55,0x1D,0x11)) {                            /* subjectAltName */
            if (!attendre(&v, &e, 0x30)) return false;
            c->san = e.v; c->san_len = e.len;
        } else if (OID(oid, 0x55,0x1D,0x20)) {                            /* certificatePolicies */
        } else if (critique.len == 1 && critique.v[0]) {
            c->critique_inconnue = true;
        }
    }
    return true;
}

bool x509_lire(const uint8_t *der, int len, cert_t *c) {
    curseur_t tout = { der, der + len };
    elem_t cert, tbs, alg, sig, e, emetteur, validite, sujet, spki;
    memset(c, 0, sizeof *c);
    c->peut_signer = true;        /* absent = pas de restriction */
    c->serveur = true;
    c->max_chemin = -1;
    if (!attendre(&tout, &cert, 0x30)) return false;
    curseur_t x = dedans(&cert);
    if (!attendre(&x, &tbs, 0x30) || !attendre(&x, &alg, 0x30) || !attendre(&x, &sig, 0x03)) return false;
    if (sig.len < 2 || sig.v[0]) return false;
    c->tbs = tbs.tout; c->tbs_len = tbs.tout_len;
    c->sig = sig.v + 1; c->sig_len = sig.len - 1;
    lire_algorithme(&alg, c);

    curseur_t t = dedans(&tbs);
    if (!suivant(&t, &e)) return false;
    if (e.tag == 0xA0 && !suivant(&t, &e)) return false;       /* version */
    if (e.tag != 0x02) return false;                           /* numéro de série */
    if (!attendre(&t, &e, 0x30)) return false;                 /* algorithme (répété) */
    if (!attendre(&t, &emetteur, 0x30) || !attendre(&t, &validite, 0x30)) return false;
    if (!attendre(&t, &sujet, 0x30) || !attendre(&t, &spki, 0x30)) return false;
    c->emetteur = emetteur.tout; c->emetteur_len = emetteur.tout_len;
    c->sujet = sujet.tout; c->sujet_len = sujet.tout_len;
    curseur_t d = dedans(&validite);
    elem_t d1, d2;
    if (!suivant(&d, &d1) || !suivant(&d, &d2) || !lire_date(&d1, &c->debut) || !lire_date(&d2, &c->fin)) return false;
    if (!lire_spki(&spki, &c->cle)) return false;
    while (suivant(&t, &e))
        if (e.tag == 0xA3) {
            curseur_t w = dedans(&e);
            elem_t liste;
            if (!attendre(&w, &liste, 0x30) || !lire_extensions(dedans(&liste), c)) return false;
        }
    return true;
}

/* ---------------------------------------------------------------- vérification */
static bool signe_par(const cert_t *c, const cle_t *cle) {
    uint8_t h[64];
    if (!c->sig_hash) return false;
    int n = hacher(c->sig_hash, c->tbs, c->tbs_len, h);
    if (c->sig_rsa) return rsa_pkcs1(cle, c->sig_hash, h, c->sig, c->sig_len);
    return ecdsa_verifier(cle, h, n, c->sig, c->sig_len);
}

static char minuscule(char ch) { return ch >= 'A' && ch <= 'Z' ? ch + 32 : ch; }

static bool meme_nom(const uint8_t *a, const char *b, int n) {
    for (int i = 0; i < n; i++)
        if (minuscule(a[i]) != minuscule(b[i])) return false;
    return true;
}

/* « *.exemple.fr » couvre un seul niveau, et jamais « *.fr » */
static bool nom_couvre(const uint8_t *motif, int m, const char *hote, int h) {
    if (m > 2 && motif[0] == '*' && motif[1] == '.') {
        int points = 0;
        for (int i = 2; i < m; i++) points += motif[i] == '.';
        int p = 0;
        while (p < h && hote[p] != '.') p++;
        return points >= 1 && p > 0 && h - p == m - 1 && meme_nom(motif + 1, hote + p, m - 1);
    }
    return m == h && meme_nom(motif, hote, h);
}

static bool nom_valide(const cert_t *c, const char *hote) {
    uint32_t ip = 0;
    bool est_ip = ip_parse(hote, &ip);
    int h = strlen(hote);
    if (h && hote[h - 1] == '.') h--;
    curseur_t s = { c->san, c->san + c->san_len };
    elem_t e;
    while (c->san && suivant(&s, &e)) {
        if (est_ip && e.tag == 0x87 && e.len == 4 && !memcmp(e.v, &ip, 4)) return true;
        if (!est_ip && e.tag == 0x82 && nom_couvre(e.v, e.len, hote, h)) return true;
    }
    return false;
}

static bool egal(const uint8_t *a, int na, const uint8_t *b, int nb) { return na == nb && !memcmp(a, b, na); }

static bool ancree(const cert_t *c) {
    for (int i = 0; i < x509_nracines; i++) {
        const racine_t *r = &x509_racines[i];
        if (!egal(c->emetteur, c->emetteur_len, r->sujet, r->sujet_len)) continue;
        curseur_t s = { r->spki, r->spki + r->spki_len };
        elem_t e;
        cle_t cle;
        if (attendre(&s, &e, 0x30) && lire_spki(&e, &cle) && signe_par(c, &cle)) return true;
    }
    return false;
}

const char *x509_verifier(const cert_t *chaine, int n, const char *hote, uint64_t maintenant) {
    if (n < 1) return "le serveur n'a pas présenté de certificat";
    const cert_t *c = &chaine[0];
    if (maintenant < c->debut) return "le certificat n'est pas encore valable (vérifiez la date)";
    if (maintenant > c->fin) return "le certificat est expiré";
    if (!nom_valide(c, hote)) return "le certificat ne correspond pas à ce site";
    if (!c->serveur || c->critique_inconnue) return "ce certificat ne peut pas être utilisé pour un site";

    for (int niveau = 0; niveau < 8; niveau++) {
        if (ancree(c)) return 0;
        const cert_t *parent = 0;
        for (int i = 1; i < n && !parent; i++) {
            const cert_t *p = &chaine[i];
            if (!egal(p->sujet, p->sujet_len, c->emetteur, c->emetteur_len)) continue;
            if (!p->ca || !p->peut_signer || p->critique_inconnue) continue;
            if (p->max_chemin >= 0 && niveau > p->max_chemin) continue;
            if (maintenant < p->debut || maintenant > p->fin) continue;
            if (signe_par(c, &p->cle)) parent = p;
        }
        if (!parent) break;
        c = parent;
    }
    return "autorité de certification inconnue ou signature invalide";
}
