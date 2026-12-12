/* BTOS — installation sur disque et disque C:\ permanent.
 * Organisation d'un disque où BTOS est installé (secteurs de 512 octets) :
 *   0          MBR : chargeur (boot/mbr.asm) + table des partitions
 *   1          table de démarrage de BTOS (« BTOSBOOT » : où sont le noyau et l'archive, résolution)
 *   2..62      deuxième étage du chargeur (boot/etape2.asm)
 *   64..       noyau (fichier ELF), puis archive des fichiers système (initrd)
 *   32768..fin partition FAT32 « BTOS » : le disque C:\ (lisible aussi par Windows et Linux)
 * Au démarrage, les fichiers de la partition sont chargés en mémoire par-dessus ceux de l'archive, puis
 * chaque modification (enregistrer, supprimer, créer un dossier) est aussi écrite sur le disque.
 * Le dossier \Systeme reste celui de l'archive (il est remplacé à chaque installation). */
#include "wm.h"
#include "vfs.h"
#include "disk.h"

#define PART_LBA 32768u                 /* 16 Mo réservés au chargeur, au noyau et à l'archive */

static fat_t *store;
static disk_t *store_disk;
static char info[160] = "C:\\ est en mémoire seulement (rien n'est gardé à l'extinction)";
static const uint8_t *initrd_data;
static uint32_t initrd_size;

static uint32_t rd32(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }
static void wr32(uint8_t *p, uint32_t v) { p[0] = v; p[1] = v >> 8; p[2] = v >> 16; p[3] = v >> 24; }

static bool is_system(const char *p) { return !strnicmp(p, "/Systeme", 8) && (!p[8] || p[8] == '/'); }

/* ---------------------------------------------------------------- C:\ sur le disque */
static bool report(bool ok, const char *path) {
    if (!ok) {
        char t[200]; snprintf(t, sizeof t, "Erreur : %s n'a pas pu être enregistré sur le disque.", vfs_basename(path));
        wm_notify(t);
    }
    return ok;
}
/* C:\USB est la clé USB ; le reste de C:\ (sauf \Systeme) est le disque où BTOS est installé */
static fat_t *usb_fat;
static disk_t *usb_disk;
static bool loading;                 /* chargement en mémoire : rien à réécrire sur le disque */

static bool is_usb(const char *p) { return !strnicmp(p, "/USB", 4) && (!p[4] || p[4] == '/'); }

/* volume et chemin sur ce volume (0 : rien à écrire) */
static fat_t *route(const char *path, const char **sub) {
    if (loading) return 0;
    if (is_usb(path)) { *sub = path[4] ? path + 4 : "/"; return usb_fat; }
    if (is_system(path)) return 0;
    *sub = path;
    return store;
}
static bool st_write(const char *path, const void *data, uint32_t size) {
    const char *s; fat_t *f = route(path, &s);
    return !f || report(fat_write(f, s, data, size), path);
}
static bool st_remove(const char *path) {
    const char *s; fat_t *f = route(path, &s);
    if (f && !strcmp(s, "/")) return true;            /* on ne vide jamais toute la clé d'un coup */
    return !f || report(fat_remove(f, s), path);
}
static bool st_mkdir(const char *path) {
    const char *s; fat_t *f = route(path, &s);
    return !f || !strcmp(s, "/") || report(fat_mkdir(f, s), path);
}
static const vfs_store_t ops = { st_write, st_remove, st_mkdir };

typedef struct { const char *prefix; int n, skipped; } load_t;

static void load_cb(const char *path, bool dir, const uint8_t *data, uint32_t size, void *u) {
    load_t *l = u;
    (void)size;
    if (!*l->prefix && (is_system(path) || is_usb(path))) return;
    char full[300];
    snprintf(full, sizeof full, "%s%s", l->prefix, path);
    if (strlen(full) >= sizeof ((vfs_file_t *)0)->name) { l->skipped++; return; }   /* le nom serait tronqué */
    bool ok = dir ? vfs_mkdir(full) : data && vfs_write(full, data, size);
    if (ok) l->n++; else l->skipped++;
}

static void size_text(uint64_t sectors, char *out, int max) {
    uint32_t mo = (uint32_t)(sectors / 2048);
    if (mo >= 1024) snprintf(out, max, "%u,%u Go", mo / 1024, (mo % 1024) * 10 / 1024);
    else snprintf(out, max, "%u Mo", mo);
}

