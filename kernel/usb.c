/* BTOS — USB : contrôleur xHCI et clés USB (stockage de masse), écrits de zéro d'après les spécifications
 * publiques : « eXtensible Host Controller Interface 1.2 » (Intel), « USB 2.0 », « USB Mass Storage Class –
 * Bulk-Only Transport 1.0 » et les commandes SCSI (SBC). xHCI est le contrôleur USB de tous les PC depuis 2012
 * environ (y compris pour leurs prises USB 2).
 * Principe du xHCI : le système et le contrôleur échangent par des « anneaux » de TRB (blocs de 16 octets) en
 * mémoire : un anneau de commandes, un anneau d'événements (réponses), et un anneau par point d'accès
 * (« endpoint ») de chaque périphérique. Une « sonnette » (doorbell) prévient le contrôleur qu'il y a du travail.
 * Ici, pas d'interruption : on lit l'anneau d'événements en boucle. Pas de pagination : adresse = adresse physique.
 * Claviers et souris : protocole « boot » (le mode simple que les BIOS utilisent aussi), rapports de 8 octets lus sur
 * un point d'accès « interrupt », traduits en codes de touche PS/2 pour réutiliser la gestion du clavier (AZERTY…).
 * Hubs USB 2 et 1.1 (jusqu'à 5 en cascade) : ports alimentés et remis à zéro par requêtes de classe ; le contrôleur
 * reçoit le chemin (« route string ») et, pour un périphérique lent derrière un hub haut débit, le hub « traducteur ».
 * Limites : pas la partie SuperSpeed des hubs USB 3, une seule clé ouverte à la fois, secteurs de 512 octets,
 * pas de détection du débranchement. */
#include "disk.h"

static inline void outl_(uint16_t p, uint32_t v) { __asm__ volatile("outl %0,%1" :: "a"(v), "Nd"(p)); }
static inline uint32_t inl_(uint16_t p) { uint32_t v; __asm__ volatile("inl %1,%0" : "=a"(v) : "Nd"(p)); return v; }
static uint32_t pci_rd(int bus, int dev, int fn, int off) {
    outl_(0xCF8, 0x80000000u | (bus << 16) | (dev << 11) | (fn << 8) | (off & 0xFC));
    return inl_(0xCFC);
}
static void pci_wr(int bus, int dev, int fn, int off, uint32_t v) {
    outl_(0xCF8, 0x80000000u | (bus << 16) | (dev << 11) | (fn << 8) | (off & 0xFC));
    outl_(0xCFC, v);
}

static inline uint32_t r32(volatile uint8_t *b, int off) { return *(volatile uint32_t *)(b + off); }
static inline void w32(volatile uint8_t *b, int off, uint32_t v) { *(volatile uint32_t *)(b + off) = v; }
static inline void w64(volatile uint8_t *b, int off, uint64_t v) { w32(b, off, (uint32_t)v); w32(b, off + 4, (uint32_t)(v >> 32)); }
static inline uint32_t phys(const void *p) { return (uint32_t)(uintptr_t)p; }

static void *aligned(uint32_t size, uint32_t align) {
    uint8_t *p = kcalloc(size + align);
    return (void *)(((uintptr_t)p + align - 1) & ~(uintptr_t)(align - 1));
}


/* ---------------------------------------------------------------- anneaux */
enum { TRB_NORMAL = 1, TRB_SETUP = 2, TRB_DATA = 3, TRB_STATUS = 4, TRB_LINK = 6, TRB_ENABLE_SLOT = 9,
       TRB_ADDRESS = 11, TRB_CONFIG_EP = 12, TRB_EVAL_CTX = 13, TRB_RESET_EP = 14, TRB_SET_DEQ = 16,
       EV_TRANSFER = 32, EV_COMMAND = 33 };
enum { CC_SUCCESS = 1, CC_STALL = 6, CC_SHORT = 13 };
#define RING_N 256

typedef struct { volatile uint32_t *t; int idx, cycle; } ring_t;

static void ring_init(ring_t *r) {
    r->t = aligned(RING_N * 16, 4096);                /* 4 Ko : ne franchit jamais une limite de 64 Ko */
    r->idx = 0; r->cycle = 1;
    volatile uint32_t *l = r->t + (RING_N - 1) * 4;   /* dernier TRB : lien vers le début, bascule du cycle */
    l[0] = phys((void *)r->t); l[1] = 0; l[2] = 0; l[3] = TRB_LINK << 10 | 2;
}

static uint32_t ring_push(ring_t *r, uint32_t p0, uint32_t p1, uint32_t st, uint32_t ctl) {
    volatile uint32_t *e = r->t + r->idx * 4;
    e[0] = p0; e[1] = p1; e[2] = st;
    __sync_synchronize();
    e[3] = ctl | r->cycle;                            /* le bit de cycle en dernier : le TRB devient valide */
    uint32_t addr = phys((void *)e);
    if (++r->idx == RING_N - 1) {
        volatile uint32_t *l = r->t + (RING_N - 1) * 4;
        l[3] = TRB_LINK << 10 | 2 | r->cycle;
        r->idx = 0; r->cycle ^= 1;
    }
    return addr;
}

/* ---------------------------------------------------------------- contrôleur */
static struct {
    bool ok;
    volatile uint8_t *cap, *op, *rt;
    volatile uint32_t *db;
    int ctx, slots, ports;
    uint64_t *dcbaa;
    ring_t cmd;
    volatile uint32_t *evt; int evt_idx, evt_cycle;
} hc;

