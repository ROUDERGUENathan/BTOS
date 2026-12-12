/* BTOS — pile réseau écrite de zéro.
 * Pilotes : Realtek RTL8139 (ici) et Intel PRO/1000 (e1000.c).
 * Protocoles : Ethernet, ARP, IPv4, ICMP (ping), UDP, DHCP, DNS, TCP (client), HTTP/1.1. */
#include "net.h"
#include "inflate.h"
#include "tls.h"
#include "e1000.h"

net_info_t net;
const char *http_cookie, *http_ua;
void (*net_idle)(void);

static inline void outw(uint16_t p, uint16_t v) { __asm__ volatile("outw %0,%1" :: "a"(v), "Nd"(p)); }
static inline void outl(uint16_t p, uint32_t v) { __asm__ volatile("outl %0,%1" :: "a"(v), "Nd"(p)); }
static inline uint16_t inw(uint16_t p) { uint16_t v; __asm__ volatile("inw %1,%0" : "=a"(v) : "Nd"(p)); return v; }
static inline uint32_t inl(uint16_t p) { uint32_t v; __asm__ volatile("inl %1,%0" : "=a"(v) : "Nd"(p)); return v; }
static inline uint16_t htons(uint16_t v) { return (v >> 8) | (v << 8); }
static inline uint32_t htonl(uint32_t v) { return __builtin_bswap32(v); }
#define ntohs htons
#define ntohl htonl

/* ---------------------------------------------------------------- mesure fine du temps (TSC) */
static uint32_t tsc_per_ms = 1;
static uint64_t rdtsc(void) { uint32_t lo, hi; __asm__ volatile("rdtsc" : "=a"(lo), "=d"(hi)); return ((uint64_t)hi << 32) | lo; }
static uint32_t div64(uint64_t v, uint32_t d) {   /* quotient garanti < 2^32 */
    uint32_t hi = v >> 32, lo = (uint32_t)v, q;
    hi %= d;
    __asm__("divl %3" : "=a"(q), "=d"(hi) : "a"(lo), "rm"(d), "d"(hi));
    return q;
}
static uint32_t now_ms(void) { return div64(rdtsc(), tsc_per_ms); }

static void idle(void) { net_poll(); if (net_idle) net_idle(); else __asm__ volatile("sti; hlt"); }

/* ---------------------------------------------------------------- PCI */
static uint32_t pci_read(int bus, int dev, int fn, int off) {
    outl(0xCF8, 0x80000000u | (bus << 16) | (dev << 11) | (fn << 8) | (off & 0xFC));
    return inl(0xCFC);
}
static void pci_write(int bus, int dev, int fn, int off, uint32_t v) {
    outl(0xCF8, 0x80000000u | (bus << 16) | (dev << 11) | (fn << 8) | (off & 0xFC));
    outl(0xCFC, v);
}

/* ---------------------------------------------------------------- RTL8139 */
static uint16_t io;
static uint8_t *rxbuf;
static uint32_t rx_off;
static uint8_t *txbuf[4];
static int tx_cur;
#define RX_SIZE 8192

static bool rtl_init(void) {
    for (int bus = 0; bus < 8; bus++)
        for (int dev = 0; dev < 32; dev++) {
            uint32_t id = pci_read(bus, dev, 0, 0);
            if ((id & 0xFFFF) != 0x10EC || (id >> 16) != 0x8139) continue;
            io = pci_read(bus, dev, 0, 0x10) & ~3u;
            uint32_t cmd = pci_read(bus, dev, 0, 4);
            pci_write(bus, dev, 0, 4, cmd | 5);          /* E/S + bus master */
            goto found;
        }
    return false;
found:
    outb(io + 0x52, 0);                                  /* réveil */
    outb(io + 0x37, 0x10);                               /* réinitialisation */
    while (inb(io + 0x37) & 0x10) {}
    rxbuf = kcalloc(RX_SIZE + 16 + 1600);
    outl(io + 0x30, (uint32_t)rxbuf);
    for (int i = 0; i < 4; i++) txbuf[i] = kmalloc(1600);
    outw(io + 0x3C, 0);                                  /* pas d'interruption : on interroge la carte */
    outl(io + 0x44, 0xF | (1 << 7));                     /* accepte diffusion/multicast/notre MAC, WRAP */
    outb(io + 0x37, 0x0C);                               /* RX + TX */
    for (int i = 0; i < 6; i++) net.mac[i] = inb(io + i);
    net.card = "Realtek RTL8139";
    return true;
}

static bool intel;                     /* carte Intel plutôt que Realtek */