/* BTOS est-il installé sur ce disque ? (renvoie le début de la partition C:\) */
static bool btos_disk(disk_t *d, uint32_t *part) {
    uint8_t b[512];
    if (!disk_read(d, 1, 1, b) || memcmp(b, "BTOSBOOT", 8)) return false;
    if (!disk_read(d, 0, 1, b) || b[510] != 0x55 || b[511] != 0xAA) return false;
    for (int i = 0; i < 4; i++) {
        const uint8_t *e = b + 446 + i * 16;
        if (e[4] == 0x0C || e[4] == 0x0B) { *part = rd32(e + 8); return true; }
    }
    return false;
}

static void use_store(disk_t *d, fat_t *f) {
    store = f; store_disk = d;
    vfs_set_store(&ops);
    char sz[24]; size_text(d->sectors, sz, sizeof sz);
    snprintf(info, sizeof info, "C:\\ est enregistré sur le disque %s (%s)", d->model, sz);
}

void storage_init(const uint8_t *initrd, uint32_t len) {
    initrd_data = initrd; initrd_size = len;
    disk_init();
    for (int i = 0; i < disk_count(); i++) {
        disk_t *d = disk_get(i);
        uint32_t part;
        if (!btos_disk(d, &part)) continue;
        fat_t *f = fat_mount(d, part);
        if (!f) continue;
        load_t l = { "", 0, 0 };
        loading = true;
        fat_walk(f, load_cb, &l, 0);
        loading = false;
        use_store(d, f);
        kprintf("Disque : C:\\ chargé depuis %s (%d fichiers et dossiers)\n", d->model, l.n);
        return;
    }
}

bool storage_mounted(void) { return store != 0; }

/* ---------------------------------------------------------------- clé USB dans C:\USB */
#define USB_BUDGET (96u << 20)        /* au plus 96 Mo de fichiers chargés en mémoire */

bool usb_mount(char *msg, int max) {
    if (usb_fat) { snprintf(msg, max, "La clé %s est déjà ouverte dans C:\\USB.", usb_disk->model); return true; }
    disk_scan_usb();                      /* clés branchées depuis le démarrage */
    for (int i = 0; i < disk_count(); i++) {
        disk_t *d = disk_get(i);
        if (d->kind != DISK_USB) continue;
        const char *why;
        fat_t *f = fat_mount_any(d, &why);
        if (!f) { snprintf(msg, max, "La clé %s est %s.", d->model, why); return false; }
        uint32_t budget = USB_BUDGET;
        load_t l = { "/USB", 0, 0 };
        loading = true;
        vfs_mkdir("/USB");
        fat_walk(f, load_cb, &l, &budget);
        loading = false;
        usb_fat = f; usb_disk = d;
        vfs_set_store(&ops);
        char sz[24]; size_text(d->sectors, sz, sizeof sz);
        int k = snprintf(msg, max, "Clé %s (%s) ouverte dans C:\\USB : %d fichiers et dossiers.", d->model, sz, l.n);
        if (l.skipped) snprintf(msg + k, max - k, " %d fichier(s) trop gros ou trop nombreux non affichés.", l.skipped);
        return true;
    }
    snprintf(msg, max, usb_started() && disk_count() ? "Aucune clé USB trouvée (voir le journal pour le détail)." : "Aucune clé USB trouvée.");
    return false;
}

bool usb_eject(char *msg, int max) {
    if (!usb_fat) { snprintf(msg, max, "Aucune clé USB n'est ouverte."); return false; }
    fat_unmount(usb_fat);                 /* écrit ce qui reste en attente */
    usb_fat = 0;
    loading = true;
    vfs_remove("/USB");                   /* retire C:\USB de la mémoire, sans toucher à la clé */
    loading = false;
    snprintf(msg, max, "La clé %s peut être retirée.", usb_disk->model);
    usb_disk = 0;
    return true;
}
const char *storage_info(void) { return info; }

/* ---------------------------------------------------------------- installateur */
enum { S_CHOOSE, S_RUN, S_DONE, S_FAIL };
static struct { int state, pct; char step[160]; window_t *win; } ins;