typedef struct {
    int proto;                             /* 1 : clavier, 2 : souris */
    int iface, dci, mps, interval;
    uint8_t ep;
    ring_t ring;
    uint8_t *rep, prev[8];                 /* rapport reçu, rapport précédent */
} hid_t;

/* position d'un périphérique dans l'arbre USB : port de la racine, chemin à travers les hubs (« route string »,
   4 bits par étage), et hub haut débit le plus proche pour les périphériques lents (« Transaction Translator ») */
typedef struct { int root, route, depth, tt_slot, tt_port; } pos_t;

typedef struct {
    int slot, port, speed;
    pos_t pos;
    hid_t hid[2]; int nhid;
    ring_t ep0, rin, rout;
    int dci_in, dci_out, mps_in, mps_out, iface;
    uint8_t ep_in, ep_out;
    uint8_t *ictx, *buf, *dma;             /* contexte d'entrée ; petit tampon ; tampon DMA de 64 Ko */
    uint32_t tag;
} usbdev_t;

static bool next_event(uint32_t ev[4], uint32_t ms) {
    uint32_t end = ticks + (ms ? ms / 10 + 2 : 0);
    for (;;) {
        volatile uint32_t *e = hc.evt + hc.evt_idx * 4;
        if ((e[3] & 1) == (uint32_t)hc.evt_cycle) {
            for (int i = 0; i < 4; i++) ev[i] = e[i];
            if (++hc.evt_idx == RING_N) { hc.evt_idx = 0; hc.evt_cycle ^= 1; }
            w64(hc.rt, 0x20 + 0x18, phys((void *)(hc.evt + hc.evt_idx * 4)) | 8);
            return true;
        }
        if (!ms || (int32_t)(end - ticks) <= 0) return false;
        __asm__ volatile("pause");
    }
}

static bool hid_event(uint32_t ev[4]);

/* attend l'événement d'un type donné (et, pour un transfert, du bon périphérique et point d'accès) */
static bool wait_event(int type, int slot, int dci, uint32_t ev[4], uint32_t ms) {
    uint32_t end = ticks + ms / 10 + 2;
    while ((int32_t)(end - ticks) > 0) {
        if (!next_event(ev, 50)) continue;
        int t = (ev[3] >> 10) & 0x3F;
        if (t == EV_TRANSFER && hid_event(ev)) continue;   /* rapport d'un clavier ou d'une souris */
        if (t != type) continue;                       /* changement d'état d'un port, etc. */
        if (type == EV_TRANSFER && ((int)(ev[3] >> 24) != slot || (int)((ev[3] >> 16) & 0x1F) != dci)) continue;
        return true;
    }
    return false;
}

static int command(uint32_t p0, uint32_t p1, uint32_t ctl, int *slot) {
    ring_push(&hc.cmd, p0, p1, 0, ctl);
    hc.db[0] = 0;
    uint32_t ev[4];
    if (!wait_event(EV_COMMAND, 0, 0, ev, 1000)) return -1;
    if (slot) *slot = ev[3] >> 24;
    return ev[2] >> 24;
}

static uint32_t *ctx_at(uint8_t *base, int i) { return (uint32_t *)(base + i * hc.ctx); }

/* ---------------------------------------------------------------- transferts */
static int control(usbdev_t *d, uint8_t rtype, uint8_t req, uint16_t val, uint16_t idx, uint16_t len) {
    bool in = rtype & 0x80;
    ring_push(&d->ep0, rtype | req << 8 | (uint32_t)val << 16, idx | (uint32_t)len << 16, 8,
              TRB_SETUP << 10 | 1 << 6 | (len ? (in ? 3 : 2) : 0) << 16);
    if (len) ring_push(&d->ep0, phys(d->buf), 0, len, TRB_DATA << 10 | (in ? 1 << 16 : 0));
    ring_push(&d->ep0, 0, 0, 0, TRB_STATUS << 10 | 1 << 5 | ((len && in) ? 0 : 1 << 16));
    hc.db[d->slot] = 1;
    uint32_t ev[4];
    if (!wait_event(EV_TRANSFER, d->slot, 1, ev, 2000)) return -1;
    int cc = ev[2] >> 24;
    if (cc == CC_SHORT) {                               /* l'événement du « status » suit */
        wait_event(EV_TRANSFER, d->slot, 1, ev, 500);
        return CC_SUCCESS;
    }
    return cc;
}

/* remet en route un point d'accès bloqué (« STALL ») */
static void reset_ep(usbdev_t *d, bool in) {
    ring_t *r = in ? &d->rin : &d->rout;
    int dci = in ? d->dci_in : d->dci_out;
    command(0, 0, TRB_RESET_EP << 10 | (uint32_t)dci << 16 | (uint32_t)d->slot << 24, 0);
    command(phys((void *)(r->t + r->idx * 4)) | r->cycle, 0, TRB_SET_DEQ << 10 | (uint32_t)dci << 16 | (uint32_t)d->slot << 24, 0);
    control(d, 0x02, 1, 0, in ? d->ep_in : d->ep_out, 0);  /* CLEAR_FEATURE(ENDPOINT_HALT) */
}

