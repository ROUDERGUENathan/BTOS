/* BTOS — certificats X.509 (RFC 5280) : lecture et vérification de la chaîne. */
#pragma once
#include "pk.h"

typedef struct {
    const uint8_t *tbs, *sujet, *emetteur, *sig, *san;
    int tbs_len, sujet_len, emetteur_len, sig_len, san_len;
    cle_t cle;
    int sig_hash;               /* H_... ; 0 si l'algorithme n'est pas pris en charge */
    bool sig_rsa;
    uint64_t debut, fin;        /* AAAAMMJJhhmmss, en temps universel */
    bool ca, peut_signer, serveur, critique_inconnue;
    int max_chemin;             /* -1 : pas de limite */
} cert_t;

typedef struct { const uint8_t *sujet; int sujet_len; const uint8_t *spki; int spki_len; } racine_t;
/* autorités de confiance (kernel/racines.h) ; remplaçables pour les essais */
extern const racine_t *x509_racines;
extern int x509_nracines;

bool x509_lire(const uint8_t *der, int len, cert_t *c);
/* chaine[0] est le certificat du serveur. Renvoie 0 si tout est en ordre,
 * sinon la raison du refus. */
const char *x509_verifier(const cert_t *chaine, int n, const char *hote, uint64_t maintenant);