static void progress(const char *text, int pct) {
    strncpy(ins.step, text, sizeof ins.step - 1);
    ins.pct = pct;
    kprintf("Installation : %u%% a %u ms : %s\n", pct, ticks * 10, text);
    wm_dirty();
    wm_pump();
}

static bool fail(const char *why) {
    strncpy(ins.step, why, sizeof ins.step - 1);
    ins.state = S_FAIL;
    wm_dirty();
    return false;
}

/* écrit un fichier sur des secteurs consécutifs (avec la progression entre pmin et pmax) */
static bool write_blob(disk_t *d, uint32_t lba, const uint8_t *data, uint32_t len, const char *what, int pmin, int pmax) {
    uint8_t *buf = kmalloc(128 * 512);
    for (uint32_t off = 0; off < len; off += 128 * 512) {
        uint32_t n = len - off < 128 * 512 ? len - off : 128 * 512;
        memset(buf, 0, 128 * 512);
        memcpy(buf, data + off, n);
        if (!disk_write(d, lba + off / 512, (n + 511) / 512, buf)) { kfree(buf); return false; }
        char t[160]; snprintf(t, sizeof t, "%s (%u Ko sur %u)", what, (off + n) / 1024, len / 1024);
        progress(t, pmin + (int)((uint64_t)(pmax - pmin) * (off + n) / len));
    }
    kfree(buf);
    return true;
}

static bool install(disk_t *d) {
    vfs_file_t *mbr = vfs_find("/Systeme/demarrage/mbr.bin");
    vfs_file_t *st2 = vfs_find("/Systeme/demarrage/etape2.bin");
    vfs_file_t *ker = vfs_find("/Systeme/noyau.elf");
    if (!mbr || !st2 || !ker || mbr->size < 440 || !initrd_data) return fail("Fichiers d'installation absents de \\Systeme.");
    if (st2->size > 61 * 512) return fail("Le chargeur de démarrage est trop gros.");
    if (d->sectors < PART_LBA + 140000) return fail("Disque trop petit (il faut au moins 100 Mo).");
    uint32_t klba = 64, ilba = klba + (ker->size + 511) / 512 + 8;
    if (ilba + (initrd_size + 511) / 512 > PART_LBA) return fail("Le système est trop gros pour la zone de démarrage.");
    uint64_t ps = d->sectors - PART_LBA;
    uint32_t parts = ps > 0xFFFFFFF0ull ? 0xFFFFFFF0u : (uint32_t)ps;

    if (store_disk == d) {
        vfs_set_store(0); fat_unmount(store); store = 0; store_disk = 0;
        strcpy(info, "C:\\ est en mémoire seulement (installation en cours ou échouée)");
    }

    /* 1. chargeur, noyau, archive */
    progress("Écriture du chargeur de démarrage...", 2);
    uint8_t *buf = kcalloc(62 * 512);
    memcpy(buf, "BTOSBOOT", 8);
    wr32(buf + 8, 1); wr32(buf + 12, klba); wr32(buf + 16, ker->size);
    wr32(buf + 20, ilba); wr32(buf + 24, initrd_size);
    wr32(buf + 28, screen.w); wr32(buf + 32, screen.h);            /* la résolution actuelle sera gardée */
    memcpy(buf + 512, st2->data, st2->size);
    bool ok = disk_write(d, 1, 62, buf);
    kfree(buf);
    if (!ok) return fail("Erreur d'écriture sur le disque (chargeur).");
    if (!write_blob(d, klba, ker->data, ker->size, "Copie du noyau", 5, 25)) return fail("Erreur d'écriture sur le disque (noyau).");
    if (!write_blob(d, ilba, initrd_data, initrd_size, "Copie des fichiers système", 25, 35)) return fail("Erreur d'écriture sur le disque (système).");

    /* 2. partition C:\ en FAT32 */
    progress("Formatage de C:\\ en FAT32...", 38);
    if (!fat_format(d, PART_LBA, parts)) return fail("Le formatage FAT32 a échoué.");
    fat_t *f = fat_mount(d, PART_LBA);
    if (!f) return fail("La nouvelle partition est illisible.");

    /* 3. copie de C:\ (les fichiers actuels, modifications comprises) */
    int n = vfs_count(), done = 0;
    for (int i = 0; i < n; i++) {
        vfs_file_t *v = vfs_get(i);
        if (is_system(v->name)) continue;
        bool k = v->is_dir ? fat_mkdir(f, v->name) : fat_write(f, v->name, v->data, v->size);
        if (!k) { fat_unmount(f); char t[200]; snprintf(t, sizeof t, "Impossible de copier %s.", v->name); return fail(t); }
        char t[160]; snprintf(t, sizeof t, "Copie de C:\\ : %s", vfs_basename(v->name));
        progress(t, 45 + 50 * ++done / (n ? n : 1));
    }

    /* 4. MBR en dernier : le disque ne devient démarrable que si tout le reste est en place */
    progress("Écriture de la table des partitions...", 97);
    uint8_t m[512];
    memset(m, 0, 512);
    memcpy(m, mbr->data, 440);
    wr32(m + 440, 0x4254u << 16 | (ticks & 0xFFFF));                   /* signature du disque */
    uint8_t *e = m + 446;
    e[0] = 0x80; e[1] = 0xFE; e[2] = 0xFF; e[3] = 0xFF;                 /* démarrable ; CHS : « voir LBA » */
    e[4] = 0x0C; e[5] = 0xFE; e[6] = 0xFF; e[7] = 0xFF;                 /* FAT32 (LBA) */
    wr32(e + 8, PART_LBA); wr32(e + 12, parts);
    m[510] = 0x55; m[511] = 0xAA;
    if (!disk_write(d, 0, 1, m)) { fat_unmount(f); return fail("Erreur d'écriture sur le disque (MBR)."); }

    use_store(d, f);                                                    /* C:\ est désormais enregistré */
    progress("Installation terminée.", 100);
    ins.state = S_DONE;
    return true;
}