static int bulk(usbdev_t *d, bool in, void *buf, uint32_t len, uint32_t *done) {
    ring_t *r = in ? &d->rin : &d->rout;
    int dci = in ? d->dci_in : d->dci_out;
    ring_push(r, phys(buf), 0, len, TRB_NORMAL << 10 | 1 << 5 | 1 << 2);
    hc.db[d->slot] = dci;
    uint32_t ev[4];
    if (!wait_event(EV_TRANSFER, d->slot, dci, ev, 5000)) return -1;
    int cc = ev[2] >> 24;
    if (done) *done = len - (ev[2] & 0xFFFFFF);
    if (cc == CC_SHORT) cc = CC_SUCCESS;
    if (cc == CC_STALL) reset_ep(d, in);
    return cc;
}

/* ---------------------------------------------------------------- stockage de masse (Bulk-Only + SCSI) */
static bool scsi(usbdev_t *d, const uint8_t *cb, int cblen, void *data, uint32_t len, bool in) {
    uint8_t *w = d->buf;
    memset(w, 0, 31);
    uint32_t tag = ++d->tag;
    w[0] = 'U'; w[1] = 'S'; w[2] = 'B'; w[3] = 'C';                   /* CBW */
    memcpy(w + 4, &tag, 4); memcpy(w + 8, &len, 4);
    w[12] = in ? 0x80 : 0; w[13] = 0; w[14] = cblen;
    memcpy(w + 15, cb, cblen);
    if (bulk(d, false, w, 31, 0) != CC_SUCCESS) return false;
    uint32_t got = 0;
    if (len) {
        if (!in) memcpy(d->dma, data, len);
        int cc = bulk(d, in, d->dma, len, &got);
        if (cc != CC_SUCCESS && cc != CC_STALL) return false;
        if (in) memcpy(data, d->dma, got);
    }
    uint8_t *s = d->buf + 64;                                         /* CSW */
    int cc = bulk(d, true, s, 13, 0);
    if (cc == CC_STALL) cc = bulk(d, true, s, 13, 0);
    if (cc != CC_SUCCESS) return false;
    uint32_t sig, stag;
    memcpy(&sig, s, 4); memcpy(&stag, s + 4, 4);
    return sig == 0x53425355 && stag == tag && s[12] == 0 && (!len || got == len);
}

bool usb_rw(disk_t *dk, uint64_t lba, int count, void *buf, bool write) {
    usbdev_t *d = dk->port;
    if (!d || count < 1 || lba + count > dk->sectors) return false;
    uint8_t *p = buf;
    while (count > 0) {
        int n = count > 128 ? 128 : count;                             /* 64 Ko par commande */
        uint8_t cb[10] = { write ? 0x2A : 0x28, 0, lba >> 24, lba >> 16, lba >> 8, lba, 0, n >> 8, n, 0 };
        bool ok = false;
        for (int tries = 0; tries < 3 && !ok; tries++) ok = scsi(d, cb, 10, p, n * 512, !write);
        if (!ok) { kprintf("USB : erreur %s secteur %u\n", write ? "d'ecriture" : "de lecture", (uint32_t)lba); return false; }
        lba += n; count -= n; p += n * 512;
    }
    return true;
}

static bool storage_setup(usbdev_t *d, disk_t *out) {
    uint8_t cb[12], r[64];
    memset(cb, 0, 12); cb[0] = 0x12; cb[4] = 36;                       /* INQUIRY */
    if (!scsi(d, cb, 6, r, 36, true)) return false;
    memset(out, 0, sizeof *out);
    int n = 0;
    for (int i = 8; i < 32; i++) {
        char c = r[i] >= 32 && r[i] < 127 ? r[i] : ' ';
        if (c == ' ' && (!n || out->model[n - 1] == ' ')) continue;
        out->model[n++] = c;
    }
    while (n && out->model[n - 1] == ' ') n--;
    out->model[n] = 0;
    bool ready = false;
    for (int i = 0; i < 20 && !ready; i++) {                           /* TEST UNIT READY (+ REQUEST SENSE) */
        memset(cb, 0, 12);
        ready = scsi(d, cb, 6, 0, 0, false);
        if (!ready) { memset(cb, 0, 12); cb[0] = 0x03; cb[4] = 18; scsi(d, cb, 6, r, 18, true); sleep_ms(100); }
    }
    memset(cb, 0, 12); cb[0] = 0x25;                                   /* READ CAPACITY (10) */
    if (!scsi(d, cb, 10, r, 8, true)) return false;
    uint32_t last = (uint32_t)r[0] << 24 | r[1] << 16 | r[2] << 8 | r[3];
    uint32_t bs = (uint32_t)r[4] << 24 | r[5] << 16 | r[6] << 8 | r[7];
    if (bs != 512) { kprintf("USB : secteurs de %u octets non pris en charge\n", bs); return false; }
    out->kind = DISK_USB; out->port = d; out->sectors = (uint64_t)last + 1;
    return true;
}

/* ---------------------------------------------------------------- claviers et souris (HID) */
static usbdev_t *hids[8];
static int nhids;

