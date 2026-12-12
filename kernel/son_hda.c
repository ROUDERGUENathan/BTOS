/* BTOS — pilote Intel High Definition Audio (la carte son des PC depuis 2005), écrit de zéro d'après la
 * spécification « High Definition Audio » rev. 1.0a d'Intel. Sortie seule, PCM 16 bits stéréo.
 * La carte lit en boucle un tampon circulaire : il n'existe pas de « dernier tampon » comme en AC97. La partie
 * déjà lue est donc remise à zéro au fur et à mesure, et l'horloge système (100 Hz) arrête la carte quand tout
 * est joué, même si le programme qui a envoyé le son ne la consulte plus.
 * Sans interruption de la carte. Pas de pagination dans le noyau : les adresses sont physiques. */
#include "kernel.h"
#include "son_hda.h"

/* registres du contrôleur (BAR0) */
#define GCAP      0x00
#define GCTL      0x08
#define STATESTS  0x0E
#define CORBLBASE 0x40
#define CORBUBASE 0x44
#define CORBWP    0x48
#define CORBRP    0x4A
#define CORBCTL   0x4C
#define RIRBLBASE 0x50
#define RIRBUBASE 0x54
#define RIRBWP    0x58
#define RINTCNT   0x5A
#define RIRBCTL   0x5C
#define RIRBSTS   0x5D
/* registres d'un flux (à partir de 0x80, 0x20 par flux ; les entrées d'abord, puis les sorties) */
#define SD_CTL    0x00
#define SD_CTL2   0x02        /* numéro de flux dans les 4 bits de poids fort */
#define SD_STS    0x03
#define SD_LPIB   0x04
#define SD_CBL    0x08
#define SD_LVI    0x0C
#define SD_FMT    0x12
#define SD_BDPL   0x18
#define SD_BDPU   0x1C
#define SRST      0x01
#define RUN       0x02

#define FLUX      1                     /* numéro donné au flux et aux convertisseurs */
#define NBUF      32
#define TRAMES_BUF 2048
#define TRAMES    (NBUF * TRAMES_BUF)   /* tampon circulaire : 1,36 s à 48 kHz */
#define MARGE     4096                  /* silence lu après la fin, pour ne pas couper ce qu'elle a en réserve */
#define NDAC      4

typedef struct { uint32_t adresse, adresse_haute, taille, drapeaux; } __attribute__((packed)) bdl_t;

static volatile uint8_t *regs, *sd;
static uint32_t *corb;
static volatile uint32_t *rirb;
static int rirb_lu;
static int codec;
static struct { uint8_t nid; uint32_t ampli; } dac[NDAC];
static int ndac;
static uint32_t taux_geres;             /* fréquences acceptées par le convertisseur */
static bdl_t *liste;
static int16_t *tampon;
static bool present, marche;
static uint32_t ecrit, lu, debut, position;    /* en trames ; position : lecture dans le tampon */
static uint32_t jouees_max, frequence = 48000;
static uint16_t format = 0x0011;
static int volume = 100;

static uint8_t  r8(int r)  { return regs[r]; }
static uint16_t r16(int r) { return *(volatile uint16_t *)(regs + r); }
static uint32_t r32(int r) { return *(volatile uint32_t *)(regs + r); }
static void w8(int r, uint8_t v)   { regs[r] = v; }
static void w16(int r, uint16_t v) { *(volatile uint16_t *)(regs + r) = v; }
static void w32(int r, uint32_t v) { *(volatile uint32_t *)(regs + r) = v; }

static void sortie32(uint16_t port, uint32_t v) { __asm__ volatile("outl %0,%1" :: "a"(v), "Nd"(port)); }
static uint32_t entree32(uint16_t port) { uint32_t v; __asm__ volatile("inl %1,%0" : "=a"(v) : "Nd"(port)); return v; }
static uint32_t pci_read(int bus, int dev, int fn, int off) {
    sortie32(0xCF8, 0x80000000u | (bus << 16) | (dev << 11) | (fn << 8) | off);
    return entree32(0xCFC);
}
static void pci_write(int bus, int dev, int fn, int off, uint32_t v) {
    sortie32(0xCF8, 0x80000000u | (bus << 16) | (dev << 11) | (fn << 8) | off);
    sortie32(0xCFC, v);
}