static void eth_send_raw(const uint8_t *frame, int len) {
    if (net.avion) return;
    if (intel) {
        uint8_t courte[60] = { 0 };    /* une trame Ethernet fait au moins 60 octets */
        if (len < 60) { memcpy(courte, frame, len); frame = courte; len = 60; }
        e1000_envoyer(frame, len);
        return;
    }
    if (!io) return;
    if (len < 60) len = 60;
    /* attend que le descripteur soit libre */
    for (int i = 0; i < 100000 && !(inl(io + 0x10 + tx_cur * 4) & (1 << 13)) && inl(io + 0x10 + tx_cur * 4); i++) {}
    memcpy(txbuf[tx_cur], frame, len);
    outl(io + 0x20 + tx_cur * 4, (uint32_t)txbuf[tx_cur]);
    outl(io + 0x10 + tx_cur * 4, len);
    tx_cur = (tx_cur + 1) % 4;
}

/* ---------------------------------------------------------------- Ethernet / ARP */
typedef struct { uint8_t dst[6], src[6]; uint16_t type; } __attribute__((packed)) eth_t;
typedef struct { uint16_t htype, ptype; uint8_t hlen, plen; uint16_t op; uint8_t sha[6]; uint32_t spa; uint8_t tha[6]; uint32_t tpa; } __attribute__((packed)) arp_t;
typedef struct { uint8_t vihl, tos; uint16_t len, id, frag; uint8_t ttl, proto; uint16_t csum; uint32_t src, dst; } __attribute__((packed)) ip_t;
typedef struct { uint16_t sport, dport, len, csum; } __attribute__((packed)) udp_t;
typedef struct { uint16_t sport, dport; uint32_t seq, ack; uint8_t off, flags; uint16_t win, csum, urg; } __attribute__((packed)) tcp_t;
typedef struct { uint8_t type, code; uint16_t csum, id, seq; } __attribute__((packed)) icmp_t;

static const uint8_t BCAST[6] = { 255, 255, 255, 255, 255, 255 };
static struct { uint32_t ip; uint8_t mac[6]; } arp_cache[16];
static int arp_n;

static void eth_send(const uint8_t *dst, uint16_t type, const void *payload, int len) {
    uint8_t f[1600];
    eth_t *e = (eth_t *)f;
    memcpy(e->dst, dst, 6); memcpy(e->src, net.mac, 6); e->type = htons(type);
    memcpy(f + sizeof *e, payload, len);
    eth_send_raw(f, sizeof *e + len);
}

static void arp_add(uint32_t ip, const uint8_t *mac) {
    for (int i = 0; i < arp_n; i++) if (arp_cache[i].ip == ip) { memcpy(arp_cache[i].mac, mac, 6); return; }
    int i = arp_n < 16 ? arp_n++ : 0;
    arp_cache[i].ip = ip; memcpy(arp_cache[i].mac, mac, 6);
}

static const uint8_t *arp_lookup(uint32_t ip) {
    for (int i = 0; i < arp_n; i++) if (arp_cache[i].ip == ip) return arp_cache[i].mac;
    return 0;
}

static void arp_request(uint32_t ip) {
    arp_t a = { htons(1), htons(0x0800), 6, 4, htons(1), {0}, net.ip, {0}, ip };
    memcpy(a.sha, net.mac, 6);
    eth_send(BCAST, 0x0806, &a, sizeof a);
}

static const uint8_t *arp_resolve(uint32_t ip) {
    for (int tries = 0; tries < 3; tries++) {
        const uint8_t *m = arp_lookup(ip);
        if (m) return m;
        arp_request(ip);
        uint32_t end = now_ms() + 700;
        while ((int32_t)(end - now_ms()) > 0) { idle(); if ((m = arp_lookup(ip))) return m; }
    }
    return 0;
}

static void arp_in(arp_t *a) {
    arp_add(a->spa, a->sha);
    if (ntohs(a->op) == 1 && net.configured && a->tpa == net.ip) {
        arp_t r = { htons(1), htons(0x0800), 6, 4, htons(2), {0}, net.ip, {0}, a->spa };
        memcpy(r.sha, net.mac, 6); memcpy(r.tha, a->sha, 6);
        eth_send(a->sha, 0x0806, &r, sizeof r);
    }
}

/* ---------------------------------------------------------------- IPv4 */
static uint16_t checksum(const void *data, int len, uint32_t sum) {
    const uint8_t *p = data;
    for (; len > 1; len -= 2, p += 2) sum += (p[0] << 8) | p[1];
    if (len) sum += p[0] << 8;
    while (sum >> 16) sum = (sum & 0xFFFF) + (sum >> 16);
    return htons(~sum & 0xFFFF);
}

static bool ip_send(uint32_t dst, uint8_t proto, const void *payload, int len) {
    uint8_t pkt[1600];
    ip_t *h = (ip_t *)pkt;
    static uint16_t id;
    *h = (ip_t){ 0x45, 0, htons(sizeof *h + len), htons(id++), 0, 64, proto, 0, net.ip, dst };
    h->csum = checksum(h, sizeof *h, 0);
    memcpy(pkt + sizeof *h, payload, len);
    const uint8_t *mac;
    if (dst == 0xFFFFFFFFu) mac = BCAST;
    else {
        uint32_t hop = (dst & net.mask) == (net.ip & net.mask) ? dst : net.gateway;
        mac = arp_resolve(hop);
        if (!mac) return false;
    }
    eth_send(mac, 0x0800, pkt, sizeof *h + len);
    return true;
}

