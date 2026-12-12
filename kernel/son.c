/* BTOS — pilote AC97 écrit de zéro, d'après la spécification AC'97 d'Intel et la
 * documentation du contrôleur ICH. Sans interruption : l'état est lu à la demande.
 * Pas de pagination dans le noyau : les adresses données à la carte sont physiques. */
#include "kernel.h"
#include "son.h"
#include "son_hda.h"

/* registres du mixeur (BAR0) */
#define NAM_RESET   0x00
#define NAM_MAITRE  0x02
#define NAM_PCM     0x18
#define NAM_ETENDU  0x28
#define NAM_ETENDU_CTL 0x2A
#define NAM_FREQ    0x2C
/* registres du bus maître (BAR1), sortie PCM en 0x10 */
#define PO_BDBAR    0x10
#define PO_CIV      0x14
#define PO_LVI      0x15
#define PO_ETAT     0x16
#define PO_PICB     0x18
#define PO_CTL      0x1B
#define GLOB_CTL    0x2C
#define GLOB_ETAT   0x30

#define ARRETE      0x01        /* PO_ETAT : le moteur est à l'arrêt */
#define MARCHE      0x01        /* PO_CTL */
#define REINIT      0x02

#define NBUF        32          /* imposé par la carte */
#define TRAMES_BUF  2048

typedef struct { uint32_t adresse; uint16_t echantillons, drapeaux; } __attribute__((packed)) desc_t;

static uint16_t nam, nabm;
static bool present, a_vra, lance, hd;            /* hd : carte HD Audio (son_hda.c) */
static desc_t *liste;
static int16_t *tampons;                 /* NBUF tampons de TRAMES_BUF trames stéréo */
static uint32_t longueur[NBUF];          /* trames placées dans chaque tampon */
static int plus_ancien, en_vol;          /* file : tampons donnés à la carte, pas finis */
static uint32_t jouees, derniere_position;
static int volume = 100;

static inline void outw(uint16_t p, uint16_t v) { __asm__ volatile("outw %0,%1" :: "a"(v), "Nd"(p)); }
static inline void outl(uint16_t p, uint32_t v) { __asm__ volatile("outl %0,%1" :: "a"(v), "Nd"(p)); }
static inline uint16_t inw(uint16_t p) { uint16_t v; __asm__ volatile("inw %1,%0" : "=a"(v) : "Nd"(p)); return v; }
static inline uint32_t inl(uint16_t p) { uint32_t v; __asm__ volatile("inl %1,%0" : "=a"(v) : "Nd"(p)); return v; }

static uint32_t pci_read(int bus, int dev, int off) {
    outl(0xCF8, 0x80000000u | (bus << 16) | (dev << 11) | off);
    return inl(0xCFC);
}
static void pci_write(int bus, int dev, int off, uint32_t v) {
    outl(0xCF8, 0x80000000u | (bus << 16) | (dev << 11) | off);
    outl(0xCFC, v);
}

static bool trouver(void) {
    for (int bus = 0; bus < 8; bus++)
        for (int dev = 0; dev < 32; dev++) {
            if (pci_read(bus, dev, 0) != 0x24158086u) continue;
            pci_write(bus, dev, 4, (pci_read(bus, dev, 4) & 0xFFFF) | 5);     /* E/S + bus maître */
            nam = pci_read(bus, dev, 0x10) & ~3u;
            nabm = pci_read(bus, dev, 0x14) & ~3u;
            return nam && nabm;
        }
    return false;
}

static void attendre(uint32_t centiemes) {
    uint32_t fin = ticks + centiemes + 1;
    while ((int32_t)(fin - ticks) > 0) __asm__ volatile("sti; hlt");
}

/* remet la sortie PCM à zéro : file vide, compteurs à zéro */
static void vider(void) {
    outb(nabm + PO_CTL, 0);
    outb(nabm + PO_CTL, REINIT);
    for (int i = 0; i < 1000 && (inb(nabm + PO_CTL) & REINIT); i++) io_wait();
    outl(nabm + PO_BDBAR, (uint32_t)liste);
    plus_ancien = en_vol = 0;
    jouees = derniere_position = 0;
    lance = false;
}

