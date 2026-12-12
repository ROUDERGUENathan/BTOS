/* Tests de exfat.c sur PC : volume exFAT dans un fichier (avec table MBR, partition de type 0x07).
 *   test img format : formate (formateur de test ci-dessous), puis BTOS écrit, relit, supprime
 *   test img relire : BTOS relit les fichiers écrits par le pilote exFAT de Linux, puis en modifie
 * lancer.sh fait relire chaque étape par Linux et par verif.py. */
#include "disk.h"

static FILE *img;
bool disk_read(disk_t *d, uint64_t lba, int n, void *b) { (void)d; fseek(img, lba * 512, 0); return fread(b, 512, n, img) == (size_t)n; }
bool disk_write(disk_t *d, uint64_t lba, int n, const void *b) { if (lba + n > d->sectors) return false; fseek(img, lba * 512, 0); return fwrite(b, 512, n, img) == (size_t)n; }

static int fails;
#define CHECK(c, m) do { if (!(c)) { fails++; printf("ÉCHEC : %s\n", m); } } while (0)

#define PART 2048u
#define SECT (64u * 2048)                 /* 64 Mo */
#define SHIFT 3                            /* clusters de 4 Ko */

static void put16(uint8_t *p, uint16_t v) { p[0] = v; p[1] = v >> 8; }
static void put32(uint8_t *p, uint32_t v) { for (int i = 0; i < 4; i++) p[i] = v >> (8 * i); }
static void put64(uint8_t *p, uint64_t v) { put32(p, (uint32_t)v); put32(p + 4, (uint32_t)(v >> 32)); }
static void wsec(uint32_t lba, const void *b, int n) { fseek(img, (long)lba * 512, 0); fwrite(b, 512, n, img); }