static void attendre(uint32_t centiemes) {
    uint32_t fin = ticks + centiemes + 1;
    while ((int32_t)(fin - ticks) > 0) __asm__ volatile("sti; hlt");
}
/* attend qu'un bit prenne la valeur voulue ; faux après 100 ms */
static bool bit8(int r, uint8_t masque, uint8_t voulu) {
    for (int i = 0; i < 100000; i++) { if ((r8(r) & masque) == voulu) return true; io_wait(); }
    return false;
}

/* classe PCI 04.03 : contrôleur HD Audio, quel que soit le fabricant */
static bool trouver(void) {
    for (int bus = 0; bus < 8; bus++)
        for (int dev = 0; dev < 32; dev++)
            for (int fn = 0; fn < 8; fn++) {
                if (pci_read(bus, dev, fn, 0) == 0xFFFFFFFFu || (pci_read(bus, dev, fn, 8) >> 16) != 0x0403) continue;
                uint32_t bar = pci_read(bus, dev, fn, 0x10);
                if ((bar & 6) == 4 && pci_read(bus, dev, fn, 0x14)) continue;     /* au-dessus de 4 Go */
                if ((bar & 1) || !(bar & ~0xFu)) continue;
                pci_write(bus, dev, fn, 4, (pci_read(bus, dev, fn, 4) & 0xFFFF) | 6);     /* mémoire + bus maître */
                regs = (volatile uint8_t *)(uintptr_t)(bar & ~0xFu);
                return true;
            }
    return false;
}

/* les files de commandes doivent commencer sur un multiple de 128 octets */
static void *aligne(size_t n) {
    uint8_t *p = kcalloc(n + 128);
    return p ? (void *)(((uintptr_t)p + 127) & ~(uintptr_t)127) : 0;
}

/* envoie une commande au codec et renvoie sa réponse (0 en cas de silence) */
static uint32_t verbe(int nid, uint32_t v) {
    uint32_t cmd = (uint32_t)codec << 28 | (uint32_t)nid << 20 | v;
    int w = (r16(CORBWP) + 1) & 0xFF;
    corb[w] = cmd;
    __asm__ volatile("" ::: "memory");
    w16(CORBWP, w);
    for (int i = 0; i < 100000; i++) {
        if ((r16(RIRBWP) & 0xFF) != rirb_lu) {
            rirb_lu = (rirb_lu + 1) & 0xFF;
            uint32_t rep = rirb[rirb_lu * 2], info = rirb[rirb_lu * 2 + 1];
            w8(RIRBSTS, 5);
            if (info & 0x10) continue;               /* message spontané, pas notre réponse */
            return rep;
        }
        io_wait();
    }
    return 0;
}
#define PARAM(nid, p)   verbe(nid, 0xF0000u | (p))
#define ORDRE(nid, v, d) verbe(nid, (uint32_t)(v) << 8 | (d))            /* commandes à 12 bits */
#define AMPLI(nid, d)   verbe(nid, 0x30000u | (d))                       /* réglage d'un amplificateur */
#define FORMAT(nid, f)  verbe(nid, 0x20000u | (f))

static bool demarrer_files(void) {
    corb = aligne(1024);
    rirb = aligne(2048);
    if (!corb || !rirb) return false;
    w8(CORBCTL, 0); w8(RIRBCTL, 0);
    w32(CORBLBASE, (uint32_t)(uintptr_t)corb); w32(CORBUBASE, 0);
    w16(CORBWP, 0);
    w16(CORBRP, 0x8000);                                        /* remise à zéro du pointeur de lecture */
    for (int i = 0; i < 1000 && !(r16(CORBRP) & 0x8000); i++) io_wait();
    w16(CORBRP, 0);
    for (int i = 0; i < 1000 && (r16(CORBRP) & 0x8000); i++) io_wait();
    w32(RIRBLBASE, (uint32_t)(uintptr_t)rirb); w32(RIRBUBASE, 0);
    w16(RIRBWP, 0x8000);
    w16(RINTCNT, 0xFF);
    rirb_lu = 0;
    w8(CORBCTL, 2); w8(RIRBCTL, 3);                             /* INTCTL reste à 0 : aucune interruption */
    return true;
}

