/* BTOS — disques : pilote ATA (IDE) en mode PIO, système de fichiers FAT32, installation sur disque. */
#pragma once
#ifdef FAT_TEST
#include "fat_shim.h"          /* tests sur PC (tests/fat) */
#else
#include "kernel.h"
#endif

/* ---------------------------------------------------------------- ata.c */
enum { DISK_ATA, DISK_AHCI, DISK_USB };
typedef struct {
    uint8_t kind;              /* DISK_ATA (IDE, ata.c), DISK_AHCI (SATA, ahci.c) ou DISK_USB (usb.c) */
    void *port;                /* AHCI, USB : état du port ou du périphérique */
    uint16_t io, ctl;          /* IDE : ports du canal (0x1F0/0x3F6 ou 0x170/0x376) */
    bool slave, lba48;
    uint64_t sectors;          /* secteurs de 512 octets */
    char model[41];
} disk_t;

void    disk_init(void);
int     disk_count(void);
disk_t *disk_get(int i);
bool    disk_read(disk_t *d, uint64_t lba, int count, void *buf);         /* count : 1 à 256 secteurs */
bool    disk_write(disk_t *d, uint64_t lba, int count, const void *buf);

/* ---------------------------------------------------------------- ahci.c */
int  ahci_init(disk_t *out, int max);                                     /* renvoie le nombre de disques */
bool ahci_rw(disk_t *d, uint64_t lba, int count, void *buf, bool write);

/* ---------------------------------------------------------------- usb.c (xHCI + clés USB) */
int  usb_init(disk_t *out, int max);                                      /* une seule fois ; renvoie le nombre de clés */
bool usb_rw(disk_t *d, uint64_t lba, int count, void *buf, bool write);
bool usb_started(void);
int  usb_rescan(disk_t *out, int max);                                    /* périphériques branchés depuis */
void usb_poll(void);                                                      /* claviers et souris : à chaque tour */
int  disk_scan_usb(void);                                                 /* ata.c : ajoute les clés à la liste */

/* ---------------------------------------------------------------- fat.c */
typedef struct fat fat_t;
/* formate une partition en FAT32 (nom de volume « BTOS ») */
bool   fat_format(disk_t *d, uint32_t lba, uint32_t sectors);
fat_t *fat_mount(disk_t *d, uint32_t lba);
void   fat_unmount(fat_t *f);
/* chemins absolus « /Documents/note.txt » (UTF-8, casse ignorée) */
bool   fat_write(fat_t *f, const char *path, const void *data, uint32_t size);
bool   fat_mkdir(fat_t *f, const char *path);
bool   fat_remove(fat_t *f, const char *path);
uint8_t *fat_read(fat_t *f, const char *path, uint32_t *size);              /* à libérer avec kfree */
/* parcourt tous les fichiers et dossiers ; data = contenu (fichiers seulement, libéré après l'appel).
 * budget (facultatif) : nombre d'octets à lire au plus ; au-delà, data vaut 0 (fichier non lu). */
void   fat_walk(fat_t *f, void (*cb)(const char *path, bool dir, const uint8_t *data, uint32_t size, void *u), void *u, uint32_t *budget);
/* première partition FAT32 du disque (ou disque entier formaté sans table) ; 0 si aucune */
fat_t *fat_mount_any(disk_t *d, const char **why);                         /* FAT32 ou exFAT */

/* exFAT (exfat.c) : appelé par les fonctions fat_* quand le volume est en exFAT */
typedef struct exvol exvol_t;
exvol_t *ex_mount(disk_t *d, uint64_t lba);
void     ex_unmount(exvol_t *v);
bool     ex_write(exvol_t *v, const char *path, const void *data, uint32_t size);
bool     ex_mkdir(exvol_t *v, const char *path);
bool     ex_remove(exvol_t *v, const char *path);
uint8_t *ex_read(exvol_t *v, const char *path, uint32_t *size);
void     ex_walk(exvol_t *v, void (*cb)(const char *, bool, const uint8_t *, uint32_t, void *), void *u, uint32_t *budget);

/* ---------------------------------------------------------------- install.c */
void storage_init(const uint8_t *initrd, uint32_t initrd_len);   /* au démarrage : monte C:\ si BTOS est installé */
bool storage_mounted(void);
const char *storage_info(void);
bool usb_mount(char *msg, int max);                               /* démarre l'USB et ouvre la clé dans C:\USB */
bool usb_eject(char *msg, int max);                                   /* « C:\ sur le disque QEMU HARDDISK (2 Go) » */