/* ---------------------------------------------------------------- ICMP (ping) */
static volatile bool ping_got; static uint16_t ping_seq;

static void icmp_in(ip_t *ip, icmp_t *ic, int len) {
    if (len < (int)sizeof *ic) return;                   /* paquet tronqué */
    if (ic->type == 8) {                                 /* on répond aux pings */
        uint8_t buf[1500];
        if (len > (int)sizeof buf) return;               /* trop gros pour la réponse */
        memcpy(buf, ic, len);
        icmp_t *r = (icmp_t *)buf;
        r->type = 0; r->csum = 0; r->csum = checksum(buf, len, 0);
        ip_send(ip->src, 1, buf, len);
    } else if (ic->type == 0 && ntohs(ic->seq) == ping_seq) ping_got = true;
}

int net_ping(uint32_t dst, int timeout_ms) {
    if (!net.configured) return -1;
    uint8_t buf[sizeof(icmp_t) + 32];
    icmp_t *ic = (icmp_t *)buf;
    ping_seq++;
    *ic = (icmp_t){ 8, 0, 0, htons(0xB705), htons(ping_seq) };
    for (int i = 0; i < 32; i++) buf[sizeof *ic + i] = 'a' + i % 26;
    ic->csum = checksum(buf, sizeof buf, 0);
    ping_got = false;
    if (!arp_resolve((dst & net.mask) == (net.ip & net.mask) ? dst : net.gateway)) return -1;
    uint32_t t0 = now_ms();
    if (!ip_send(dst, 1, buf, sizeof buf)) return -1;
    while (!ping_got && (int32_t)(now_ms() - t0) < timeout_ms) idle();
    return ping_got ? (int)(now_ms() - t0) : -1;
}

/* ---------------------------------------------------------------- UDP */
static uint16_t udp_port; static uint8_t udp_buf[1500]; static volatile int udp_len;

static bool udp_send(uint32_t dst, uint16_t sport, uint16_t dport, const void *data, int len) {
    uint8_t buf[1500];
    udp_t *u = (udp_t *)buf;
    *u = (udp_t){ htons(sport), htons(dport), htons(sizeof *u + len), 0 };
    memcpy(buf + sizeof *u, data, len);
    return ip_send(dst, 17, buf, sizeof *u + len);
}

static void udp_in(udp_t *u, int len) {
    if (ntohs(u->dport) != udp_port || udp_len) return;
    int n = ntohs(u->len) - sizeof *u;
    if (n < 0 || n > len - (int)sizeof *u || n > (int)sizeof udp_buf) return;
    memcpy(udp_buf, u + 1, n);
    udp_len = n;
}

static int udp_wait(uint16_t port, int timeout_ms) {
    udp_port = port; udp_len = 0;
    uint32_t t0 = now_ms();
    while (!udp_len && (int32_t)(now_ms() - t0) < timeout_ms) idle();
    return udp_len;
}

/* ---------------------------------------------------------------- DHCP */
typedef struct {
    uint8_t op, htype, hlen, hops; uint32_t xid; uint16_t secs, flags;
    uint32_t ciaddr, yiaddr, siaddr, giaddr; uint8_t chaddr[16]; uint8_t sname[64], file[128];
    uint32_t magic; uint8_t opts[312];
} __attribute__((packed)) dhcp_t;

static int dhcp_build(dhcp_t *d, int type, uint32_t req_ip, uint32_t server) {
    memset(d, 0, sizeof *d);
    d->op = 1; d->htype = 1; d->hlen = 6; d->xid = htonl(0xB7050001); d->flags = htons(0x8000);
    memcpy(d->chaddr, net.mac, 6);
    d->magic = htonl(0x63825363);
    uint8_t *o = d->opts;
    *o++ = 53; *o++ = 1; *o++ = type;
    if (req_ip) { *o++ = 50; *o++ = 4; memcpy(o, &req_ip, 4); o += 4; }
    if (server) { *o++ = 54; *o++ = 4; memcpy(o, &server, 4); o += 4; }
    *o++ = 55; *o++ = 3; *o++ = 1; *o++ = 3; *o++ = 6;
    *o++ = 12; *o++ = 4; memcpy(o, "btos", 4); o += 4;
    *o++ = 255;
    return sizeof *d - sizeof d->opts + (o - d->opts);
}

/* Les réponses viennent du réseau : chaque taille lue est vérifiée. */
static int dhcp_parse(dhcp_t *d, int len, uint32_t *mask, uint32_t *router, uint32_t *dns, uint32_t *server) {
    int type = 0;
    uint8_t *o = d->opts, *end = (uint8_t *)d + len;
    while (o < end && *o != 255) {
        if (*o == 0) { o++; continue; }
        if (end - o < 2 || end - o - 2 < o[1]) break;     /* option tronquée */
        int t = o[0], l = o[1]; uint8_t *v = o + 2;
        if (t == 53 && l >= 1) type = v[0];
        if (l >= 4) {
            if (t == 1) memcpy(mask, v, 4);
            if (t == 3) memcpy(router, v, 4);
            if (t == 6) memcpy(dns, v, 4);
            if (t == 54) memcpy(server, v, 4);
        }
        o += 2 + l;
    }
    return type;
}