int snd_init(void) {
    if (!trouver()) {                                       /* pas d'AC97 : PC plus récent */
        if (!hda_init()) return 0;
        hd = present = true;
        return 2;
    }
    liste = kcalloc(NBUF * sizeof *liste);
    tampons = kmalloc(NBUF * TRAMES_BUF * 4);
    if (!liste || !tampons) return 0;

    outl(nabm + GLOB_CTL, 2);                               /* fin de la réinitialisation à froid */
    for (int i = 0; i < 50 && !(inl(nabm + GLOB_ETAT) & 0x100); i++) attendre(1);
    outw(nam + NAM_RESET, 0);
    attendre(1);
    outw(nam + NAM_MAITRE, 0x0000);                         /* volume maximal, non coupé */
    outw(nam + NAM_PCM, 0x0808);                            /* 0 dB */
    a_vra = inw(nam + NAM_ETENDU) & 1;
    if (a_vra) outw(nam + NAM_ETENDU_CTL, inw(nam + NAM_ETENDU_CTL) | 1);
    vider();
    present = true;
    return 1;
}

uint32_t snd_set_rate(uint32_t hz) {
    if (hd) return hda_set_rate(hz);
    if (!present) return 0;
    vider();
    if (!a_vra) return 48000;
    if (hz < 8000) hz = 8000;
    if (hz > 48000) hz = 48000;
    outw(nam + NAM_FREQ, hz);
    return inw(nam + NAM_FREQ);
}

/* Retire de la file les tampons que la carte a finis. */
static void actualiser(void) {
    if (!en_vol) return;
    int civ = inb(nabm + PO_CIV) & (NBUF - 1);
    bool arrete = inw(nabm + PO_ETAT) & ARRETE;
    int avance = (civ - plus_ancien) & (NBUF - 1);
    if (avance >= en_vol) return;       /* la carte n'est pas encore passée au tampon suivant */
    if (arrete && avance == en_vol - 1) avance = en_vol;        /* le dernier est fini aussi */
    while (avance--) {
        jouees += longueur[plus_ancien];
        plus_ancien = (plus_ancien + 1) & (NBUF - 1);
        en_vol--;
    }
}

/* trames déjà jouées dans le tampon en cours de lecture */
static uint32_t entamees(void) {
    if (!en_vol || (inw(nabm + PO_ETAT) & ARRETE)) return 0;
    if ((inb(nabm + PO_CIV) & (NBUF - 1)) != plus_ancien) return 0;
    uint32_t reste = inw(nabm + PO_PICB) / 2;
    return reste < longueur[plus_ancien] ? longueur[plus_ancien] - reste : 0;
}

uint32_t snd_push(const int16_t *pcm, uint32_t trames) {
    if (hd) return hda_push(pcm, trames);
    if (!present) return trames;
    actualiser();
    uint32_t pris = 0;
    while (pris < trames && en_vol < NBUF - 1) {
        int i = (plus_ancien + en_vol) & (NBUF - 1);
        uint32_t n = trames - pris < TRAMES_BUF ? trames - pris : TRAMES_BUF;
        int16_t *t = tampons + i * TRAMES_BUF * 2;
        memcpy(t, pcm + pris * 2, n * 4);
        liste[i].adresse = (uint32_t)t;
        liste[i].echantillons = n * 2;
        liste[i].drapeaux = 0;
        longueur[i] = n;
        __asm__ volatile("" ::: "memory");              /* le descripteur d'abord */
        outb(nabm + PO_LVI, i);                         /* relance aussi un moteur à court de données */
        en_vol++;
        pris += n;
        if (!lance) { outb(nabm + PO_CTL, MARCHE); lance = true; }
    }
    return pris;
}

uint32_t snd_queued_frames(void) {
    if (hd) return hda_queued_frames();
    if (!present) return 0;
    actualiser();
    uint32_t total = 0;
    for (int k = 0; k < en_vol; k++) total += longueur[(plus_ancien + k) & (NBUF - 1)];
    uint32_t faites = entamees();
    return total > faites ? total - faites : 0;
}

uint32_t snd_played_frames(void) {
    if (hd) return hda_played_frames();
    if (!present) return 0;
    actualiser();
    uint32_t position = jouees + entamees();
    if (position > derniere_position) derniere_position = position;   /* une horloge ne recule pas */
    return derniere_position;
}

void snd_stop(void) {
    if (hd) hda_stop();
    else if (present) vider();
}

int snd_present(void) { return present; }
int snd_volume(void) { return volume; }

void snd_set_volume(int pourcent) {
    volume = pourcent < 0 ? 0 : pourcent > 100 ? 100 : pourcent;
    if (hd) { hda_set_volume(volume); return; }
    if (!present) return;
    int attenuation = (100 - volume) * 31 / 100;            /* pas de 1,5 dB */
    outw(nam + NAM_MAITRE, volume ? (attenuation << 8) | attenuation : 0x8000);
}
