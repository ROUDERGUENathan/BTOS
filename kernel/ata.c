/* BTOS — disques : liste commune, et pilote ATA (IDE) en mode PIO, écrit d'après la documentation publique (OSDev, norme ATA).
 * Les deux canaux classiques (0x1F0 et 0x170), maître et esclave. Les lecteurs de CD (ATAPI) et les disques
 * SATA en mode AHCI passent par ahci.c. Les transferts se font mot par mot (16 bits) par le port
 * de données, sans interruption (bit nIEN). */
#include "disk.h"

static disk_t disks[8];
static int ndisks;

static inline void outw(uint16_t p, uint16_t v) { __asm__ volatile("outw %0,%1" :: "a"(v), "Nd"(p)); }
static inline void insw(uint16_t p, void *buf, int n) { __asm__ volatile("rep insw" : "+D"(buf), "+c"(n) : "d"(p) : "memory"); }
static inline void outsw(uint16_t p, const void *buf, int n) { __asm__ volatile("rep outsw" : "+S"(buf), "+c"(n) : "d"(p)); }

enum { R_DATA = 0, R_ERR = 1, R_COUNT = 2, R_LBA0 = 3, R_LBA1 = 4, R_LBA2 = 5, R_DRIVE = 6, R_CMD = 7 };
enum { ST_ERR = 1, ST_DRQ = 8, ST_DF = 0x20, ST_BSY = 0x80 };

static void delay400(disk_t *d) { for (int i = 0; i < 4; i++) inb(d->ctl); }

/* attend la fin de BSY ; si drq, attend aussi DRQ. Faux en cas d'erreur ou de délai dépassé */
static bool wait(disk_t *d, bool drq) {
    for (int i = 0; i < 2000000; i++) {
        uint8_t s = inb(d->io + R_CMD);
        if (s & ST_BSY) continue;
        if (s & (ST_ERR | ST_DF)) return false;
        if (!drq || (s & ST_DRQ)) return true;
    }
    return false;
}

static void probe(uint16_t io, uint16_t ctl, bool slave) {
    disk_t d = { .io = io, .ctl = ctl, .slave = slave };
    if (inb(io + R_CMD) == 0xFF) return;                      /* pas de contrôleur */
    outb(ctl, 2);                                              /* pas d'interruption */
    outb(io + R_DRIVE, 0xA0 | (slave << 4));
    delay400(&d);
    outb(io + R_COUNT, 0); outb(io + R_LBA0, 0); outb(io + R_LBA1, 0); outb(io + R_LBA2, 0);
    outb(io + R_CMD, 0xEC);                                    /* IDENTIFY */
    if (!inb(io + R_CMD)) return;                              /* rien de branché */
    for (int i = 0; i < 2000000 && (inb(io + R_CMD) & ST_BSY); i++) {}
    if (inb(io + R_LBA1) || inb(io + R_LBA2)) return;          /* ATAPI (CD) ou SATA : pas un disque ATA */
    if (!wait(&d, true)) return;
    uint16_t id[256];
    insw(io + R_DATA, id, 256);
    if (!(id[49] & (1 << 9))) return;                          /* adressage LBA obligatoire */
    for (int i = 0; i < 20; i++) { d.model[i * 2] = id[27 + i] >> 8; d.model[i * 2 + 1] = id[27 + i] & 0xFF; }
    d.model[40] = 0;
    for (int i = 39; i >= 0 && d.model[i] == ' '; i--) d.model[i] = 0;
    d.lba48 = (id[83] & (1 << 10)) != 0;
    if (d.lba48) d.sectors = (uint64_t)id[100] | (uint64_t)id[101] << 16 | (uint64_t)id[102] << 32 | (uint64_t)id[103] << 48;
    if (!d.sectors) d.sectors = (uint32_t)id[60] | (uint32_t)id[61] << 16;
    if (!d.sectors || ndisks == 8) return;
    disks[ndisks++] = d;
    kprintf("Disque : %s, %u Mo%s\n", d.model, (uint32_t)(d.sectors / 2048), d.lba48 ? " (LBA48)" : "");
}

void disk_init(void) {
    ndisks = 0;
    probe(0x1F0, 0x3F6, false);
    probe(0x1F0, 0x3F6, true);
    probe(0x170, 0x376, false);
    probe(0x170, 0x376, true);
    ndisks += ahci_init(disks + ndisks, 8 - ndisks);
    if (!ndisks) kprintf("Disque : aucun disque (IDE ou SATA/AHCI)\n");
}

int disk_count(void) { return ndisks; }
disk_t *disk_get(int i) { return i >= 0 && i < ndisks ? &disks[i] : 0; }

static bool command(disk_t *d, uint64_t lba, int count, bool write) {
    if (count < 1 || count > 256 || lba + count > d->sectors) return false;
    if (!wait(d, false)) return false;
    bool big = d->lba48 && (lba + count > 0x0FFFFFFF || count > 255);
    if (big) {
        outb(d->io + R_DRIVE, 0x40 | (d->slave << 4));
        delay400(d);
        outb(d->io + R_COUNT, (count >> 8) & 0xFF);
        outb(d->io + R_LBA0, lba >> 24); outb(d->io + R_LBA1, lba >> 32); outb(d->io + R_LBA2, lba >> 40);
        outb(d->io + R_COUNT, count & 0xFF);
        outb(d->io + R_LBA0, lba); outb(d->io + R_LBA1, lba >> 8); outb(d->io + R_LBA2, lba >> 16);
        outb(d->io + R_CMD, write ? 0x34 : 0x24);
    } else {
        if (count == 256) count = 0;
        outb(d->io + R_DRIVE, 0xE0 | (d->slave << 4) | ((lba >> 24) & 0x0F));
        delay400(d);
        outb(d->io + R_COUNT, count);
        outb(d->io + R_LBA0, lba); outb(d->io + R_LBA1, lba >> 8); outb(d->io + R_LBA2, lba >> 16);
        outb(d->io + R_CMD, write ? 0x30 : 0x20);
    }
    return true;
}

int disk_scan_usb(void) {
    int n = usb_started() ? usb_rescan(disks + ndisks, 8 - ndisks) : usb_init(disks + ndisks, 8 - ndisks);
    ndisks += n;
    return n;
}

bool disk_read(disk_t *d, uint64_t lba, int count, void *buf) {
    if (d->kind == DISK_AHCI) return ahci_rw(d, lba, count, buf, false);
    if (d->kind == DISK_USB) return usb_rw(d, lba, count, buf, false);
    if (!command(d, lba, count, false)) return false;
    uint8_t *p = buf;
    for (int i = 0; i < count; i++) {
        delay400(d);
        if (!wait(d, true)) return false;
        insw(d->io + R_DATA, p, 256);
        p += 512;
    }
    return true;
}

bool disk_write(disk_t *d, uint64_t lba, int count, const void *buf) {
    if (d->kind == DISK_AHCI) return ahci_rw(d, lba, count, (void *)buf, true);
    if (d->kind == DISK_USB) return usb_rw(d, lba, count, (void *)buf, true);
    if (!command(d, lba, count, true)) return false;
    const uint8_t *p = buf;
    for (int i = 0; i < count; i++) {
        delay400(d);
        if (!wait(d, true)) return false;
        outsw(d->io + R_DATA, p, 256);
        p += 512;
    }
    outb(d->io + R_CMD, d->lba48 ? 0xEA : 0xE7);              /* vide le cache du disque */
    return wait(d, false);
}