bool net_dhcp(void) {
    if (!net.up) return false;
    dhcp_t d; uint32_t mask = 0, router = 0, dns = 0, server = 0, offered = 0;
    for (int tries = 0; tries < 3 && !net.configured; tries++) {
        net.ip = 0;
        udp_send(0xFFFFFFFFu, 68, 67, &d, dhcp_build(&d, 1, 0, 0));
        if (!udp_wait(68, 2000)) continue;
        dhcp_t *r = (dhcp_t *)udp_buf;
        if (dhcp_parse(r, udp_len, &mask, &router, &dns, &server) != 2) continue;
        offered = r->yiaddr;
        udp_send(0xFFFFFFFFu, 68, 67, &d, dhcp_build(&d, 3, offered, server));
        if (!udp_wait(68, 2000)) continue;
        r = (dhcp_t *)udp_buf;
        if (dhcp_parse(r, udp_len, &mask, &router, &dns, &server) != 5) continue;
        net.ip = r->yiaddr; net.mask = mask; net.gateway = router; net.dns = dns ? dns : router;
        net.configured = true;
    }
    char a[16]; ip_str(net.ip, a);
    kprintf("DHCP : %s\n", net.configured ? a : "echec");
    return net.configured;
}

/* ---------------------------------------------------------------- DNS */
/* Cherche la première adresse IPv4 dans une réponse DNS de « len » octets. */
static bool dns_lire(const uint8_t *r, int len, uint16_t id, uint32_t *ip) {
    if (len < 12 || r[0] != (id >> 8) || r[1] != (id & 255)) return false;
    int an = (r[6] << 8) | r[7], off = 12;
    while (off < len && r[off]) off += r[off] + 1;        /* saute la question */
    off += 5;
    for (int i = 0; i < an && off < len; i++) {
        if ((r[off] & 0xC0) == 0xC0) off += 2;
        else { while (off < len && r[off]) off += r[off] + 1; off++; }
        if (off + 10 > len) break;
        int type = (r[off] << 8) | r[off + 1], rdl = (r[off + 8] << 8) | r[off + 9];
        off += 10;
        if (off + rdl > len) break;
        if (type == 1 && rdl == 4) { memcpy(ip, r + off, 4); return true; }
        off += rdl;
    }
    return false;
}

bool dns_resolve(const char *host, uint32_t *ip) {
    if (ip_parse(host, ip)) return true;
    if (!net.configured) return false;
    static struct { char name[64]; uint32_t ip; } cache[16]; static int nc;
    for (int i = 0; i < nc; i++) if (!stricmp(cache[i].name, host)) { *ip = cache[i].ip; return true; }
    uint8_t q[512]; int n = 0;
    uint16_t id = (uint16_t)now_ms();
    q[n++] = id >> 8; q[n++] = id; q[n++] = 1; q[n++] = 0;      /* récursion demandée */
    q[n++] = 0; q[n++] = 1; memset(q + n, 0, 6); n += 6;
    for (const char *p = host; *p;) {
        const char *dot = p; while (*dot && *dot != '.') dot++;
        int l = dot - p; if (l > 63 || n + l + 6 > 500) return false;
        q[n++] = l; memcpy(q + n, p, l); n += l;
        p = *dot ? dot + 1 : dot;
    }
    q[n++] = 0; q[n++] = 0; q[n++] = 1; q[n++] = 0; q[n++] = 1;  /* type A, classe IN */
    for (int tries = 0; tries < 3; tries++) {
        udp_send(net.dns, 5353 + tries, 53, q, n);
        int len = udp_wait(5353 + tries, 1500);
        if (len < 12) continue;
        if (!dns_lire(udp_buf, len, id, ip)) return false;
        if (nc < 16 && strlen(host) < sizeof cache[0].name) {   /* nom complet seulement */
            strcpy(cache[nc].name, host);
            cache[nc++].ip = *ip;
        }
        return true;
    }
    return false;
}

/* ---------------------------------------------------------------- TCP (client simple) */
enum { T_CLOSED, T_SYN_SENT, T_EST };
/* plusieurs connexions possibles : « tc » désigne la connexion courante (voir tcp_use) */
typedef struct {
    int state; uint32_t rip; uint16_t rport, lport;
    uint32_t snd_nxt, snd_una, rcv_nxt;
    bool fin, rst;
    uint8_t *buf; int len, cap, max, rd;
    int last_win;
} tcpc_t;
#define TCP_SLOTS 4
static tcpc_t conns[TCP_SLOTS];
static int cur;
#define tc (conns[cur])