/* ---------------------------------------------------------------- fenêtre */
static const uint32_t TXT = RGB(20, 24, 40), DIM = RGBA(20, 24, 40, 160), ACC = RGB(80, 120, 255);

static rect_t disk_btn(rect_t c, int i) { return (rect_t){ c.x + c.w - 170, c.y + 142 + i * 74 + 18, 150, 34 }; }
static rect_t main_btn(rect_t c) { return (rect_t){ c.x + (c.w - 180) / 2, c.y + 210, 180, 38 }; }

static void btn(surface_t *s, rect_t r, const char *label, uint32_t bg, uint32_t fg) {
    fill_round(s, r.x, r.y, r.w, r.h, 10, bg);
    draw_text_center(s, font_bold, r, label, fg);
}

/* disques proposés : pas les clés USB (BTOS ne sait pas encore garder C:\ sur une clé au démarrage) */
static int inst_count(void) {
    int n = 0;
    for (int i = 0; i < disk_count(); i++) if (disk_get(i)->kind != DISK_USB) n++;
    return n;
}
static disk_t *inst_disk(int j) {
    for (int i = 0; i < disk_count(); i++) if (disk_get(i)->kind != DISK_USB && !j--) return disk_get(i);
    return 0;
}

static void inst_paint(window_t *w, surface_t *s, rect_t c) {
    (void)w;
    fill_round(s, c.x, c.y, c.w, c.h, 10, RGBA(255, 255, 255, 150));
    draw_icon(s, ICON_DISK, c.x + 20, c.y + 18, 48);
    draw_text(s, font_h2, c.x + 82, c.y + 20, "Installer BTOS sur un disque", TXT);
    draw_text(s, font_ui, c.x + 82, c.y + 50, "BTOS démarrera ensuite sans CD, et vos fichiers seront gardés.", DIM);
    if (ins.state == S_RUN || ins.state == S_DONE || ins.state == S_FAIL) {
        rect_t bar = { c.x + 30, c.y + 120, c.w - 60, 14 };
        fill_round(s, bar.x, bar.y, bar.w, bar.h, 7, RGBA(20, 24, 40, 30));
        fill_round(s, bar.x, bar.y, bar.w * ins.pct / 100 > 14 ? bar.w * ins.pct / 100 : 14, bar.h, 7, ins.state == S_FAIL ? RGB(210, 60, 70) : ACC);
        draw_text_center(s, font_ui, (rect_t){ c.x, c.y + 146, c.w, 22 }, ins.step, ins.state == S_FAIL ? RGB(190, 40, 60) : TXT);
        if (ins.state == S_DONE) {
            draw_text_center(s, font_ui, (rect_t){ c.x, c.y + 176, c.w, 22 }, "Retirez le CD (ou l'image ISO), puis redémarrez sur le disque.", DIM);
            btn(s, main_btn(c), "Redémarrer", ACC, RGB(255, 255, 255));
        } else if (ins.state == S_FAIL) btn(s, main_btn(c), "Retour", RGBA(255, 255, 255, 200), TXT);
        return;
    }
    fill_round(s, c.x + 20, c.y + 80, c.w - 40, 46, 10, RGBA(255, 200, 80, 70));
    draw_text(s, font_ui, c.x + 32, c.y + 86, "Attention : tout le contenu du disque choisi sera effacé.", TXT);
    draw_text(s, font_ui, c.x + 32, c.y + 104, "Démarrage BIOS (« Legacy ») ; disques IDE ou SATA (AHCI). Pas encore d'UEFI.", DIM);
    if (!inst_count()) {
        draw_text(s, font_ui, c.x + 30, c.y + 150, "Aucun disque compatible n'a été trouvé.", TXT);
        draw_text(s, font_ui, c.x + 30, c.y + 172, "Dans QEMU : ajoutez un disque avec -hda disque.img (voir le Lisez-moi).", DIM);
        draw_text(s, font_ui, c.x + 30, c.y + 194, "Les disques NVMe ne sont pas encore pris en charge (clés USB : pas encore démarrables).", DIM);
        return;
    }
    for (int i = 0; i < inst_count(); i++) {
        disk_t *d = inst_disk(i);
        rect_t r = { c.x + 20, c.y + 142 + i * 74, c.w - 40, 66 };
        fill_round(s, r.x, r.y, r.w, r.h, 12, RGBA(255, 255, 255, 190));
        draw_icon(s, ICON_DISK, r.x + 12, r.y + 13, 40);
        char sz[24], t[120]; size_text(d->sectors, sz, sizeof sz);
        snprintf(t, sizeof t, "%s", d->model[0] ? d->model : "Disque sans nom");
        draw_text(s, font_bold, r.x + 64, r.y + 14, t, TXT);
        uint32_t part;
        snprintf(t, sizeof t, "%s%s", sz, btos_disk(d, &part) ? "  -  BTOS est déjà installé" : "");
        draw_text(s, font_ui, r.x + 64, r.y + 36, t, DIM);
        btn(s, disk_btn(c, i), "Installer ici", ACC, RGB(255, 255, 255));
    }
}

