/* BTOS — extinction et redémarrage par ACPI, écrit de zéro d'après la spécification ACPI (tables RSDP, RSDT,
 * FADT et état « S5 » décrit dans la DSDT). C'est ce qui coupe réellement le courant sur un PC.
 * On ne lit que le strict nécessaire : la valeur _S5_ est cherchée dans le code AML sans l'interpréter.
 * Pas de pagination dans le noyau : les adresses des tables sont utilisées telles quelles. */
#include "kernel.h"
#include "acpi.h"

#define SCI_EN   1u                 /* ACPI actif */
#define SLP_EN   (1u << 13)         /* « s'endormir maintenant » */
#define TAILLE_MAX 0x400000u        /* au-delà, la longueur annoncée est fausse */

static uint32_t g32(const uint8_t *p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }
static inline void outw16(uint16_t port, uint16_t v) { __asm__ volatile("outw %0,%1" :: "a"(v), "Nd"(port)); }
static inline uint16_t inw16(uint16_t port) { uint16_t v; __asm__ volatile("inw %1,%0" : "=a"(v) : "Nd"(port)); return v; }

static bool somme_juste(const uint8_t *p, uint32_t n) {
    uint8_t s = 0;
    while (n--) s += *p++;
    return s == 0;
}

/* « RSD PTR  » : dans le premier Ko de la zone EBDA ou entre 0xE0000 et 0xFFFFF, tous les 16 octets */
static const uint8_t *chercher_rsdp(uint32_t debut, uint32_t fin) {
    for (uint32_t a = debut; a < fin; a += 16) {
        const uint8_t *p = (const uint8_t *)(uintptr_t)a;
        if (!memcmp(p, "RSD PTR ", 8) && somme_juste(p, 20)) return p;
    }
    return 0;
}

/* zones « ACPI » de la carte mémoire : de la mémoire ordinaire, qu'on peut parcourir sans risque */
#define NZONES 8
static struct { uint32_t debut, fin; } zones[NZONES];
static int nzones;

void acpi_zone(uint64_t debut, uint64_t taille) {
    if (nzones >= NZONES || !taille || taille > 0x4000000 || debut + taille > 0xFFFFFFFFull) return;
    zones[nzones].debut = ((uint32_t)debut + 15) & ~15u;
    zones[nzones].fin = (uint32_t)(debut + taille);
    nzones++;
}

static const uint8_t *table(uint32_t adresse, const char *nom) {
    if (!adresse) return 0;
    const uint8_t *t = (const uint8_t *)(uintptr_t)adresse;
    uint32_t n = g32(t + 4);
    if ((nom && memcmp(t, nom, 4)) || n < 36 || n > TAILLE_MAX) return 0;
    return t;
}

static const uint8_t *fadt(const uint8_t **rsdt_out) {
    uint32_t ebda;
    __asm__ volatile("movzwl 0x40E, %0" : "=r"(ebda));          /* segment de l'EBDA, noté par le BIOS */
    ebda <<= 4;
    const uint8_t *r = ebda >= 0x80000 && ebda < 0xA0000 ? chercher_rsdp(ebda, ebda + 1024) : 0;
    if (!r) r = chercher_rsdp(0xE0000, 0x100000);
    for (int i = 0; !r && i < nzones; i++) r = chercher_rsdp(zones[i].debut, zones[i].fin);   /* UEFI */
    if (!r) return 0;
    const uint8_t *rsdt = table(g32(r + 16), "RSDT");
    if (!rsdt) return 0;
    if (rsdt_out) *rsdt_out = rsdt;
    for (uint32_t o = 36; o + 4 <= g32(rsdt + 4); o += 4) {
        const uint8_t *t = table(g32(rsdt + o), "FACP");
        if (t) return t;
    }
    return 0;
}

/* valeur entière AML : 0, 1, ou un octet préfixé par 0x0A */
static bool valeur(const uint8_t **p, const uint8_t *fin, uint8_t *v) {
    if (*p >= fin) return false;
    uint8_t c = *(*p)++;
    if (c == 0x00 || c == 0x01) { *v = c; return true; }
    if (c != 0x0A || *p >= fin) return false;
    *v = *(*p)++;
    return true;
}

/* cherche « Name (_S5_, Package () { a, b, ... }) » dans une DSDT ou une SSDT */
static bool etat_s5(const uint8_t *t, uint8_t *a, uint8_t *b) {
    const uint8_t *fin = t + g32(t + 4);
    for (const uint8_t *p = t + 36; p + 8 < fin; p++) {
        if (memcmp(p, "_S5_", 4) || p[4] != 0x12) continue;                /* 0x12 : Package */
        if (p[-1] != 0x08 && !(p[-1] == '\\' && p[-2] == 0x08)) continue;  /* 0x08 : Name */
        const uint8_t *q = p + 5;
        q += 1 + (*q >> 6);                                                /* longueur du paquet */
        q += 1;                                                            /* nombre d'éléments */
        if (valeur(&q, fin, a) && valeur(&q, fin, b)) return true;
    }
    return false;
}

void acpi_off(void) {
    const uint8_t *rsdt = 0, *f = fadt(&rsdt);
    if (!f || g32(f + 4) < 72) { kprintf("ACPI : tables introuvables\n"); return; }
    uint8_t a = 0, b = 0;
    const uint8_t *dsdt = table(g32(f + 40), "DSDT");
    bool trouve = dsdt && etat_s5(dsdt, &a, &b);
    for (uint32_t o = 36; !trouve && o + 4 <= g32(rsdt + 4); o += 4) {
        const uint8_t *t = table(g32(rsdt + o), "SSDT");
        if (t) trouve = etat_s5(t, &a, &b);
    }
    uint32_t pm1a = g32(f + 64), pm1b = g32(f + 68), smi = g32(f + 48);
    uint8_t activer = f[52];
    if (!trouve || !pm1a || pm1a > 0xFFFF || pm1b > 0xFFFF) { kprintf("ACPI : extinction non decrite\n"); return; }

    if (!(inw16(pm1a) & SCI_EN) && smi && smi <= 0xFFFF && activer) {       /* passer la main au noyau */
        outb(smi, activer);
        for (int i = 0; i < 100 && !(inw16(pm1a) & SCI_EN); i++) sleep_ms(10);
    }
    kprintf("ACPI : extinction (PM1a %x, S5 %u)\n", pm1a, a);
    outw16(pm1a, (inw16(pm1a) & SCI_EN) | (uint16_t)((a & 7) << 10) | SLP_EN);
    if (pm1b) outw16(pm1b, (inw16(pm1b) & SCI_EN) | (uint16_t)((b & 7) << 10) | SLP_EN);
    sleep_ms(500);                                                         /* le courant tombe ici */
}

/* registre de redémarrage annoncé par la FADT (port ou mémoire) */
void acpi_reset(void) {
    const uint8_t *f = fadt(0);
    if (!f || g32(f + 4) < 129 || !(g32(f + 112) & (1u << 10))) return;
    uint8_t espace = f[116], v = f[128];
    uint32_t adresse = g32(f + 120);
    if (g32(f + 124) || !adresse) return;                                  /* au-dessus de 4 Go */
    if (espace == 1 && adresse <= 0xFFFF) outb(adresse, v);
    else if (espace == 0) *(volatile uint8_t *)(uintptr_t)adresse = v;
    sleep_ms(100);
}