/* code HID (page « clavier ») → code de touche PS/2 jeu 1 ; 0x100 = touche étendue (préfixe 0xE0) */
static const uint16_t hid2ps2[0x68] = {
    [0x04] = 0x1E, 0x30, 0x2E, 0x20, 0x12, 0x21, 0x22, 0x23, 0x17, 0x24, 0x25, 0x26, 0x32, 0x31,   /* a … n */
    0x18, 0x19, 0x10, 0x13, 0x1F, 0x14, 0x16, 0x2F, 0x11, 0x2D, 0x15, 0x2C,                        /* o … z */
    0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08, 0x09, 0x0A, 0x0B,                                    /* 1 … 0 */
    0x1C, 0x01, 0x0E, 0x0F, 0x39, 0x0C, 0x0D, 0x1A, 0x1B, 0x2B, 0x2B, 0x27, 0x28, 0x29, 0x33, 0x34, 0x35,
    0x3A, 0x3B, 0x3C, 0x3D, 0x3E, 0x3F, 0x40, 0x41, 0x42, 0x43, 0x44, 0x57, 0x58,                  /* Verr. Maj, F1 … F12 */
    [0x49] = 0x152, 0x147, 0x149, 0x153, 0x14F, 0x151, 0x14D, 0x14B, 0x150, 0x148,                 /* Inser … flèches */
    [0x54] = 0x135, 0x37, 0x4A, 0x4E, 0x11C, 0x4F, 0x50, 0x51, 0x4B, 0x4C, 0x4D, 0x47, 0x48, 0x49, 0x52, 0x53,
    [0x64] = 0x56,                                                                                 /* touche < > */
};
static const uint16_t mod2ps2[8] = { 0x1D, 0x2A, 0x38, 0x15B, 0x11D, 0x36, 0x138, 0x15C };

static void key(uint16_t code, bool down) {
    if (!code) return;
    if (code & 0x100) kbd_inject(0xE0);
    kbd_inject((code & 0x7F) | (down ? 0 : 0x80));
}

static struct { uint16_t code; uint32_t next; } rpt;         /* répétition d'une touche maintenue */

static void kbd_report(hid_t *h, const uint8_t *r) {
    for (int b = 0; b < 8; b++)                                   /* Ctrl, Maj, Alt, AltGr… */
        if ((r[0] ^ h->prev[0]) & (1 << b)) key(mod2ps2[b], r[0] & (1 << b));
    if (r[2] == 1) return;                                        /* trop de touches à la fois */
    for (int i = 2; i < 8; i++) {                                 /* touches relâchées */
        uint8_t k = h->prev[i];
        if (k < 4 || k >= 0x68) continue;
        bool still = false;
        for (int j = 2; j < 8; j++) if (r[j] == k) still = true;
        if (!still) { key(hid2ps2[k], false); if (rpt.code == hid2ps2[k]) rpt.code = 0; }
    }
    for (int i = 2; i < 8; i++) {                                 /* touches enfoncées */
        uint8_t k = r[i];
        if (k < 4 || k >= 0x68) continue;
        bool was = false;
        for (int j = 2; j < 8; j++) if (h->prev[j] == k) was = true;
        if (!was) {
            key(hid2ps2[k], true);
            if (k != 0x39) { rpt.code = hid2ps2[k]; rpt.next = ticks + 50; }   /* 500 ms avant de répéter */
        }
    }
    memcpy(h->prev, r, 8);
}

static void hid_queue(usbdev_t *d, hid_t *h) {
    ring_push(&h->ring, phys(h->rep), 0, h->mps, TRB_NORMAL << 10 | 1 << 5 | 1 << 2);
    hc.db[d->slot] = h->dci;
}

/* un événement de transfert concerne-t-il un clavier ou une souris ? Si oui, on le traite */
static bool hid_event(uint32_t ev[4]) {
    int slot = ev[3] >> 24, dci = (ev[3] >> 16) & 0x1F;
    for (int i = 0; i < nhids; i++) {
        usbdev_t *d = hids[i];
        if (d->slot != slot) continue;
        for (int k = 0; k < d->nhid; k++) {
            hid_t *h = &d->hid[k];
            if (h->dci != dci) continue;
            int cc = ev[2] >> 24, len = h->mps - (ev[2] & 0xFFFFFF);
            if (cc == CC_SUCCESS || cc == CC_SHORT) {
                uint8_t r[8] = { 0 };
                memcpy(r, h->rep, len < 8 ? (len > 0 ? len : 0) : 8);
                if (h->proto == 1 && len >= 3) kbd_report(h, r);
                else if (h->proto == 2 && len >= 3)
                    mouse_inject((int8_t)r[1], (int8_t)r[2], len >= 4 ? -(int8_t)r[3] : 0, r[0]);
            }
            hid_queue(d, h);
            return true;
        }
    }
    return false;
}

/* à chaque tour de la boucle principale : rapports reçus et répétition des touches */
void usb_poll(void) {
    if (!hc.ok || !nhids) return;
    uint32_t ev[4];
    for (int n = 0; n < 64 && next_event(ev, 0); n++)
        if (((ev[3] >> 10) & 0x3F) == EV_TRANSFER) hid_event(ev);
    if (rpt.code && (int32_t)(ticks - rpt.next) >= 0) { key(rpt.code, true); rpt.next = ticks + 4; }   /* 25 par seconde */
}

/* ---------------------------------------------------------------- énumération d'un périphérique */
/* intervalle xHCI (puissance de 2, en 125 µs) à partir de bInterval */
static int xinterval(int speed, int b) {
    if (speed >= 3) return b ? (b > 16 ? 15 : b - 1) : 0;          /* haut débit : déjà un exposant */
    int v = 3;                                                      /* en millisecondes : 8 × 125 µs */
    while (v < 10 && (1 << (v + 1)) <= b * 8) v++;
    return v;
}