static bool tcp_out(uint8_t flags, const void *data, int len, uint32_t seq);
int tcp_use(int slot) { int p = cur; if (slot >= 0 && slot < TCP_SLOTS) cur = slot; return p; }
int tcp_avail(void) { return tc.len - tc.rd; }
bool tcp_alive(void) { return tc.state == T_EST && !tc.rst; }
bool tcp_closed_by_peer(void) { return tc.fin || tc.rst || tc.state != T_EST; }
void tcp_set_max(int max) { tc.max = max; }
/* lecture non bloquante : copie n octets seulement s'ils sont tous disponibles */
bool tcp_take(uint8_t *dst, int n) {
    if (tc.len - tc.rd < n) return false;
    if (dst) memcpy(dst, tc.buf + tc.rd, n);
    tc.rd += n;
    if (tc.rd == tc.len) tc.rd = tc.len = 0;
    else if (tc.rd > (1 << 20) && tc.rd > tc.len / 2) {          /* compacte le tampon */
        memmove(tc.buf, tc.buf + tc.rd, tc.len - tc.rd);
        tc.len -= tc.rd; tc.rd = 0;
    }
    if (tc.last_win < 16384 && tc.max - (tc.len - tc.rd) >= 16384 && tc.state == T_EST)
        tcp_out(0x10, 0, 0, tc.snd_nxt);                          /* la fenêtre se rouvre : on prévient */
    return true;
}

static bool tcp_out(uint8_t flags, const void *data, int len, uint32_t seq) {
    uint8_t buf[1500];
    tcp_t *t = (tcp_t *)buf;
    int hl = sizeof *t + (flags & 0x02 ? 4 : 0);
    int freesp = tc.max - (tc.len - tc.rd);
    if (freesp > 65535) freesp = 65535;
    if (freesp < 0) freesp = 0;
    tc.last_win = freesp;
    *t = (tcp_t){ htons(tc.lport), htons(tc.rport), htonl(seq), htonl(tc.rcv_nxt), (hl / 4) << 4, flags, htons(freesp), 0, 0 };
    if (flags & 0x02) { buf[20] = 2; buf[21] = 4; buf[22] = 1460 >> 8; buf[23] = 1460 & 255; }   /* MSS */
    memcpy(buf + hl, data, len);
    uint8_t pseudo[12];
    memcpy(pseudo, &net.ip, 4); memcpy(pseudo + 4, &tc.rip, 4);
    pseudo[8] = 0; pseudo[9] = 6; pseudo[10] = (hl + len) >> 8; pseudo[11] = (hl + len) & 255;
    uint32_t sum = 0;
    for (int i = 0; i < 12; i += 2) sum += (pseudo[i] << 8) | pseudo[i + 1];
    t->csum = checksum(buf, hl + len, sum);
    return ip_send(tc.rip, 6, buf, hl + len);
}

static void tcp_in_one(ip_t *ip, tcp_t *t, int len);
static void tcp_in(ip_t *ip, tcp_t *t, int len) {
    for (int i = 0; i < TCP_SLOTS; i++) {
        tcpc_t *c = &conns[i];
        if (c->state == T_CLOSED || ip->src != c->rip || ntohs(t->sport) != c->rport || ntohs(t->dport) != c->lport) continue;
        int save = cur; cur = i;
        tcp_in_one(ip, t, len);
        cur = save;
        return;
    }
}
static void tcp_in_one(ip_t *ip, tcp_t *t, int len) {
    (void)ip;
    int hl = (t->off >> 4) * 4;
    uint8_t *data = (uint8_t *)t + hl;
    int dl = len - hl;
    uint32_t seq = ntohl(t->seq), ack = ntohl(t->ack);
    if (t->flags & 0x04) { tc.rst = true; tc.state = T_CLOSED; return; }
    if (tc.state == T_SYN_SENT) {
        if ((t->flags & 0x12) == 0x12 && ack == tc.snd_nxt + 1) {
            tc.rcv_nxt = seq + 1; tc.snd_nxt = tc.snd_una = ack; tc.state = T_EST;
            tcp_out(0x10, 0, 0, tc.snd_nxt);
        }
        return;
    }
    if (t->flags & 0x10) if ((int32_t)(ack - tc.snd_una) > 0) tc.snd_una = ack;
    if (dl > 0) {
        if (seq == tc.rcv_nxt && tc.len + dl > tc.max && tc.rd > 0) {      /* place libérable en tête */
            memmove(tc.buf, tc.buf + tc.rd, tc.len - tc.rd); tc.len -= tc.rd; tc.rd = 0;
        }
        if (seq == tc.rcv_nxt && tc.len + dl <= tc.max) {
            if (tc.len + dl > tc.cap && tc.cap < tc.max) {
                int nc = tc.cap * 2; while (nc < tc.len + dl) nc *= 2;
                if (nc > tc.max) nc = tc.max;
                uint8_t *nb = kmalloc(nc + 1);
                if (nb) {                                /* sinon on garde l'ancien tampon */
                    memcpy(nb, tc.buf, tc.len); kfree(tc.buf);
                    tc.buf = nb; tc.cap = nc;
                }
            }
            int n = tc.len + dl <= tc.cap ? dl : tc.cap - tc.len;
            memcpy(tc.buf + tc.len, data, n);
            tc.len += n;
            tc.rcv_nxt += dl;
        }
        tcp_out(0x10, 0, 0, tc.snd_nxt);
    }
    if ((t->flags & 0x01) && seq + dl == tc.rcv_nxt) {
        tc.rcv_nxt++; tc.fin = true;
        tcp_out(0x10, 0, 0, tc.snd_nxt);
    }
}