static void inst_mouse(window_t *w, int ev, int x, int y) {
    if (ev != EV_DOWN || ins.state == S_RUN) return;
    rect_t c = wm_client(w); c.x = c.y = 0;
    rect_t r = main_btn(c);
    bool on_main = x >= r.x && y >= r.y && x < r.x + r.w && y < r.y + r.h;
    if (ins.state == S_DONE) { if (on_main) reboot(); return; }
    if (ins.state == S_FAIL) { if (on_main) { ins.state = S_CHOOSE; wm_dirty(); } return; }
    for (int i = 0; i < inst_count(); i++) {
        r = disk_btn(c, i);
        if (x < r.x || y < r.y || x >= r.x + r.w || y >= r.y + r.h) continue;
        disk_t *d = inst_disk(i);
        char sz[24], q[300]; size_text(d->sectors, sz, sizeof sz);
        snprintf(q, sizeof q, "Tout le contenu du disque « %s » (%s) sera effacé définitivement, puis BTOS y sera installé. Continuer ?",
                 d->model[0] ? d->model : "sans nom", sz);
        if (!wm_confirm("Installer BTOS", q)) return;
        ins.state = S_RUN; ins.pct = 0;
        install(d);
        wm_dirty();
        return;
    }
}

window_t *app_installer(void) {
    if (ins.win && wm_alive(ins.win)) return ins.win;
    if (ins.state != S_RUN) ins.state = S_CHOOSE;
    window_t *w = wm_open("Installer BTOS", ICON_DISK, 600, 150 + (inst_count() > 1 ? inst_count() : 1) * 74 + 60);
    w->paint = inst_paint; w->mouse = inst_mouse;
    w->resizable = false;
    ins.win = w;
    return w;
}