/* sous-nœuds d'un nœud du codec : premier et nombre */
static void enfants(int nid, int *premier, int *n) {
    uint32_t r = PARAM(nid, 0x04);
    *premier = (r >> 16) & 0xFF;
    *n = r & 0xFF;
}

/* liste des entrées d'un élément (forme courte, avec les intervalles) */
static int entrees(int nid, uint8_t *out, int max) {
    uint32_t r = PARAM(nid, 0x0E);
    if (r & 0x80) return 0;                                     /* forme longue : codecs énormes, non gérés */
    int total = r & 0x7F, n = 0;
    uint32_t mot = 0;
    for (int i = 0; i < total && n < max; i++) {
        if (i % 4 == 0) mot = ORDRE(nid, 0xF02, i);
        uint8_t v = mot >> (8 * (i % 4));
        if ((v & 0x80) && n) for (int k = out[n - 1] + 1; k <= (v & 0x7F) && n < max; k++) out[n++] = k;
        else out[n++] = v & 0x7F;
    }
    return n;
}

/* remonte d'une prise vers un convertisseur, en ouvrant le chemin ; vrai s'il y en a un */
static bool chemin(int nid, uint32_t ampli_commun, int profondeur) {
    uint32_t cap = PARAM(nid, 0x09);
    int type = (cap >> 20) & 0xF;
    ORDRE(nid, 0x705, 0);                                       /* sous tension */
    uint32_t ampli = (cap & 8) ? PARAM(nid, 0x12) : ampli_commun;
    if (type == 0) {                                            /* convertisseur numérique → analogique */
        if (cap & 0x200) return false;                          /* sortie numérique (HDMI, S/PDIF) */
        for (int i = 0; i < ndac; i++) if (dac[i].nid == nid) return true;
        if (ndac == NDAC) return false;
        dac[ndac].nid = nid;
        dac[ndac].ampli = (cap & 4) ? ampli : 0;
        ndac++;
        return true;
    }
    if (profondeur > 5) return false;
    uint8_t in[32];
    int n = entrees(nid, in, 32);
    for (int i = 0; i < n; i++) {
        if (!chemin(in[i], ampli_commun, profondeur + 1)) continue;
        if (type != 2 && n > 1) ORDRE(nid, 0x701, i);           /* choix de l'entrée (sauf mélangeur) */
        if (cap & 2) AMPLI(nid, 0x7000 | (i << 8) | (PARAM(nid, 0x0D) & 0x7F));   /* entrée à 0 dB */
        if (cap & 4) AMPLI(nid, 0xB000 | (ampli & 0x7F));       /* sortie à 0 dB, non coupée */
        return true;
    }
    return false;
}

static bool preparer_codec(void) {
    int f0, nf;
    enfants(0, &f0, &nf);
    for (int g = f0; g < f0 + nf; g++) {
        if ((PARAM(g, 0x05) & 0x7F) != 1) continue;             /* groupe audio */
        ORDRE(g, 0x705, 0);
        attendre(1);
        uint32_t ampli = PARAM(g, 0x12);
        taux_geres = PARAM(g, 0x0A);
        int w0, nw;
        enfants(g, &w0, &nw);
        for (int nid = w0; nid < w0 + nw; nid++) {
            uint32_t cap = PARAM(nid, 0x09);
            if (((cap >> 20) & 0xF) != 4 || (cap & 0x200)) continue;          /* prises analogiques */
            uint32_t broche = PARAM(nid, 0x0C), conf = ORDRE(nid, 0xF1C, 0);
            int appareil = (conf >> 20) & 0xF;
            if (!(broche & 0x10) || (conf >> 30) == 1 || appareil > 2) continue;   /* ligne, haut-parleur, casque */
            if (!chemin(nid, ampli, 0)) continue;
            ORDRE(nid, 0x707, appareil == 2 ? 0xC0 : 0x40);     /* sortie activée (amplificateur du casque) */
            if (broche & 0x10000) ORDRE(nid, 0x70C, 2);         /* amplificateur externe (portables) */
        }
        if (ndac) {
            uint32_t r = PARAM(dac[0].nid, 0x0A);
            if ((PARAM(dac[0].nid, 0x09) & 0x10) && r) taux_geres = r;
            return true;
        }
    }
    return false;
}