bool tcp_connect(uint32_t ip, uint16_t port) {
    if (!net.configured) return false;
    tcp_close();
    static uint16_t eph = 49152;
    tc.rip = ip; tc.rport = port; tc.lport = eph++; if (eph > 65000) eph = 49152;
    tc.snd_nxt = now_ms() * 2654435761u; tc.snd_una = tc.snd_nxt;
    tc.fin = tc.rst = false; tc.len = 0; tc.rd = 0;
    tc.cap = 65536; tc.max = 4 << 20; tc.buf = kmalloc(tc.cap + 1);
    tc.state = T_SYN_SENT;
    for (int tries = 0; tries < 3 && tc.state == T_SYN_SENT; tries++) {
        if (!tcp_out(0x02, 0, 0, tc.snd_nxt)) return false;
        uint32_t t0 = now_ms();
        while (tc.state == T_SYN_SENT && !tc.rst && (int32_t)(now_ms() - t0) < 1500) idle();
    }
    if (tc.state != T_EST) { tc.state = T_CLOSED; return false; }
    return true;
}

bool tcp_send(const void *data, int len) {
    const uint8_t *p = data;
    while (len > 0) {
        int n = len > 1400 ? 1400 : len;
        uint32_t seq = tc.snd_nxt;
        tc.snd_nxt += n;
        for (int tries = 0; tries < 4; tries++) {
            tcp_out(0x18, p, n, seq);
            uint32_t t0 = now_ms();
            while ((int32_t)(tc.snd_una - tc.snd_nxt) < 0 && tc.len == 0 && !tc.rst && (int32_t)(now_ms() - t0) < 1000) idle();
            if ((int32_t)(tc.snd_una - tc.snd_nxt) >= 0 || tc.len || tc.rst) break;
        }
        if (tc.rst) return false;
        p += n; len -= n;
    }
    return true;
}

/* lecture progressive (utilisée par TLS) : attend au moins 1 octet ; 0 = connexion fermée ou délai dépassé */
int tcp_read(uint8_t *dst, int max, int timeout_ms) {
    uint32_t t0 = now_ms();
    while (tc.len == tc.rd && !tc.fin && !tc.rst && tc.state == T_EST && (int32_t)(now_ms() - t0) < timeout_ms) idle();
    int n = tc.len - tc.rd;
    if (n > max) n = max;
    if (n <= 0) return 0;
    memcpy(dst, tc.buf + tc.rd, n);
    tc.rd += n;
    if (tc.rd == tc.len) tc.rd = tc.len = 0;
    return n;
}

bool tcp_read_exact(uint8_t *dst, int n, int timeout_ms) {
    while (n > 0) {
        int k = tcp_read(dst, n, timeout_ms);
        if (k <= 0) return false;
        dst += k; n -= k;
    }
    return true;
}

int tcp_recv_all(uint8_t **out, int max, int timeout_ms) {
    tc.max = max;
    uint32_t last = now_ms(); int seen = 0;
    while (!tc.fin && !tc.rst && tc.state == T_EST) {
        idle();
        if (tc.len != seen) { seen = tc.len; last = now_ms(); }
        if ((int32_t)(now_ms() - last) > timeout_ms) break;
        if (tc.len >= tc.max) break;
    }
    *out = tc.buf;
    tc.buf[tc.len] = 0;
    int n = tc.len;
    tc.buf = 0;                                          /* le tampon appartient maintenant à l'appelant */
    return n;
}

void tcp_close(void) {
    if (tc.state == T_EST) tcp_out(0x11, 0, 0, tc.snd_nxt);
    tc.state = T_CLOSED;
    if (tc.buf) { kfree(tc.buf); tc.buf = 0; }
}

/* ---------------------------------------------------------------- réception */
/* Traite une trame Ethernet reçue ; « taille » ne compte pas le CRC. */
static void trame_recue(uint8_t *f, int taille) {
    eth_t *e = (eth_t *)f;
    int plen = taille - (int)sizeof *e;
    uint16_t type = ntohs(e->type);
    if (type == 0x0806) arp_in((arp_t *)(e + 1));
    else if (type == 0x0800) {
        ip_t *ip = (ip_t *)(e + 1);
        int hl = (ip->vihl & 15) * 4, tl = ntohs(ip->len);
        if (tl > plen) tl = plen;
        if (net.configured || ip->proto == 17) {
            if (net.configured && ip->dst == net.ip) arp_add(ip->src, e->src);
            uint8_t *pl = (uint8_t *)ip + hl;
            if (ip->proto == 1) icmp_in(ip, (icmp_t *)pl, tl - hl);
            if (ip->proto == 17) udp_in((udp_t *)pl, tl - hl);
            if (ip->proto == 6) tcp_in(ip, (tcp_t *)pl, tl - hl);
        }
    }
}