static bool setup_hid(usbdev_t *d, uint16_t vid, uint16_t pid) {
    memset(d->ictx, 0, hc.ctx * 33);
    uint32_t *icc = ctx_at(d->ictx, 0), *slot = ctx_at(d->ictx, 1);
    int maxdci = 1;
    icc[1] = 1;
    for (int k = 0; k < d->nhid; k++) {
        hid_t *h = &d->hid[k];
        control(d, 0x21, 0x0B, 0, h->iface, 0);                     /* SET_PROTOCOL (boot) */
        control(d, 0x21, 0x0A, 0, h->iface, 0);                     /* SET_IDLE : rapport seulement si changement */
        h->dci = (h->ep & 0x0F) * 2 + 1;
        if (h->dci > maxdci) maxdci = h->dci;
        ring_init(&h->ring);
        h->rep = d->buf + 1024 + k * 128;
        icc[1] |= 1u << h->dci;
        uint32_t *e = ctx_at(d->ictx, 1 + h->dci);
        e[0] = (uint32_t)xinterval(d->speed, h->interval) << 16;
        e[1] = 3 << 1 | 7 << 3 | (uint32_t)h->mps << 16;            /* « interrupt » entrant */
        e[2] = phys((void *)h->ring.t) | 1;
        e[4] = (uint32_t)h->mps << 16 | 8;
    }
    slot[0] = (uint32_t)d->speed << 20 | (uint32_t)maxdci << 27;
    slot[1] = (uint32_t)d->port << 16;
    if (command(phys(d->ictx), 0, TRB_CONFIG_EP << 10 | (uint32_t)d->slot << 24, 0) != CC_SUCCESS) {
        kprintf("USB : configuration du clavier/souris refusee\n"); return false;
    }
    if (nhids < 8) hids[nhids++] = d;
    for (int k = 0; k < d->nhid; k++) hid_queue(d, &d->hid[k]);
    kprintf("USB : port %d%s : %s%s (%x:%x)\n", d->port, d->pos.depth ? " (derriere un hub)" : "", d->hid[0].proto == 1 ? "clavier" : "souris",
            d->nhid > 1 ? (d->hid[1].proto == 1 ? " + clavier" : " + souris") : "", vid, pid);
    return false;                                                    /* pas un disque */
}

static int setup_hub(usbdev_t *d, disk_t *out, int max);

