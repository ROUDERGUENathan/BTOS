/* BTOS — vérification de signatures (RSA, ECDSA P-256 et P-384) et SHA-384/512.
 * On ne manipule que des données publiques : pas de précaution « temps constant ». */
#pragma once
#include "kernel.h"

enum { H_SHA256 = 1, H_SHA384, H_SHA512 };
enum { CLE_RSA = 1, CLE_P256, CLE_P384 };

typedef struct {
    int type;
    const uint8_t *n, *e;        /* RSA : module et exposant, grand-boutistes */
    int nlen, elen;
    const uint8_t *point;        /* courbe : 04 || X || Y */
    int plen;
} cle_t;

/* Empreinte du message ; renvoie sa longueur (32, 48 ou 64). */
int hacher(int alg, const void *data, size_t len, uint8_t out[64]);

bool rsa_pkcs1(const cle_t *cle, int alg, const uint8_t *hash, const uint8_t *sig, int siglen);
bool rsa_pss(const cle_t *cle, int alg, const uint8_t *hash, const uint8_t *sig, int siglen);
/* Échange de clés sur P-256 (TLS 1.2) : multiplie « point » (04 || X || Y, ou NULL pour le générateur) par la
 * clé secrète k. Faux si le point n'est pas sur la courbe. La durée dépend de k : à réserver aux clés à usage
 * unique, comme ici. */
bool p256_multiplier(const uint8_t k[32], const uint8_t *point, uint8_t resultat[65]);

/* signature au format DER : SEQUENCE { r, s } */
bool ecdsa_verifier(const cle_t *cle, const uint8_t *hash, int hlen, const uint8_t *sig, int siglen);