void net_poll(void) {
    if (intel) {
        uint8_t *trame;
        int taille;
        for (int budget = 0; budget < 64 && (taille = e1000_recevoir(&trame)); budget++) {
            trame_recue(trame, taille);
            e1000_liberer();
        }
        return;
    }
    if (!io) return;
    for (int budget = 0; budget < 64 && !(inb(io + 0x37) & 1); budget++) {
        uint8_t *p = rxbuf + rx_off;
        uint16_t status = *(uint16_t *)p, len = *(uint16_t *)(p + 2);
        if (!(status & 1) || len < 14 || len > 1600) {     /* état incohérent : on réinitialise la réception */
            outb(io + 0x37, 0x04); outb(io + 0x37, 0x0C); rx_off = 0; outw(io + 0x38, 0xFFF0);
            break;
        }
        trame_recue(p + 4, len - 4);
        rx_off = (rx_off + len + 4 + 3) & ~3u;
        rx_off %= RX_SIZE;
        outw(io + 0x38, rx_off - 16);
    }
    outw(io + 0x3E, 0xFFFF);
}

/* ---------------------------------------------------------------- HTTP/1.1 */
static int find(const uint8_t *buf, int len, const char *pat) {
    int pl = strlen(pat);
    for (int i = 0; i + pl <= len; i++) if (!memcmp(buf + i, pat, pl)) return i;
    return -1;
}

static bool header(const char *hdrs, const char *name, char *out, int max) {
    int nl = strlen(name);
    for (const char *p = hdrs; *p; ) {
        if (!strnicmp(p, name, nl)) {
            p += nl;
            while (*p == ' ') p++;
            int i = 0;
            while (*p && *p != '\r' && *p != '\n' && i < max - 1) out[i++] = *p++;
            out[i] = 0;
            return true;
        }
        while (*p && *p != '\n') p++;
        if (*p) p++;
    }
    return false;
}

/* Décode le « chunked » sur place ; renvoie la taille obtenue. Une réponse
 * coupée ou mensongère donne ce qui a été reçu, sans sortir du tampon. */
static int dechunk(uint8_t *body, int blen) {
    uint8_t *src = body, *end = body + blen, *dst = body;
    while (src < end) {
        int sz = 0;
        while (src < end && *src != '\r') {
            int c = *src++, v = c >= '0' && c <= '9' ? c - '0' : (c | 32) >= 'a' && (c | 32) <= 'f' ? (c | 32) - 'a' + 10 : -1;
            if (v < 0) { while (src < end && *src != '\r') src++; break; }
            if (sz <= blen) sz = sz * 16 + v;              /* au-delà : inutile, et ça déborderait */
        }
        if (end - src < 2) break;                         /* plus de données après la taille */
        src += 2;
        if (sz <= 0) break;
        if (sz > end - src) {                             /* dernier morceau tronqué */
            memmove(dst, src, end - src);
            dst += end - src;
            break;
        }
        memmove(dst, src, sz);
        dst += sz;
        src += sz;
        if (end - src < 2) break;
        src += 2;
    }
    return dst - body;
}

