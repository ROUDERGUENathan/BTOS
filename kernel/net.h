/* BTOS — pile réseau écrite de zéro : Ethernet, ARP, IPv4, ICMP, UDP, DHCP, DNS, TCP, HTTP */
#pragma once
#include "kernel.h"

typedef struct {
    bool up;                 /* carte détectée */
    bool configured;         /* adresse obtenue par DHCP */
    bool avion;              /* mode avion : plus rien n'est envoyé */
    uint8_t mac[6];
    uint32_t ip, mask, gateway, dns;   /* ordre réseau (big-endian) */
    const char *card;
} net_info_t;
extern net_info_t net;

void net_init(void);
void net_poll(void);                         /* traite les paquets reçus (appelé par la boucle principale) */
bool net_dhcp(void);
void ip_str(uint32_t ip, char *out);
bool ip_parse(const char *s, uint32_t *ip);

int  net_ping(uint32_t ip, int timeout_ms);  /* renvoie la latence en ms, -1 si pas de réponse */
bool dns_resolve(const char *host, uint32_t *ip);

/* TCP client (une connexion à la fois) */
bool tcp_connect(uint32_t ip, uint16_t port);
bool tcp_send(const void *data, int len);
int  tcp_recv_all(uint8_t **out, int max, int timeout_ms);   /* lit jusqu'à la fermeture ; renvoie la taille */
int  tcp_read(uint8_t *dst, int max, int timeout_ms);
int  tcp_use(int slot);            /* choisit la connexion courante (0 = navigateur) ; renvoie l'ancienne */
int  tcp_avail(void);
bool tcp_alive(void);
bool tcp_closed_by_peer(void);
void tcp_set_max(int max);
bool tcp_take(uint8_t *dst, int n);  /* non bloquant */
bool tcp_read_exact(uint8_t *dst, int n, int timeout_ms);
void tcp_close(void);

/* HTTP */
typedef struct { int status; char location[512]; char ctype[64]; uint8_t *body; int len; char error[128]; } http_resp_t;
extern const char *http_cookie, *http_ua;   /* en-têtes facultatifs pour la prochaine requête */
extern int http_wait_ms;                    /* silence toléré en HTTP (ms) ; 0 = 8 s par défaut */
bool http_get(const char *host, uint16_t port, const char *path, bool https, http_resp_t *r);

/* attente « active » qui garde l'interface réactive pendant les opérations réseau */
extern void (*net_idle)(void);
