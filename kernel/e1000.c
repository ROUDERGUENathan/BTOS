/* BTOS — pilote Intel PRO/1000, écrit de zéro d'après le manuel Intel
 * « PCI/PCI-X Family of Gigabit Ethernet Controllers Software Developer's Manual ».
 * Descripteurs « legacy », sans interruption : la carte est interrogée en boucle.
 * Pas de pagination dans le noyau : les adresses sont physiques. */
#include "e1000.h"

/* registres (décalages dans la mémoire de la carte) */
#define CTRL   0x0000
#define IMC    0x00D8
#define RCTL   0x0100
#define TCTL   0x0400
#define TIPG   0x0410
#define RDBAL  0x2800
#define RDBAH  0x2804
#define RDLEN  0x2808
#define RDH    0x2810
#define RDT    0x2818
#define TDBAL  0x3800
#define TDBAH  0x3804
#define TDLEN  0x3808
#define TDH    0x3810
#define TDT    0x3818
#define MTA    0x5200
#define RAL0   0x5400
#define RAH0   0x5404

#define NRX 32          /* multiple de 8 */
#define NTX 8
#define TAILLE_TAMPON 2048
#define TRAME_MAX 1600

typedef struct {
    uint32_t adresse, adresse_haute;
    uint16_t taille, somme;
    uint8_t etat, erreurs;
    uint16_t special;
} __attribute__((packed)) desc_rx_t;

typedef struct {
    uint32_t adresse, adresse_haute;
    uint16_t taille;
    uint8_t cso, commande, etat, css;
    uint16_t special;
} __attribute__((packed)) desc_tx_t;

static volatile uint8_t *regs;
static volatile desc_rx_t *rx;
static volatile desc_tx_t *tx;
static uint8_t *tampons_rx, *tampons_tx;
static int rx_pos, tx_pos;

static uint32_t lire(int reg) { return *(volatile uint32_t *)(regs + reg); }
static void ecrire(int reg, uint32_t v) { *(volatile uint32_t *)(regs + reg) = v; }

static void sortie32(uint16_t port, uint32_t v) { __asm__ volatile("outl %0,%1" :: "a"(v), "Nd"(port)); }
static uint32_t entree32(uint16_t port) {
    uint32_t v;
    __asm__ volatile("inl %1,%0" : "=a"(v) : "Nd"(port));
    return v;
}

static void adresse_pci(int bus, int dev, int off) {
    sortie32(0xCF8, 0x80000000u | (bus << 16) | (dev << 11) | off);
}

/* 82540EM (QEMU, VirtualBox), 82545EM (VirtualBox, VMware), 82543GC (VirtualBox) */
static bool connue(uint32_t id) {
    uint32_t modele = id >> 16;
    return (id & 0xFFFF) == 0x8086 && (modele == 0x100E || modele == 0x100F || modele == 0x1004);
}

static bool trouver(void) {
    for (int bus = 0; bus < 8; bus++)
        for (int dev = 0; dev < 32; dev++) {
            adresse_pci(bus, dev, 0);
            if (!connue(entree32(0xCFC))) continue;
            adresse_pci(bus, dev, 0x04);
            uint32_t commande = entree32(0xCFC);
            adresse_pci(bus, dev, 0x04);
            sortie32(0xCFC, commande | 6);              /* mémoire + bus master */
            adresse_pci(bus, dev, 0x10);
            regs = (volatile uint8_t *)(uintptr_t)(entree32(0xCFC) & ~0xFu);
            return regs != 0;
        }
    return false;
}

static void attendre(uint32_t centiemes) {
    uint32_t fin = ticks + centiemes + 1;
    while ((int32_t)(fin - ticks) > 0) __asm__ volatile("sti; hlt");
}

bool e1000_init(uint8_t mac[6]) {
    if (!trouver()) return false;

    rx = kcalloc(NRX * sizeof *rx);
    tx = kcalloc(NTX * sizeof *tx);
    tampons_rx = kmalloc(NRX * TAILLE_TAMPON);
    tampons_tx = kmalloc(NTX * TAILLE_TAMPON);
    if (!rx || !tx || !tampons_rx || !tampons_tx) return false;

    ecrire(IMC, 0xFFFFFFFFu);                           /* aucune interruption */
    ecrire(CTRL, lire(CTRL) | (1u << 26));              /* réinitialisation */
    attendre(2);
    ecrire(IMC, 0xFFFFFFFFu);
    ecrire(CTRL, lire(CTRL) | (1u << 6) | (1u << 5));   /* lien actif, vitesse automatique */
    for (int i = 0; i < 128; i++) ecrire(MTA + i * 4, 0);

    uint32_t bas = lire(RAL0), haut = lire(RAH0);
    for (int i = 0; i < 4; i++) mac[i] = bas >> (i * 8);
    mac[4] = haut; mac[5] = haut >> 8;

    for (int i = 0; i < NRX; i++) rx[i].adresse = (uint32_t)(tampons_rx + i * TAILLE_TAMPON);
    ecrire(RDBAL, (uint32_t)rx);
    ecrire(RDBAH, 0);
    ecrire(RDLEN, NRX * sizeof *rx);
    ecrire(RDH, 0);
    ecrire(RDT, NRX - 1);
    ecrire(RCTL, (1u << 1) | (1u << 15) | (1u << 26));  /* actif, diffusion, retirer le CRC */

    for (int i = 0; i < NTX; i++) tx[i].etat = 1;       /* tous libres */
    ecrire(TDBAL, (uint32_t)tx);
    ecrire(TDBAH, 0);
    ecrire(TDLEN, NTX * sizeof *tx);
    ecrire(TDH, 0);
    ecrire(TDT, 0);
    ecrire(TCTL, (1u << 1) | (1u << 3) | (0x10u << 4) | (0x40u << 12));
    ecrire(TIPG, 0x0060200A);
    rx_pos = tx_pos = 0;
    return true;
}

void e1000_envoyer(const uint8_t *trame, int taille) {
    if (taille <= 0 || taille > TRAME_MAX) return;
    volatile desc_tx_t *d = &tx[tx_pos];
    for (int i = 0; i < 100000 && !(d->etat & 1); i++) {}
    uint8_t *tampon = tampons_tx + tx_pos * TAILLE_TAMPON;
    memcpy(tampon, trame, taille);
    d->adresse = (uint32_t)tampon;
    d->taille = taille;
    d->etat = 0;
    d->commande = 1 | 2 | 8;                            /* fin de trame, CRC, compte rendu */
    tx_pos = (tx_pos + 1) % NTX;
    __asm__ volatile("" ::: "memory");
    ecrire(TDT, tx_pos);
}

int e1000_recevoir(uint8_t **trame) {
    while (rx[rx_pos].etat & 1) {
        int taille = rx[rx_pos].taille;
        /* on ne garde que les trames complètes, sans erreur et de taille plausible */
        if ((rx[rx_pos].etat & 2) && !rx[rx_pos].erreurs && taille >= 14 && taille <= TRAME_MAX) {
            *trame = tampons_rx + rx_pos * TAILLE_TAMPON;
            return taille;
        }
        e1000_liberer();
    }
    return 0;
}

void e1000_liberer(void) {
    rx[rx_pos].etat = 0;
    __asm__ volatile("" ::: "memory");
    ecrire(RDT, rx_pos);
    rx_pos = (rx_pos + 1) % NRX;
}