/* prépare le périphérique branché en pos ; renvoie le nombre de disques ajoutés à out (clé, ou clés derrière un hub) */
static int setup_device(const pos_t *pos, int speed, disk_t *out, int max) {
    usbdev_t *d = kcalloc(sizeof *d);
    int port = pos->root;
    d->port = port; d->speed = speed; d->pos = *pos;
    d->buf = aligned(4096, 4096);
    d->dma = aligned(65536, 65536);                   /* un TRB ne doit pas franchir une limite de 64 Ko */
    if (command(0, 0, TRB_ENABLE_SLOT << 10, &d->slot) != CC_SUCCESS || d->slot < 1 || d->slot > hc.slots) return 0;
    uint8_t *octx = aligned(hc.ctx * 32, 64);
    hc.dcbaa[d->slot] = phys(octx);
    d->ictx = aligned(hc.ctx * 33, 64);
    ring_init(&d->ep0);
    int mps = speed >= 4 ? 512 : speed == 3 ? 64 : 8;
    uint32_t *icc = ctx_at(d->ictx, 0), *slot = ctx_at(d->ictx, 1), *ep0 = ctx_at(d->ictx, 2);
    icc[1] = 3;                                         /* ajoute : contexte du périphérique + point d'accès 0 */
    slot[0] = (uint32_t)pos->route | (uint32_t)speed << 20 | 1u << 27;
    slot[1] = (uint32_t)port << 16;
    slot[2] = (uint32_t)pos->tt_slot | (uint32_t)pos->tt_port << 8;
    ep0[1] = 3 << 1 | 4 << 3 | (uint32_t)mps << 16;     /* 3 essais, type « contrôle » */
    ep0[2] = phys((void *)d->ep0.t) | 1; ep0[3] = 0; ep0[4] = 8;
    if (command(phys(d->ictx), 0, TRB_ADDRESS << 10 | (uint32_t)d->slot << 24, 0) != CC_SUCCESS) {
        kprintf("USB : port %d (route %x), adresse refusee\n", port, pos->route); return 0;
    }
    if (speed == 1) {                                   /* pleine vitesse : la vraie taille des paquets du point 0 */
        if (control(d, 0x80, 6, 0x0100, 0, 8) != CC_SUCCESS) return 0;
        int real = d->buf[7];
        if (real != 8 && (real == 16 || real == 32 || real == 64)) {
            memset(d->ictx, 0, hc.ctx * 3);
            icc[1] = 2;
            ep0[1] = 3 << 1 | 4 << 3 | (uint32_t)real << 16;
            ep0[2] = phys((void *)(d->ep0.t + d->ep0.idx * 4)) | d->ep0.cycle; ep0[4] = 8;
            command(phys(d->ictx), 0, TRB_EVAL_CTX << 10 | (uint32_t)d->slot << 24, 0);
        }
    }
    if (control(d, 0x80, 6, 0x0100, 0, 18) != CC_SUCCESS) return 0;    /* descripteur du périphérique */
    uint16_t vid = d->buf[8] | d->buf[9] << 8, pid = d->buf[10] | d->buf[11] << 8;
    if (d->buf[4] == 9) {                                                    /* concentrateur (hub) */
        if (control(d, 0x80, 6, 0x0200, 0, 9) != CC_SUCCESS || control(d, 0x00, 9, d->buf[5], 0, 0) != CC_SUCCESS) return 0;
        return setup_hub(d, out, max);
    }
    if (control(d, 0x80, 6, 0x0200, 0, 9) != CC_SUCCESS) return 0;     /* configuration (en-tête) */
    int total = d->buf[2] | d->buf[3] << 8, cfg = d->buf[5];
    if (total > 1024) total = 1024;
    if (control(d, 0x80, 6, 0x0200, 0, total) != CC_SUCCESS) return 0;
    /* recherche d'une interface « stockage de masse, SCSI, Bulk-Only » et de ses deux points d'accès,
       ou d'interfaces « clavier » / « souris » (HID, sous-classe boot) avec leur point d'accès « interrupt » */
    bool found = false;
    int cur = 0;                                     /* 1 : stockage, 2 : HID */
    for (int i = 0; i + 1 < total && d->buf[i] >= 2; i += d->buf[i]) {
        uint8_t *x = d->buf + i;
        if (x[1] == 4) {
            cur = 0;
            if (x[3] != 0) continue;                 /* réglage alternatif */
            if (!found && x[5] == 8 && x[6] == 6 && x[7] == 0x50) { cur = 1; d->iface = x[2]; }
            else if (x[5] == 3 && x[6] == 1 && (x[7] == 1 || x[7] == 2) && d->nhid < 2) {
                cur = 2; d->hid[d->nhid].proto = x[7]; d->hid[d->nhid].iface = x[2];
            }
        } else if (x[1] == 5 && cur == 1 && (x[3] & 3) == 2) {
            int m = x[4] | (x[5] & 7) << 8;
            if (x[2] & 0x80) { d->ep_in = x[2]; d->mps_in = m; } else { d->ep_out = x[2]; d->mps_out = m; }
            if (d->ep_in && d->ep_out) found = true;
        } else if (x[1] == 5 && cur == 2 && (x[3] & 3) == 3 && (x[2] & 0x80)) {
            hid_t *h = &d->hid[d->nhid++];
            h->ep = x[2]; h->mps = x[4] | (x[5] & 7) << 8; h->interval = x[6];
            if (h->mps > 64) h->mps = 64;
            cur = 0;
        }
    }
    if (!found && !d->nhid) { kprintf("USB : port %d : peripherique %x:%x non pris en charge\n", port, vid, pid); return 0; }
    if (control(d, 0x00, 9, cfg, 0, 0) != CC_SUCCESS) return 0;          /* SET_CONFIGURATION */
    if (!found) return setup_hid(d, vid, pid);
    d->dci_in = (d->ep_in & 0x0F) * 2 + 1;
    d->dci_out = (d->ep_out & 0x0F) * 2;
    ring_init(&d->rin); ring_init(&d->rout);
    memset(d->ictx, 0, hc.ctx * 33);
    icc[1] = 1 | 1u << d->dci_in | 1u << d->dci_out;
    int maxdci = d->dci_in > d->dci_out ? d->dci_in : d->dci_out;
    slot[0] = (uint32_t)speed << 20 | (uint32_t)maxdci << 27;
    slot[1] = (uint32_t)port << 16;
    uint32_t *ei = ctx_at(d->ictx, 1 + d->dci_in), *eo = ctx_at(d->ictx, 1 + d->dci_out);
    ei[1] = 3 << 1 | 6 << 3 | (uint32_t)d->mps_in << 16;                       /* « bulk » entrant */
    ei[2] = phys((void *)d->rin.t) | 1; ei[4] = 1024;
    eo[1] = 3 << 1 | 2 << 3 | (uint32_t)d->mps_out << 16;                      /* « bulk » sortant */
    eo[2] = phys((void *)d->rout.t) | 1; eo[4] = 1024;
    if (command(phys(d->ictx), 0, TRB_CONFIG_EP << 10 | (uint32_t)d->slot << 24, 0) != CC_SUCCESS) {
        kprintf("USB : configuration des points d'acces refusee\n"); return 0;
    }
    if (!storage_setup(d, out)) { kprintf("USB : la cle ne repond pas aux commandes SCSI\n"); return 0; }
    kprintf("Disque : %s, %u Mo (cle USB, port %d%s)\n", out->model, (uint32_t)(out->sectors / 2048), port, pos->depth ? ", derriere un hub" : "");
    return 1;
}

