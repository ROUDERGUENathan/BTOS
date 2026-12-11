/* BTOS — TLS 1.3 client (RFC 8446), écrit de zéro */
#pragma once
#include "kernel.h"

/* à appeler juste après tcp_connect(). En cas d'échec, `err` explique pourquoi. */
bool tls_handshake(const char *host, char *err, int errlen);
bool tls_write(const void *data, int len);
int  tls_read_all(uint8_t **out, int max, int timeout_ms);   /* *out = NULL en cas d'erreur */

typedef struct {
    bool active;
    char cipher[32];
    char subject[96];        /* nom du certificat présenté par le serveur */
    bool cert_checked;       /* certificat, nom du site et dates vérifiés */
} tls_info_t;
extern tls_info_t tls_info;