/* formateur minimal d'après la spécification (sert seulement à créer un volume vierge pour les tests) */
static void mkexfat(void) {
    uint8_t s[512];
    memset(s, 0, 512);                                   /* MBR : une partition exFAT/NTFS (0x07) */
    uint8_t *e = s + 446;
    e[4] = 0x07; put32(e + 8, PART); put32(e + 12, SECT - PART);
    s[510] = 0x55; s[511] = 0xAA;
    wsec(0, s, 1);
    uint32_t vlen = SECT - PART, spc = 1 << SHIFT, fatoff = 128;
    uint32_t nclus = (vlen - 4096) / spc, fatlen = ((nclus + 2) * 4 + 511) / 512;
    uint32_t heap = 4096;                               /* FAT de 128 à … < 4096 */
    uint32_t bmbytes = (nclus + 7) / 8, bmclus = (bmbytes + spc * 512 - 1) / (spc * 512);
    /* table des majuscules compressée : a-z, à-þ (sauf ÷), ÿ */
    uint16_t up[64]; int nu = 0;
    up[nu++] = 0xFFFF; up[nu++] = 0x61;
    for (int c = 'a'; c <= 'z'; c++) up[nu++] = c - 32;
    up[nu++] = 0xFFFF; up[nu++] = 0xE0 - 0x7B;
    for (int c = 0xE0; c <= 0xFE; c++) up[nu++] = c == 0xF7 ? 0xF7 : c - 32;
    up[nu++] = 0x178;
    up[nu++] = 0xFFFF; up[nu++] = 0xFF00;
    uint32_t upsum = 0;
    for (int i = 0; i < nu * 2; i++) upsum = ((upsum & 1) ? 0x80000000u : 0) + (upsum >> 1) + ((uint8_t *)up)[i];
    uint32_t c_bm = 2, c_up = 2 + bmclus, c_root = c_up + 1;
    uint8_t region[12 * 512];
    memset(region, 0, sizeof region);
    uint8_t *b = region;
    b[0] = 0xEB; b[1] = 0x76; b[2] = 0x90; memcpy(b + 3, "EXFAT   ", 8);
    put64(b + 64, PART); put64(b + 72, vlen); put32(b + 80, fatoff); put32(b + 84, fatlen);
    put32(b + 88, heap); put32(b + 92, nclus); put32(b + 96, c_root); put32(b + 100, 0x12345678);
    put16(b + 104, 0x100); b[108] = 9; b[109] = SHIFT; b[110] = 1; b[111] = 0x80; b[112] = 0xFF;
    b[510] = 0x55; b[511] = 0xAA;
    for (int k = 1; k <= 8; k++) { region[k * 512 + 510] = 0x55; region[k * 512 + 511] = 0xAA; }
    uint32_t sum = 0;
    for (int i = 0; i < 11 * 512; i++) {
        if (i == 106 || i == 107 || i == 112) continue;
        sum = ((sum & 1) ? 0x80000000u : 0) + (sum >> 1) + region[i];
    }
    for (int i = 0; i < 128; i++) put32(region + 11 * 512 + i * 4, sum);
    wsec(PART, region, 12); wsec(PART + 12, region, 12);
    uint8_t *fat = calloc(fatlen, 512);
    put32(fat, 0xFFFFFFF8); put32(fat + 4, 0xFFFFFFFF);
    for (uint32_t c = c_bm; c < c_bm + bmclus; c++) put32(fat + c * 4, c + 1 < c_bm + bmclus ? c + 1 : 0xFFFFFFFF);
    put32(fat + c_up * 4, 0xFFFFFFFF); put32(fat + c_root * 4, 0xFFFFFFFF);
    wsec(PART + fatoff, fat, fatlen); free(fat);
    uint8_t *bm = calloc(bmclus, spc * 512);
    for (uint32_t c = 2; c <= c_root; c++) bm[(c - 2) / 8] |= 1 << ((c - 2) % 8);
    wsec(PART + heap, bm, bmclus * spc); free(bm);
    uint8_t *cl = calloc(spc, 512);
    memcpy(cl, up, nu * 2);
    wsec(PART + heap + (c_up - 2) * spc, cl, spc);
    memset(cl, 0, spc * 512);
    cl[0] = 0x83;                                        /* nom du volume (vide) */
    cl[32] = 0x81; put32(cl + 32 + 20, c_bm); put64(cl + 32 + 24, bmbytes);
    cl[64] = 0x82; put32(cl + 64 + 4, upsum); put32(cl + 64 + 20, c_up); put64(cl + 64 + 24, nu * 2);
    wsec(PART + heap + (c_root - 2) * spc, cl, spc); free(cl);
    fflush(img);
}

static void lister(const char *path, bool dir, const uint8_t *data, uint32_t size, void *u) {
    (void)data; (*(int *)u)++;
    printf("  %s %s (%u)\n", dir ? "[d]" : "   ", path, size);
}

static uint8_t big[300000];

static void lit(fat_t *f, const char *p, const void *want, uint32_t n, const char *m) {
    uint32_t sz = 0; uint8_t *r = fat_read(f, p, &sz);
    CHECK(r && sz == n && !memcmp(r, want, n), m);
    free(r);
}