/* ---------------------------------------------------------------- démarrage du contrôleur */
static bool hc_start(uint32_t bar) {
    hc.cap = (volatile uint8_t *)(uintptr_t)bar;
    hc.op = hc.cap + (r32(hc.cap, 0) & 0xFF);
    hc.rt = hc.cap + (r32(hc.cap, 0x18) & ~0x1Fu);
    hc.db = (volatile uint32_t *)(hc.cap + (r32(hc.cap, 0x14) & ~0x3u));
    uint32_t hcs1 = r32(hc.cap, 4), hcs2 = r32(hc.cap, 8), hcc1 = r32(hc.cap, 0x10);
    hc.slots = hcs1 & 0xFF; if (hc.slots > 16) hc.slots = 16;
    hc.ports = hcs1 >> 24;
    hc.ctx = (hcc1 & 4) ? 64 : 32;
    /* le BIOS rend la main au système (capacité étendue n° 1, « USB Legacy Support ») */
    for (uint32_t off = (hcc1 >> 16) << 2; off; ) {
        uint32_t v = r32(hc.cap, off);
        if ((v & 0xFF) == 1) {
            w32(hc.cap, off, v | 1u << 24);
            for (int i = 0; i < 100 && (r32(hc.cap, off) & 1u << 16); i++) sleep_ms(10);
            w32(hc.cap, off + 4, r32(hc.cap, off + 4) & 0xFFFF1FEEu);   /* coupe les SMI du BIOS */
        }
        uint32_t next = (v >> 8) & 0xFF;
        off = next ? off + next * 4 : 0;
    }
    /* arrêt puis remise à zéro */
    w32(hc.op, 0, r32(hc.op, 0) & ~1u);
    for (int i = 0; i < 50 && !(r32(hc.op, 4) & 1); i++) sleep_ms(2);
    w32(hc.op, 0, 2);
    for (int i = 0; i < 100 && ((r32(hc.op, 0) & 2) || (r32(hc.op, 4) & 1u << 11)); i++) sleep_ms(10);
    if ((r32(hc.op, 0) & 2) || (r32(hc.op, 4) & 1u << 11)) { kprintf("USB : le controleur ne redemarre pas\n"); return false; }
    w32(hc.op, 0x38, hc.slots);
    hc.dcbaa = aligned(256 * 8, 64);
    int nsp = ((hcs2 >> 27) & 0x1F) | ((hcs2 >> 21) & 0x1F) << 5;    /* pages de travail du contrôleur */
    if (nsp) {
        uint64_t *arr = aligned(nsp * 8, 64);
        for (int i = 0; i < nsp; i++) arr[i] = phys(aligned(4096, 4096));
        hc.dcbaa[0] = phys(arr);
    }
    w64(hc.op, 0x30, phys(hc.dcbaa));
    ring_init(&hc.cmd);
    w64(hc.op, 0x18, phys((void *)hc.cmd.t) | 1);
    hc.evt = aligned(RING_N * 16, 4096);
    hc.evt_idx = 0; hc.evt_cycle = 1;
    uint32_t *erst = aligned(16, 64);
    erst[0] = phys((void *)hc.evt); erst[1] = 0; erst[2] = RING_N; erst[3] = 0;
    w32(hc.rt, 0x20 + 0x08, 1);
    w64(hc.rt, 0x20 + 0x18, phys((void *)hc.evt));
    w64(hc.rt, 0x20 + 0x10, phys(erst));
    w32(hc.op, 0, 1);                                                    /* en marche */
    for (int i = 0; i < 50 && (r32(hc.op, 4) & 1); i++) sleep_ms(2);
    if (r32(hc.op, 4) & 1) return false;
    for (int p = 0; p < hc.ports; p++) {                                 /* alimente les ports */
        int o = 0x400 + p * 0x10;
        uint32_t sc = r32(hc.op, o);
        if (!(sc & 1u << 9)) w32(hc.op, o, (sc & ~0x00FE0002u) | 1u << 9);
    }
    sleep_ms(200);
    return true;
}

static bool started;
static uint32_t done_ports;                       /* ports déjà examinés */

/* ---------------------------------------------------------------- concentrateurs (hubs) USB 2 et 1.1 */
typedef struct { usbdev_t *d; int nports; uint32_t done; } hub_t;
static hub_t hubs[8];
static int nhubs;

static int hub_scan(hub_t *h, disk_t *out, int max) {
    usbdev_t *d = h->d;
    int n = 0;
    for (int p = 1; p <= h->nports && p < 32 && n < max; p++) {
        if (h->done & 1u << p) continue;
        if (control(d, 0xA3, 0, 0, p, 4) != CC_SUCCESS) continue;          /* GET_STATUS du port */
        uint16_t st = d->buf[0] | d->buf[1] << 8;
        if (!(st & 1)) continue;                                         /* rien de branché */
        h->done |= 1u << p;
        control(d, 0x23, 1, 16, p, 0);                                   /* efface C_PORT_CONNECTION */
        sleep_ms(100);                                                   /* stabilisation du branchement */
        control(d, 0x23, 3, 4, p, 0);                                    /* SET_FEATURE(PORT_RESET) */
        uint16_t ch = 0;
        for (int i = 0; i < 50; i++) {
            sleep_ms(10);
            if (control(d, 0xA3, 0, 0, p, 4) != CC_SUCCESS) break;
            st = d->buf[0] | d->buf[1] << 8; ch = d->buf[2] | d->buf[3] << 8;
            if (ch & 0x10) break;                                        /* C_PORT_RESET : remise à zéro finie */
        }
        control(d, 0x23, 1, 20, p, 0);                                   /* efface C_PORT_RESET */
        sleep_ms(20);
        if (!(st & 2)) { kprintf("USB : hub (port %d), prise %d non activee\n", d->port, p); continue; }
        int speed = (st & 0x200) ? 2 : (st & 0x400) ? 3 : 1;             /* lente, haute, pleine vitesse */
        pos_t c = d->pos;
        if (c.depth >= 5) { kprintf("USB : trop de hubs en cascade\n"); continue; }
        c.route |= (p > 15 ? 15 : p) << (4 * c.depth);
        c.depth++;
        if (d->speed == 3 && speed < 3) { c.tt_slot = d->slot; c.tt_port = p; }   /* traduction par ce hub */
        n += setup_device(&c, speed, out + n, max - n);
    }
    return n;
}