static bool http_get_slot(const char *host, uint16_t port, const char *path, bool https, http_resp_t *r);
int http_wait_ms;                     /* silence toléré en HTTP (ms) ; 0 = 8 s par défaut */
bool http_get(const char *host, uint16_t port, const char *path, bool https, http_resp_t *r) {
    /* Une seule connexion et un seul état TLS pour les pages. L'interface reste
     * active pendant les attentes : une seconde requête écraserait la première. */
    static bool occupe;
    if (occupe) {
        memset(r, 0, sizeof *r);
        strcpy(r->error, "Une autre page est en cours de chargement : réessayez dans un instant.");
        return false;
    }
    occupe = true;
    int prev = tcp_use(0);                       /* le navigateur utilise toujours la connexion 0 */
    bool ok = http_get_slot(host, port, path, https, r);
    tcp_use(prev);
    occupe = false;
    return ok;
}
#define HTTP_PAGE_MAX (8 << 20)        /* taille maximale d'une page une fois décompressée */
static bool http_get_slot(const char *host, uint16_t port, const char *path, bool https, http_resp_t *r) {
    memset(r, 0, sizeof *r);
    uint32_t ip;
    if (net.avion) { strcpy(r->error, "Mode avion activé."); return false; }
    if (!net.configured) { strcpy(r->error, "Pas de connexion réseau."); return false; }
    if (!dns_resolve(host, &ip)) { snprintf(r->error, sizeof r->error, "Adresse introuvable : %s", host); return false; }
    if (!tcp_connect(ip, port)) { snprintf(r->error, sizeof r->error, "Le serveur %s ne répond pas.", host); return false; }
    if (https && !tls_handshake(host, r->error, sizeof r->error)) { tcp_close(); return false; }
    char req[1400], cookie[300] = "", hostport[280];
    /* l'en-tête Host porte le port s'il n'est pas celui par défaut (la passerelle s'en sert pour ses liens) */
    if (port != (https ? 443 : 80)) snprintf(hostport, sizeof hostport, "%s:%u", host, port);
    else snprintf(hostport, sizeof hostport, "%s", host);
    if (http_cookie && http_cookie[0]) snprintf(cookie, sizeof cookie, "Cookie: %s\r\n", http_cookie);
    int n = snprintf(req, sizeof req,
        "GET %s HTTP/1.1\r\nHost: %s\r\nUser-Agent: %s\r\n"
        "Accept: text/html,application/xhtml+xml,text/plain;q=0.9,*/*;q=0.8\r\n"
        "Accept-Encoding: gzip\r\nAccept-Language: fr-FR,fr;q=0.9,en;q=0.7\r\n%sConnection: close\r\n\r\n",
        path, hostport, http_ua && http_ua[0] ? http_ua : "Mozilla/5.0 (compatible; BTOS-Navigateur/0.5)", cookie);
    bool sent = https ? tls_write(req, n) : tcp_send(req, n);
    if (!sent) { strcpy(r->error, "Connexion interrompue."); tcp_close(); return false; }
    uint8_t *buf;
    int len = https ? tls_read_all(&buf, 4 << 20, 10000) : tcp_recv_all(&buf, 4 << 20, http_wait_ms ? http_wait_ms : 8000);
    tcp_close();
    if (!buf) { strcpy(r->error, "Connexion chiffrée interrompue."); return false; }
    int he = find(buf, len, "\r\n\r\n");
    if (len < 12 || he < 0 || memcmp(buf, "HTTP/", 5)) { kfree(buf); strcpy(r->error, "Réponse du serveur invalide."); return false; }
    buf[he + 2] = 0;
    const char *hdrs = (const char *)buf;
    r->status = (buf[9] - '0') * 100 + (buf[10] - '0') * 10 + (buf[11] - '0');
    header(hdrs, "Location:", r->location, sizeof r->location);
    header(hdrs, "Content-Type:", r->ctype, sizeof r->ctype);
    char te[32] = "";
    header(hdrs, "Transfer-Encoding:", te, sizeof te);
    uint8_t *body = buf + he + 4; int blen = len - he - 4;
    if (!stricmp(te, "chunked")) blen = dechunk(body, blen);
    char ce[32] = "";
    header(hdrs, "Content-Encoding:", ce, sizeof ce);
    uint8_t *clair = 0;
    if (blen > 0 && (!stricmp(ce, "gzip") || !stricmp(ce, "x-gzip"))) {        /* page compressée */
        int n2 = 0;
        clair = gzip_inflate(body, blen, &n2, HTTP_PAGE_MAX);   /* la limite arrête les « bombes » */
        if (!clair) { kfree(buf); strcpy(r->error, "Page compressée illisible ou trop grande."); return false; }
        body = clair; blen = n2;
    }
    r->body = kmalloc(blen + 1);
    if (!r->body) { if (clair) kfree(clair); kfree(buf); strcpy(r->error, "Page trop grande pour la mémoire."); return false; }
    memcpy(r->body, body, blen);
    if (clair) kfree(clair);
    r->body[blen] = 0;
    r->len = blen;
    kfree(buf);
    return true;
}

/* ---------------------------------------------------------------- utilitaires et démarrage */
void ip_str(uint32_t ip, char *out) {
    uint8_t *b = (uint8_t *)&ip;
    snprintf(out, 16, "%u.%u.%u.%u", b[0], b[1], b[2], b[3]);
}

bool ip_parse(const char *s, uint32_t *ip) {
    uint8_t b[4]; int i = 0;
    while (i < 4) {
        if (*s < '0' || *s > '9') return false;
        int v = 0; while (*s >= '0' && *s <= '9') v = v * 10 + *s++ - '0';
        if (v > 255) return false;
        b[i++] = v;
        if (i < 4) { if (*s != '.') return false; s++; }
    }
    if (*s && *s != ':' && *s != '/') return false;
    memcpy(ip, b, 4);
    return true;
}

void net_init(void) {
    /* calibre le compteur de cycles sur la minuterie (100 ms) */
    uint32_t t = ticks; while (ticks == t) __asm__ volatile("sti; hlt");
    uint64_t c0 = rdtsc(); t = ticks;
    while (ticks - t < 10) __asm__ volatile("sti; hlt");
    tsc_per_ms = div64(rdtsc() - c0, 100);
    if (!tsc_per_ms) tsc_per_ms = 1;

    net.up = rtl_init();
    if (!net.up && e1000_init(net.mac)) {
        intel = net.up = true;
        net.card = "Intel PRO/1000";
    }
    kprintf("Reseau : %s\n", net.up ? net.card : "aucune carte detectee");
    if (net.up) net_dhcp();
}