static void regler_volume(void) {
    for (int i = 0; i < ndac; i++) {
        uint32_t a = dac[i].ampli;
        if (!a) continue;
        int zero = a & 0x7F, pas = ((a >> 16) & 0x7F) + 1;                  /* un pas = « pas » × 0,25 dB */
        int gain = zero - (100 - volume) * 186 / 100 / pas;                  /* 0 % : -46,5 dB, comme en AC97 */
        if (gain < 0) gain = 0;
        AMPLI(dac[i].nid, 0xB000 | (volume ? gain : 0x80));
    }
}

/* ================================================================ flux */
static bool preparer_flux(void) {
    w8(sd - regs + SD_CTL, 0);
    w8(sd - regs + SD_CTL, SRST);
    if (!bit8(sd - regs + SD_CTL, SRST, SRST)) return false;
    w8(sd - regs + SD_CTL, 0);
    if (!bit8(sd - regs + SD_CTL, SRST, 0)) return false;
    int b = sd - regs;
    w32(b + SD_BDPL, (uint32_t)(uintptr_t)liste); w32(b + SD_BDPU, 0);
    w32(b + SD_CBL, TRAMES * 4);
    w16(b + SD_LVI, NBUF - 1);
    w16(b + SD_FMT, format);
    w8(b + SD_CTL2, FLUX << 4);
    w8(b + SD_STS, 0x1C);
    return true;
}

static void arreter(void) {
    w8(sd - regs + SD_CTL, 0);
    bit8(sd - regs + SD_CTL, RUN, 0);
    marche = false;
}

/* avance les compteurs, efface ce qui vient d'être lu, arrête la carte quand tout est joué */
static void actualiser(void) {
    if (!marche) return;
    uint32_t p = (r32(sd - regs + SD_LPIB) / 4) % TRAMES;
    uint32_t n = (p + TRAMES - position) % TRAMES;
    if (n) {
        uint32_t fin = n < TRAMES - position ? n : TRAMES - position;
        memset(tampon + position * 2, 0, fin * 4);
        memset(tampon, 0, (n - fin) * 4);
        position = p;
        lu += n;
    }
    if ((int32_t)(lu - ecrit) >= MARGE) arreter();
}

static uint32_t verrouiller(void) { uint32_t f; __asm__ volatile("pushfl; popl %0; cli" : "=r"(f) :: "memory"); return f; }
static void deverrouiller(uint32_t f) { __asm__ volatile("pushl %0; popfl" :: "r"(f) : "memory", "cc"); }

void hda_tick(void) {
    if (present && marche) actualiser();
}

static void vider(void) {
    arreter();
    memset(tampon, 0, TRAMES * 4);
    ecrit = lu = debut = position = jouees_max = 0;
}