static int setup_hub(usbdev_t *d, disk_t *out, int max) {
    if (d->speed >= 4) { kprintf("USB : hub USB 3 (partie SuperSpeed non prise en charge)\n"); return 0; }
    if (control(d, 0xA0, 6, 0x2900, 0, 9) != CC_SUCCESS) { kprintf("USB : hub sans descripteur\n"); return 0; }
    int nports = d->buf[2], chars = d->buf[3] | d->buf[4] << 8, pwr = d->buf[5] * 2;
    if (nhubs >= 8 || nports < 1) return 0;
    memset(d->ictx, 0, hc.ctx * 3);                                      /* le contrôleur doit savoir que c'est un hub */
    uint32_t *icc = ctx_at(d->ictx, 0), *slot = ctx_at(d->ictx, 1);
    icc[1] = 1;
    slot[0] = (uint32_t)d->pos.route | (uint32_t)d->speed << 20 | 1u << 26 | 1u << 27;
    slot[1] = (uint32_t)d->port << 16 | (uint32_t)nports << 24;
    slot[2] = (uint32_t)d->pos.tt_slot | (uint32_t)d->pos.tt_port << 8 | (uint32_t)((chars >> 5) & 3) << 16;
    if (command(phys(d->ictx), 0, TRB_CONFIG_EP << 10 | (uint32_t)d->slot << 24, 0) != CC_SUCCESS)
        kprintf("USB : le controleur refuse le hub\n");
    kprintf("USB : hub de %d prises (port %d, %s)\n", nports, d->port, d->speed == 3 ? "USB 2" : "USB 1.1");
    for (int p = 1; p <= nports; p++) control(d, 0x23, 3, 8, p, 0);     /* SET_FEATURE(PORT_POWER) */
    sleep_ms(pwr + 100);
    hub_t *h = &hubs[nhubs++];
    h->d = d; h->nports = nports; h->done = 0;
    return hub_scan(h, out, max);
}

static int scan_ports(disk_t *out, int max) {
    int n = 0;
    for (int p = 0; p < hc.ports && p < 32 && n < max; p++) {
        int o = 0x400 + p * 0x10;
        uint32_t sc = r32(hc.op, o);
        if (!(sc & 1) || (done_ports & 1u << p)) continue;          /* rien de branché, ou déjà fait */
        done_ports |= 1u << p;
        if (!(sc & 2)) {                                             /* port USB 2 : remise à zéro */
            w32(hc.op, o, (sc & ~0x00FE0002u) | 1u << 4);
            for (int i = 0; i < 50 && !(r32(hc.op, o) & 1u << 21); i++) sleep_ms(10);
            sleep_ms(20);
        }
        sc = r32(hc.op, o);
        w32(hc.op, o, (sc & ~0x00FE0002u) | (sc & 0x00FE0000u));   /* efface les indicateurs de changement */
        if (!(sc & 2)) { kprintf("USB : port %d non active\n", p + 1); continue; }
        pos_t pos = { p + 1, 0, 0, 0, 0 };
        n += setup_device(&pos, (sc >> 10) & 0xF, out + n, max - n);
    }
    for (int i = 0; i < nhubs && n < max; i++) n += hub_scan(&hubs[i], out + n, max - n);   /* nouveaux branchements */
    return n;
}

/* démarre l'USB (une seule fois) et ajoute les clés trouvées à out ; renvoie leur nombre */
int usb_init(disk_t *out, int max) {
    if (started) return 0;
    started = true;
    for (int bus = 0; bus < 256 && !hc.ok; bus++)
        for (int dev = 0; dev < 32 && !hc.ok; dev++)
            for (int fn = 0; fn < 8 && !hc.ok; fn++) {
                uint32_t idr = pci_rd(bus, dev, fn, 0);
                if ((idr & 0xFFFF) == 0xFFFF) { if (!fn) break; continue; }
                if ((pci_rd(bus, dev, fn, 8) >> 8) == 0x0C0330) {        /* série / USB / xHCI */
                    uint32_t b0 = pci_rd(bus, dev, fn, 0x10);
                    if ((b0 & 6) == 4 && pci_rd(bus, dev, fn, 0x14)) { kprintf("USB : controleur au-dela de 4 Go, ignore\n"); continue; }
                    pci_wr(bus, dev, fn, 4, pci_rd(bus, dev, fn, 4) | 0x6);
                    kprintf("USB : controleur xHCI %x:%x\n", idr & 0xFFFF, idr >> 16);
                    hc.ok = hc_start(b0 & ~0xFu);
                }
                if (!fn && !(pci_rd(bus, dev, 0, 0x0C) & 0x800000)) break;
            }
    if (!hc.ok) { kprintf("USB : aucun controleur xHCI utilisable\n"); return 0; }
    return scan_ports(out, max);
}

/* cherche les périphériques branchés depuis le dernier passage (clé insérée après le démarrage) */
int usb_rescan(disk_t *out, int max) { return hc.ok ? scan_ports(out, max) : 0; }

bool usb_started(void) { return started; }