int main(int argc, char **argv) {
    if (argc < 3) return 2;
    img = fopen(argv[1], "r+b");
    disk_t d = { .sectors = SECT };
    for (int i = 0; i < 300000; i++) big[i] = (i * 7 + i / 513) & 255;
    bool fmt = !strcmp(argv[2], "format");
    if (fmt) mkexfat();
    const char *why = 0;
    fat_t *f = fat_mount_any(&d, &why);
    CHECK(f, "montage exFAT");
    if (!f) { printf("%s\n", why ? why : "?"); return 1; }
    if (fmt) {
        const char *txt = "Bonjour depuis BTOS !\n";
        CHECK(fat_write(f, "/Lisez-moi.txt", txt, strlen(txt)), "écriture simple");
        CHECK(fat_mkdir(f, "/Documents/Photos de vacances"), "dossiers imbriqués");
        CHECK(fat_write(f, "/Documents/Été à la plage.txt", "soleil", 6), "nom accentué");
        CHECK(fat_write(f, "/Documents/un nom de fichier vraiment très long pour tester les entrées de nom exFAT.md", "x", 1), "nom long");
        CHECK(fat_write(f, "/Documents/gros.bin", big, 300000), "gros fichier");
        CHECK(fat_write(f, "/Documents/moyen.bin", big, 300000), "fichier remplacé ensuite");
        CHECK(fat_write(f, "/Documents/moyen.bin", big, 5000), "réécriture plus petite");
        CHECK(fat_write(f, "/vide.txt", "", 0), "fichier vide");
        for (int i = 0; i < 300; i++) {                  /* le dossier grandit sur plusieurs clusters */
            char n[64]; snprintf(n, sizeof n, "/Beaucoup/fichier numéro %03d.txt", i);
            CHECK(fat_write(f, n, n, strlen(n)), "beaucoup de fichiers");
        }
        CHECK(fat_write(f, "/Temp/a/b/c.txt", "c", 1), "dossier à supprimer");
        CHECK(fat_remove(f, "/Temp"), "suppression récursive");
        CHECK(fat_remove(f, "/Beaucoup/fichier numéro 007.txt"), "suppression d'un fichier");
        lit(f, "/DOCUMENTS/ÉTÉ À LA PLAGE.TXT", "soleil", 6, "casse ignorée (table des majuscules du volume)");
        lit(f, "/Documents/gros.bin", big, 300000, "relecture du gros fichier");
        lit(f, "/Documents/moyen.bin", big, 5000, "relecture après réécriture");
        uint32_t sz; uint8_t *r = fat_read(f, "/Temp/a/b/c.txt", &sz);
        CHECK(!r, "fichier supprimé introuvable");
        CHECK(!fat_write(f, "/Documents", "x", 1), "un dossier ne devient pas un fichier");
    } else {
        lit(f, "/Linux/écrit par Linux.txt", "bonjour de linux\n", 17, "fichier écrit par Linux");
        uint8_t *lb = malloc(1000000);
        for (int i = 0; i < 1000000; i++) lb[i] = (i * 13 + i / 777) & 255;
        lit(f, "/Linux/gros linux.bin", lb, 1000000, "gros fichier écrit par Linux (contigu, sans chaîne FAT)");
        free(lb);
        lit(f, "/Linux/Sous dossier/Un nom vraiment très très long écrit par le pilote exFAT de Linux.txt", "long\n", 5, "nom long écrit par Linux");
        uint32_t sz; uint8_t *r = fat_read(f, "/Lisez-moi.txt", &sz);
        CHECK(!r, "fichier supprimé par Linux");
        CHECK(fat_write(f, "/Linux/Sous dossier/ajout BTOS.txt", "ajout", 5), "écriture dans un dossier créé par Linux");
        for (int i = 0; i < 200; i++) {                  /* agrandit un dossier contigu créé par Linux */
            char n[80]; snprintf(n, sizeof n, "/Linux/Sous dossier/f%03d.txt", i);
            CHECK(fat_write(f, n, n, strlen(n)), "agrandir un dossier de Linux");
        }
        CHECK(fat_write(f, "/Linux/écrit par Linux.txt", "remplacé par BTOS", strlen("remplacé par BTOS")), "réécriture d'un fichier de Linux");
        CHECK(fat_remove(f, "/Linux/gros linux.bin"), "suppression d'un fichier contigu");
        lit(f, "/linux/sous dossier/F150.TXT", "/Linux/Sous dossier/f150.txt", 28, "relecture après agrandissement");
    }
    int n = 0;
    fat_walk(f, lister, &n, 0);
    printf("%d fichiers et dossiers\n", n);
    fat_unmount(f);
    fclose(img);
    printf(fails ? "%d échec(s)\n" : "BTOS : tous les tests passent\n", fails);
    return fails ? 1 : 0;
}