int hda_init(void) {
    if (!trouver()) return 0;
    w32(GCTL, r32(GCTL) & ~1u);                                 /* réinitialisation du contrôleur */
    for (int i = 0; i < 1000 && (r32(GCTL) & 1); i++) io_wait();
    attendre(1);
    w32(GCTL, r32(GCTL) | 1);
    for (int i = 0; i < 1000 && !(r32(GCTL) & 1); i++) io_wait();
    attendre(1);                                                /* les codecs s'annoncent */
    uint16_t codecs = r16(STATESTS);
    int sorties = (r16(GCAP) >> 12) & 0xF, ent = (r16(GCAP) >> 8) & 0xF;
    if (!codecs || !sorties || !demarrer_files()) return 0;
    for (codec = 0; codec < 15; codec++)
        if ((codecs & (1 << codec)) && preparer_codec()) break;
    if (!ndac) return 0;
    sd = regs + 0x80 + ent * 0x20;
    liste = aligne(NBUF * sizeof *liste);
    tampon = aligne(TRAMES * 4);
    if (!liste || !tampon) return 0;
    for (int i = 0; i < NBUF; i++) {
        liste[i].adresse = (uint32_t)(uintptr_t)(tampon + i * TRAMES_BUF * 2);
        liste[i].taille = TRAMES_BUF * 4;
    }
    present = true;
    hda_set_rate(48000);
    return 1;
}

uint32_t hda_set_rate(uint32_t hz) {
    if (!present) return 0;
    /* fréquences de la spécification, avec leur bit « gérée » et leur code de format (16 bits, stéréo) */
    static const struct { uint32_t hz; uint16_t bit, code; } t[] = {
        { 8000, 0, 0x0511 }, { 11025, 1, 0x4311 }, { 16000, 2, 0x0211 }, { 22050, 3, 0x4111 },
        { 32000, 4, 0x0A11 }, { 44100, 5, 0x4011 }, { 48000, 6, 0x0011 },
    };
    uint32_t f = verrouiller();
    vider();
    frequence = 48000; format = 0x0011;
    for (int i = 0; i < 7; i++)
        if (t[i].hz == hz && (taux_geres & (1u << t[i].bit))) { frequence = hz; format = t[i].code; }
    deverrouiller(f);
    for (int i = 0; i < ndac; i++) {
        FORMAT(dac[i].nid, format);
        ORDRE(dac[i].nid, 0x706, FLUX << 4);
    }
    regler_volume();                    /* un codec peut remettre le gain à fond au changement de format */
    return frequence;
}

uint32_t hda_push(const int16_t *pcm, uint32_t trames) {
    if (!present) return trames;
    uint32_t f = verrouiller();
    actualiser();
    if (marche && (int32_t)(lu - ecrit) > 0) arreter();         /* à court de son : on repart proprement */
    if (!marche) {
        if (!preparer_flux()) { deverrouiller(f); return 0; }
        debut = lu = ecrit;
        position = 0;
        memset(tampon, 0, TRAMES * 4);
    }
    uint32_t libre = TRAMES - TRAMES_BUF - (ecrit - lu);
    uint32_t n = trames < libre ? trames : libre;
    uint32_t i = (ecrit - debut) % TRAMES;
    uint32_t fin = n < TRAMES - i ? n : TRAMES - i;
    memcpy(tampon + i * 2, pcm, fin * 4);
    memcpy(tampon, pcm + fin * 2, (n - fin) * 4);
    ecrit += n;
    __asm__ volatile("" ::: "memory");                          /* le son d'abord, puis le départ */
    if (!marche && n) { w8(sd - regs + SD_CTL, RUN); marche = true; }
    deverrouiller(f);
    return n;
}

/* trames réellement jouées : jamais plus que ce qui a été fourni, et jamais en recul */
static uint32_t jouees(void) {
    uint32_t j = (int32_t)(lu - ecrit) > 0 ? ecrit : lu;
    if (j > jouees_max) jouees_max = j;
    return jouees_max;
}

uint32_t hda_queued_frames(void) {
    if (!present) return 0;
    uint32_t f = verrouiller();
    actualiser();
    uint32_t n = ecrit - jouees();
    deverrouiller(f);
    return n;
}

uint32_t hda_played_frames(void) {
    if (!present) return 0;
    uint32_t f = verrouiller();
    actualiser();
    uint32_t n = jouees();
    deverrouiller(f);
    return n;
}

void hda_stop(void) {
    if (!present) return;
    uint32_t f = verrouiller();
    vider();
    deverrouiller(f);
}

void hda_set_volume(int pourcent) {
    volume = pourcent;
    if (present) regler_volume();
}
