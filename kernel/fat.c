/* BTOS — système de fichiers FAT32 écrit de zéro (les volumes exFAT sont confiés à exfat.c), d'après la spécification publique de Microsoft (« FAT32 File
 * System Specification »). Lecture, écriture, dossiers, noms longs (LFN, UTF-16) et formatage.
 * Organisation d'une partition FAT32 : secteur de démarrage (paramètres), deux copies de la table FAT
 * (pour chaque « cluster » : le suivant du fichier, 0 = libre, >= 0x0FFFFFF8 = fin), puis les clusters
 * de données. Un dossier est un fichier fait d'entrées de 32 octets ; les noms longs sont rangés dans
 * des entrées spéciales placées juste avant l'entrée « courte » (nom 8.3). */
#include "disk.h"

#define EOC 0x0FFFFFF8u
#define ATTR_DIR 0x10
#define ATTR_LFN 0x0F

struct fat {
    disk_t *d;
    uint32_t lba, spc, reserved, nfats, fatsz, root, data, nclus, cbytes;
    uint8_t fbuf[512]; uint32_t fsec; bool fdirty, fvalid;   /* un secteur de la table FAT en cache */
    uint32_t hint;                                            /* où chercher un cluster libre */
    uint32_t fsinfo, nfree; bool info_dirty;                  /* secteur FSInfo : clusters libres */
    exvol_t *ex;                                              /* volume exFAT (exfat.c) au lieu de FAT32 */
};

static uint16_t le16(const uint8_t *p) { return p[0] | p[1] << 8; }
static uint32_t le32(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }
static void w16(uint8_t *p, uint16_t v) { p[0] = v; p[1] = v >> 8; }
static void w32(uint8_t *p, uint32_t v) { p[0] = v; p[1] = v >> 8; p[2] = v >> 16; p[3] = v >> 24; }

static bool rd(fat_t *f, uint32_t rel, int n, void *b) { return disk_read(f->d, (uint64_t)f->lba + rel, n, b); }
static bool wr(fat_t *f, uint32_t rel, int n, const void *b) { return disk_write(f->d, (uint64_t)f->lba + rel, n, b); }
static uint32_t clus_sec(fat_t *f, uint32_t c) { return f->data + (c - 2) * f->spc; }

/* ================================================================ table FAT */
static bool fat_flush(fat_t *f) {
    if (f->info_dirty && f->fsinfo) {                         /* compteur de place libre (lu par Windows) */
        uint8_t b[512];
        if (rd(f, f->fsinfo, 1, b) && le32(b) == 0x41615252) {
            w32(b + 488, f->nfree); w32(b + 492, f->hint);
            wr(f, f->fsinfo, 1, b);
        }
        f->info_dirty = false;
    }
    if (!f->fdirty) return true;
    for (uint32_t k = 0; k < f->nfats; k++) if (!wr(f, f->reserved + k * f->fatsz + f->fsec, 1, f->fbuf)) return false;
    f->fdirty = false;
    return true;
}

static bool fat_load(fat_t *f, uint32_t sec) {
    if (f->fvalid && sec == f->fsec) return true;
    if (!fat_flush(f)) return false;
    if (!rd(f, f->reserved + sec, 1, f->fbuf)) { f->fvalid = false; return false; }
    f->fsec = sec; f->fvalid = true;
    return true;
}

static uint32_t fget(fat_t *f, uint32_t n) {
    if (!fat_load(f, n / 128)) return EOC;
    return le32(f->fbuf + (n % 128) * 4) & 0x0FFFFFFF;
}

static void fset(fat_t *f, uint32_t n, uint32_t v) {
    if (!fat_load(f, n / 128)) return;
    uint8_t *p = f->fbuf + (n % 128) * 4;
    w32(p, (le32(p) & 0xF0000000u) | (v & 0x0FFFFFFF));
    f->fdirty = true;
}

static bool valid(fat_t *f, uint32_t c) { return c >= 2 && c < f->nclus + 2; }

/* réserve un cluster libre et l'accroche après prev (0 = début de chaîne) ; 0 si le disque est plein */
static uint32_t alloc(fat_t *f, uint32_t prev) {
    for (uint32_t k = 0; k < f->nclus; k++) {
        uint32_t c = 2 + (f->hint - 2 + k) % f->nclus;
        if (fget(f, c) == 0) {
            fset(f, c, 0x0FFFFFFF);
            if (prev) fset(f, prev, c);
            if (f->nfree != 0xFFFFFFFF) { f->nfree--; f->info_dirty = true; }
            f->hint = c + 1 >= f->nclus + 2 ? 2 : c + 1;
            return c;
        }
    }
    return 0;
}

static void free_chain(fat_t *f, uint32_t c) {
    for (int guard = 0; valid(f, c) && guard < 0x1000000; guard++) {
        uint32_t n = fget(f, c);
        fset(f, c, 0);
        if (f->nfree != 0xFFFFFFFF) { f->nfree++; f->info_dirty = true; }
        c = n;
    }
}

static bool zero_cluster(fat_t *f, uint32_t c) {
    uint8_t *z = kcalloc(f->cbytes);
    bool ok = wr(f, clus_sec(f, c), f->spc, z);
    kfree(z);
    return ok;
}

/* ================================================================ dossiers */
typedef struct { uint32_t *clus; int nclus; uint8_t *buf; int nent; } dir_t;

static void dir_free(dir_t *d) { if (d->clus) kfree(d->clus); if (d->buf) kfree(d->buf); d->clus = 0; d->buf = 0; }

static bool dir_load(fat_t *f, uint32_t first, dir_t *d) {
    memset(d, 0, sizeof *d);
    int cap = 16, max = (int)((4u << 20) / f->cbytes);   /* un dossier FAT32 ne dépasse pas 2 Mo */
    d->clus = kmalloc(cap * sizeof *d->clus);
    if (!d->clus) return false;
    for (uint32_t c = first; valid(f, c); c = fget(f, c)) {
        if (d->nclus >= max) { dir_free(d); return false; }  /* chaîne qui boucle */
        if (d->nclus == cap) {
            uint32_t *n = kmalloc(cap * 2 * sizeof *n);
            if (!n) { dir_free(d); return false; }
            memcpy(n, d->clus, cap * sizeof *n); kfree(d->clus); d->clus = n; cap *= 2;
        }
        d->clus[d->nclus++] = c;
    }
    if (!d->nclus) { dir_free(d); return false; }
    d->buf = kmalloc(d->nclus * f->cbytes);
    if (!d->buf) { dir_free(d); return false; }
    for (int i = 0; i < d->nclus; i++)
        if (!rd(f, clus_sec(f, d->clus[i]), f->spc, d->buf + i * f->cbytes)) { dir_free(d); return false; }
    d->nent = d->nclus * f->cbytes / 32;
    return true;
}

static bool dir_save(fat_t *f, dir_t *d) {
    for (int i = 0; i < d->nclus; i++) if (!wr(f, clus_sec(f, d->clus[i]), f->spc, d->buf + i * f->cbytes)) return false;
    return true;
}

/* ajoute un cluster vide à la fin du dossier */
static bool dir_grow(fat_t *f, dir_t *d) {
    uint32_t c = alloc(f, d->clus[d->nclus - 1]);
    if (!c || !zero_cluster(f, c)) return false;
    uint32_t *nc = kmalloc((d->nclus + 1) * sizeof *nc);
    memcpy(nc, d->clus, d->nclus * sizeof *nc); kfree(d->clus); d->clus = nc;
    uint8_t *nb = kmalloc((d->nclus + 1) * f->cbytes);
    memcpy(nb, d->buf, d->nclus * f->cbytes);
    memset(nb + d->nclus * f->cbytes, 0, f->cbytes);
    kfree(d->buf); d->buf = nb;
    d->clus[d->nclus++] = c;
    d->nent = d->nclus * f->cbytes / 32;
    return true;
}

typedef struct { char name[260]; int first, idx; uint8_t *e; } ent_t;

static uint8_t lfn_sum(const uint8_t *s) {
    uint8_t sum = 0;
    for (int i = 0; i < 11; i++) sum = ((sum & 1) << 7) + (sum >> 1) + s[i];
    return sum;
}

static const uint8_t lfn_off[13] = { 1, 3, 5, 7, 9, 14, 16, 18, 20, 22, 24, 28, 30 };

static int put_utf8(char *o, int n, int max, uint32_t c) {
    if (c < 0x80) { if (n < max) o[n++] = c; }
    else if (c < 0x800) { if (n + 1 < max) { o[n++] = 0xC0 | (c >> 6); o[n++] = 0x80 | (c & 0x3F); } }
    else if (n + 2 < max) { o[n++] = 0xE0 | (c >> 12); o[n++] = 0x80 | ((c >> 6) & 0x3F); o[n++] = 0x80 | (c & 0x3F); }
    return n;
}

/* entrée suivante du dossier (en sautant « . », « .. », les entrées effacées et le nom du volume) */
static bool dir_next(dir_t *d, int *pos, ent_t *out) {
    uint16_t u[264]; int start = -1, total = 0; uint8_t sum = 0;
    for (; *pos < d->nent; (*pos)++) {
        uint8_t *e = d->buf + *pos * 32;
        if (e[0] == 0) return false;
        if (e[0] == 0xE5) { start = -1; continue; }
        if (e[11] == ATTR_LFN) {
            int ord = e[0] & 0x3F;
            if (e[0] & 0x40) { memset(u, 0, sizeof u); start = *pos; total = ord; sum = e[13]; }
            if (start < 0 || ord < 1 || ord > 20 || e[13] != sum) { start = -1; continue; }
            for (int k = 0; k < 13; k++) u[(ord - 1) * 13 + k] = le16(e + lfn_off[k]);
            continue;
        }
        if (e[11] & 0x08) { start = -1; continue; }
        if (e[0] == '.' && (e[1] == ' ' || (e[1] == '.' && e[2] == ' '))) { start = -1; continue; }
        int n = 0;
        if (start >= 0 && lfn_sum(e) == sum) {
            for (int k = 0; k < total * 13 && u[k] && u[k] != 0xFFFF; k++) n = put_utf8(out->name, n, 255, u[k]);
            out->first = start;
        } else {
            bool lb = e[12] & 0x08, le = e[12] & 0x10;          /* minuscules (convention de Windows NT) */
            for (int k = 0; k < 8 && e[k] != ' '; k++) out->name[n++] = lb && e[k] >= 'A' && e[k] <= 'Z' ? e[k] + 32 : (e[k] == 0x05 ? 0xE5 : e[k]);
            if (e[8] != ' ') {
                out->name[n++] = '.';
                for (int k = 8; k < 11 && e[k] != ' '; k++) out->name[n++] = le && e[k] >= 'A' && e[k] <= 'Z' ? e[k] + 32 : e[k];
            }
            out->first = *pos;
        }
        out->name[n] = 0;
        out->idx = *pos;
        out->e = e;
        (*pos)++;
        return true;
    }
    return false;
}

static uint32_t ent_clus(const uint8_t *e) { return (uint32_t)le16(e + 20) << 16 | le16(e + 26); }

static bool dir_find(dir_t *d, const char *name, ent_t *out) {
    int pos = 0;
    while (dir_next(d, &pos, out)) if (!stricmp(out->name, name)) return true;
    return false;
}

static void stamp(uint8_t *e, bool create) {
    rtc_time_t t; rtc_read(&t);
    int y = t.year < 1980 ? 0 : t.year - 1980;
    uint16_t date = (y << 9) | (t.month << 5) | t.day, time = (t.hour << 11) | (t.min << 5) | (t.sec / 2);
    w16(e + 22, time); w16(e + 24, date); w16(e + 18, date);
    if (create) { w16(e + 14, time); w16(e + 16, date); }
}

/* décode l'UTF-8 en UTF-16 (caractères jusqu'à U+FFFF) */
static int to_ucs2(const char *s, uint16_t *u, int max) {
    int n = 0;
    const uint8_t *p = (const uint8_t *)s;
    while (*p && n < max) {
        uint32_t c = *p++;
        if (c >= 0xE0 && p[0] && p[1]) { c = (c & 0x0F) << 12 | (p[0] & 0x3F) << 6 | (p[1] & 0x3F); p += 2; }
        else if (c >= 0xC0 && p[0]) { c = (c & 0x1F) << 6 | (p[0] & 0x3F); p++; }
        u[n++] = c;
    }
    return n;
}

/* nom court 8.3 unique, par exemple « LISEZ-~1TXT » */
static void short_name(dir_t *d, const char *name, uint8_t out[11]) {
    char base[8] = { 0 }, ext[3] = { 0 };
    int nb = 0, ne = 0;
    const char *dot = 0;
    for (const char *p = name; *p; p++) if (*p == '.') dot = p;
    if (dot == name) dot = 0;
    for (const char *p = name; *p && p != dot && nb < 6; p++) {
        char c = *p;
        if (c >= 'a' && c <= 'z') c -= 32;
        if ((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '_') base[nb++] = c;
    }
    if (dot) for (const char *p = dot + 1; *p && ne < 3; p++) {
        char c = *p;
        if (c >= 'a' && c <= 'z') c -= 32;
        if ((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9')) ext[ne++] = c;
    }
    if (!nb) { memcpy(base, "FICHIE", 6); nb = 6; }
    for (int num = 1; num < 100000; num++) {
        char tail[8]; int tl = snprintf(tail, sizeof tail, "~%d", num);
        int keep = nb + tl > 8 ? 8 - tl : nb;
        memset(out, ' ', 11);
        memcpy(out, base, keep);
        memcpy(out + keep, tail, tl);
        memcpy(out + 8, ext, ne);
        bool used = false;
        for (int i = 0; i < d->nent && !used; i++) {
            uint8_t *e = d->buf + i * 32;
            if (!e[0]) break;
            if (e[0] != 0xE5 && e[11] != ATTR_LFN && !memcmp(e, out, 11)) used = true;
        }
        if (!used) return;
    }
}

/* ajoute une entrée (nom long + nom court) ; renvoie son indice ou -1 */
static int dir_add(fat_t *f, dir_t *d, const char *name, uint8_t attr, uint32_t clus, uint32_t size) {
    uint16_t u[256];
    int L = to_ucs2(name, u, 255);
    if (!L) return -1;
    int nl = (L + 12) / 13, need = nl + 1;
    uint8_t sn[11];
    short_name(d, name, sn);
    int run = -1;
    for (;;) {
        int cnt = 0;
        for (int i = 0; i < d->nent; i++) {
            uint8_t c = d->buf[i * 32];
            if (c == 0 || c == 0xE5) { if (!cnt) run = i; if (++cnt == need) break; }
            else cnt = 0;
        }
        if (cnt == need) break;
        if (!dir_grow(f, d)) return -1;
    }
    uint8_t sum = lfn_sum(sn);
    for (int k = nl; k >= 1; k--) {
        uint8_t *e = d->buf + (run + nl - k) * 32;
        memset(e, 0, 32);
        e[0] = k | (k == nl ? 0x40 : 0);
        e[11] = ATTR_LFN; e[13] = sum;
        for (int j = 0; j < 13; j++) {
            int i = (k - 1) * 13 + j;
            w16(e + lfn_off[j], i < L ? u[i] : i == L ? 0 : 0xFFFF);
        }
    }
    uint8_t *e = d->buf + (run + nl) * 32;
    memset(e, 0, 32);
    memcpy(e, sn, 11);
    e[11] = attr;
    w16(e + 20, clus >> 16); w16(e + 26, clus & 0xFFFF);
    w32(e + 28, size);
    stamp(e, true);
    return run + nl;
}

/* ================================================================ chemins */
/* dossier « path » (créé avec ses parents si create) ; renvoie son premier cluster ou 0 */
static uint32_t open_dir(fat_t *f, const char *path, bool create) {
    uint32_t cur = f->root;
    const char *p = path;
    while (*p) {
        while (*p == '/') p++;
        if (!*p) break;
        char comp[256]; int n = 0;
        while (*p && *p != '/' && n < 255) comp[n++] = *p++;
        comp[n] = 0;
        dir_t d; ent_t e;
        if (!dir_load(f, cur, &d)) return 0;
        if (dir_find(&d, comp, &e)) {
            uint32_t c = ent_clus(e.e);
            bool isdir = e.e[11] & ATTR_DIR;
            dir_free(&d);
            if (!isdir) return 0;
            cur = c ? c : f->root;
            continue;
        }
        if (!create) { dir_free(&d); return 0; }
        uint32_t c = alloc(f, 0);
        if (!c) { dir_free(&d); return 0; }
        uint8_t *z = kcalloc(f->cbytes);                    /* « . » et « .. » */
        memset(z, ' ', 11); z[0] = '.'; z[11] = ATTR_DIR; w16(z + 20, c >> 16); w16(z + 26, c & 0xFFFF); stamp(z, true);
        uint32_t up = cur == f->root ? 0 : cur;
        memset(z + 32, ' ', 11); z[32] = '.'; z[33] = '.'; z[43] = ATTR_DIR; w16(z + 52, up >> 16); w16(z + 58, up & 0xFFFF); stamp(z + 32, true);
        bool ok = wr(f, clus_sec(f, c), f->spc, z);
        kfree(z);
        ok = ok && dir_add(f, &d, comp, ATTR_DIR, c, 0) >= 0 && dir_save(f, &d);
        dir_free(&d);
        if (!ok) return 0;
        cur = c;
    }
    fat_flush(f);
    return cur;
}

/* sépare « /a/b/c.txt » en « /a/b » et « c.txt » */
#define PARENT_MAX 512
static bool split(const char *path, char *parent, char *base) {
    int l = strlen(path);
    while (l > 1 && path[l - 1] == '/') l--;
    int s = l;
    while (s > 0 && path[s - 1] != '/') s--;
    if (s == l || l - s > 255 || s >= PARENT_MAX) return false;
    memcpy(parent, path, s); parent[s] = 0;
    if (!s) strcpy(parent, "/");
    memcpy(base, path + s, l - s); base[l - s] = 0;
    return true;
}

bool fat_mkdir(fat_t *f, const char *path) { if (f && f->ex) return ex_mkdir(f->ex, path); return f && open_dir(f, path, true) != 0; }

bool fat_write(fat_t *f, const char *path, const void *data, uint32_t size) {
    if (f && f->ex) return ex_write(f->ex, path, data, size);
    char parent[PARENT_MAX], base[256];
    if (!f || !split(path, parent, base)) return false;
    uint32_t pc = open_dir(f, parent, true);
    dir_t d; ent_t e;
    if (!pc || !dir_load(f, pc, &d)) return false;
    bool exists = dir_find(&d, base, &e);
    if (exists && (e.e[11] & ATTR_DIR)) { dir_free(&d); return false; }
    uint32_t old = exists ? ent_clus(e.e) : 0;     /* libéré seulement si l'écriture réussit */
    /* données */
    uint32_t first = 0, prev = 0;
    const uint8_t *src = data;
    uint8_t *tmp = kmalloc(f->cbytes);
    bool ok = true;
    for (uint32_t off = 0; off < size; off += f->cbytes) {
        uint32_t c = alloc(f, prev);
        if (!c) { ok = false; break; }
        if (!first) first = c;
        uint32_t n = size - off < f->cbytes ? size - off : f->cbytes;
        memcpy(tmp, src + off, n);
        if (n < f->cbytes) memset(tmp + n, 0, f->cbytes - n);
        if (!wr(f, clus_sec(f, c), f->spc, tmp)) { ok = false; break; }
        prev = c;
    }
    kfree(tmp);
    if (!ok) { free_chain(f, first); fat_flush(f); dir_free(&d); return false; }
    if (exists) {
        w16(e.e + 20, first >> 16); w16(e.e + 26, first & 0xFFFF); w32(e.e + 28, size);
        stamp(e.e, false);
    } else if (dir_add(f, &d, base, 0x20, first, size) < 0) ok = false;
    ok = ok && dir_save(f, &d);
    if (ok) free_chain(f, old);
    else free_chain(f, first);                       /* l'ancien contenu reste intact */
    ok = fat_flush(f) && ok;
    dir_free(&d);
    return ok;
}

uint8_t *fat_read(fat_t *f, const char *path, uint32_t *size) {
    if (f && f->ex) return ex_read(f->ex, path, size);
    char parent[PARENT_MAX], base[256];
    if (!f || !split(path, parent, base)) return 0;
    uint32_t pc = open_dir(f, parent, false);
    dir_t d; ent_t e;
    if (!pc || !dir_load(f, pc, &d)) return 0;
    if (!dir_find(&d, base, &e) || (e.e[11] & ATTR_DIR)) { dir_free(&d); return 0; }
    uint32_t c = ent_clus(e.e), n = le32(e.e + 28);
    dir_free(&d);
    /* la taille vient de la clé : elle ne doit ni dépasser le volume ni faire déborder le calcul */
    if (n > 0x7FFFFFFFu - f->cbytes || n > (uint64_t)f->nclus * f->cbytes) return 0;
    uint8_t *buf = kmalloc(n + f->cbytes);
    if (!buf) return 0;
    uint32_t got = 0;
    while (got < n && valid(f, c)) {
        if (!rd(f, clus_sec(f, c), f->spc, buf + got)) { kfree(buf); return 0; }
        got += f->cbytes;
        c = fget(f, c);
    }
    if (got < n) { kfree(buf); return 0; }
    buf[n] = 0;
    *size = n;
    return buf;
}

/* un dossier qui se contient lui-même ferait déborder la pile à la suppression */
static bool too_deep(const char *path) {
    int n = 0;
    for (; *path; path++) if (*path == '/') n++;
    return n > 32;
}

bool fat_remove(fat_t *f, const char *path) {
    if (too_deep(path)) return false;
    if (f && f->ex) return ex_remove(f->ex, path);
    char parent[PARENT_MAX], base[256];
    if (!f || !split(path, parent, base)) return false;
    uint32_t pc = open_dir(f, parent, false);
    dir_t d; ent_t e;
    if (!pc || !dir_load(f, pc, &d)) return false;
    if (!dir_find(&d, base, &e)) { dir_free(&d); return false; }
    uint32_t c = ent_clus(e.e);
    if (e.e[11] & ATTR_DIR) {                                    /* on vide d'abord le dossier */
        dir_free(&d);
        for (int guard = 0; valid(f, c) && guard < 100000; guard++) {
            dir_t sub; ent_t se; int pos = 0;
            if (!dir_load(f, c, &sub)) return false;
            bool any = dir_next(&sub, &pos, &se);
            int cl = any ? strlen(path) + strlen(se.name) + 2 : 0;
            char *child = any ? kmalloc(cl) : 0;
            if (any) snprintf(child, cl, "%s/%s", path, se.name);
            dir_free(&sub);
            if (!any) break;
            bool k = fat_remove(f, child);
            kfree(child);
            if (!k) return false;
        }
        if (!dir_load(f, pc, &d) || !dir_find(&d, base, &e)) { dir_free(&d); return false; }
    }
    free_chain(f, c);
    for (int i = e.first; i <= e.idx; i++) d.buf[i * 32] = 0xE5;
    bool ok = dir_save(f, &d) && fat_flush(f);
    dir_free(&d);
    return ok;
}

static void walk(fat_t *f, uint32_t clus, const char *prefix, int depth,
                 void (*cb)(const char *, bool, const uint8_t *, uint32_t, void *), void *u, uint32_t *budget) {
    dir_t d; ent_t e;
    if (depth > 16 || !dir_load(f, clus, &d)) return;
    int pos = 0;
    while (dir_next(&d, &pos, &e)) {
        char path[512];
        snprintf(path, sizeof path, "%s/%s", prefix, e.name);
        if (e.e[11] & ATTR_DIR) {
            uint32_t c = ent_clus(e.e);
            cb(path, true, 0, 0, u);
            if (valid(f, c)) walk(f, c, path, depth + 1, cb, u, budget);
        } else {
            uint32_t sz = le32(e.e + 28);
            if (budget && sz > *budget) { cb(path, false, 0, sz, u); continue; }
            uint8_t *data = fat_read(f, path, &sz);
            if (data) { if (budget) *budget -= sz; cb(path, false, data, sz, u); kfree(data); }
        }
    }
    dir_free(&d);
}

void fat_walk(fat_t *f, void (*cb)(const char *, bool, const uint8_t *, uint32_t, void *), void *u, uint32_t *budget) {
    if (f && f->ex) { ex_walk(f->ex, cb, u, budget); return; }
    if (f) walk(f, f->root, "", 0, cb, u, budget);
}

static fat_t *ex_wrap(disk_t *dk, uint32_t lba) {
    exvol_t *v = ex_mount(dk, lba);
    if (!v) return 0;
    fat_t *f = kcalloc(sizeof *f);
    f->d = dk; f->lba = lba; f->ex = v;
    return f;
}

fat_t *fat_mount_any(disk_t *dk, const char **why) {
    static const char *msg;
    uint8_t b[512];
    msg = "illisible";
    if (why) *why = msg;
    if (!disk_read(dk, 0, 1, b) || b[510] != 0x55 || b[511] != 0xAA) return 0;
    if (!memcmp(b + 82, "FAT32", 5)) return fat_mount(dk, 0);            /* disque entier, sans table */
    if (!memcmp(b + 3, "EXFAT   ", 8)) return ex_wrap(dk, 0);
    bool other = !memcmp(b + 3, "NTFS", 4) || !memcmp(b + 54, "FAT1", 4), ntfs = false;
    for (int i = 0; i < 4 && !other; i++) {
        const uint8_t *e = b + 446 + i * 16;
        uint32_t start = le32(e + 8);
        if ((e[4] == 0x0B || e[4] == 0x0C) && start) { fat_t *f = fat_mount(dk, start); if (f) return f; }
        if (e[4] == 0x07 && start) {                                     /* exFAT ou NTFS : même type de partition */
            fat_t *f = ex_wrap(dk, start);
            if (f) return f;
            ntfs = true;
        }
        if (e[4] == 0x06 || e[4] == 0x0E || e[4] == 0x04) other = true;
    }
    if (why) *why = other || ntfs ? "formatée en NTFS ou FAT16 (BTOS lit FAT32 et exFAT)" : "sans partition FAT32 ni exFAT";
    return 0;
}

/* ================================================================ montage et formatage */
fat_t *fat_mount(disk_t *dk, uint32_t lba) {
    uint8_t b[512];
    if (!disk_read(dk, lba, 1, b) || b[510] != 0x55 || b[511] != 0xAA) return 0;
    if (le16(b + 11) != 512 || !b[13] || !le32(b + 36) || memcmp(b + 82, "FAT32", 5)) return 0;
    fat_t *f = kcalloc(sizeof *f);
    f->d = dk; f->lba = lba;
    f->spc = b[13]; f->reserved = le16(b + 14); f->nfats = b[16]; f->fatsz = le32(b + 36); f->root = le32(b + 44);
    uint32_t tot = le32(b + 32);
    uint64_t data = f->reserved + (uint64_t)f->nfats * f->fatsz;
    if (!f->nfats || data >= tot) { kfree(f); return 0; }
    f->data = (uint32_t)data;
    f->nclus = (tot - f->data) / f->spc;
    if (f->nclus > 0x0FFFFFF5u) { kfree(f); return 0; }
    f->cbytes = f->spc * 512;
    f->hint = 2;
    f->nfree = 0xFFFFFFFF;
    if (!valid(f, f->root) || f->spc > 128) { kfree(f); return 0; }
    f->fsinfo = le16(b + 48);
    if (f->fsinfo && f->fsinfo < f->reserved && disk_read(dk, lba + f->fsinfo, 1, b) && le32(b) == 0x41615252 && le32(b + 484) == 0x61417272) {
        uint32_t fr = le32(b + 488), nx = le32(b + 492);
        if (fr <= f->nclus) f->nfree = fr;
        if (valid(f, nx)) f->hint = nx;
    } else f->fsinfo = 0;
    return f;
}

void fat_unmount(fat_t *f) { if (f) { if (f->ex) ex_unmount(f->ex); else fat_flush(f); kfree(f); } }

bool fat_format(disk_t *dk, uint32_t lba, uint32_t sectors) {
    uint32_t mb = sectors / 2048;
    uint32_t spc = mb < 260 ? 1 : mb < 8192 ? 8 : mb < 16384 ? 16 : mb < 32768 ? 32 : 64;
    uint32_t reserved = 32, nfats = 2;
    uint32_t t1 = sectors - reserved, t2 = (256 * spc + nfats) / 2;
    uint32_t fatsz = (t1 + t2 - 1) / t2;
    uint32_t nclus = (sectors - reserved - nfats * fatsz) / spc;
    if (nclus < 65525) return false;                               /* trop petit pour FAT32 */
    uint8_t b[512];
    /* secteur de démarrage de la partition */
    memset(b, 0, 512);
    b[0] = 0xEB; b[1] = 0x58; b[2] = 0x90;
    memcpy(b + 3, "BTOS    ", 8);
    w16(b + 11, 512); b[13] = spc; w16(b + 14, reserved); b[16] = nfats;
    b[21] = 0xF8; w16(b + 24, 63); w16(b + 26, 255); w32(b + 28, lba); w32(b + 32, sectors);
    w32(b + 36, fatsz); w32(b + 44, 2); w16(b + 48, 1); w16(b + 50, 6);
    b[64] = 0x80; b[66] = 0x29; w32(b + 67, 0xB7050000u ^ (uint32_t)ticks); memcpy(b + 71, "BTOS       ", 11);
    memcpy(b + 82, "FAT32   ", 8);
    b[90] = 0xCD; b[91] = 0x18;                                    /* pas démarrable : int 18h */
    b[510] = 0x55; b[511] = 0xAA;
    if (!disk_write(dk, lba, 1, b) || !disk_write(dk, lba + 6, 1, b)) return false;
    /* FSInfo (nombre de clusters libres « inconnu ») */
    memset(b, 0, 512);
    w32(b, 0x41615252); w32(b + 484, 0x61417272); w32(b + 488, nclus - 1); w32(b + 492, 3); w32(b + 508, 0xAA550000);
    if (!disk_write(dk, lba + 1, 1, b) || !disk_write(dk, lba + 7, 1, b)) return false;
    /* tables FAT vides (et le reste de la zone réservée) */
    uint8_t *z = kcalloc(64 * 512);
    for (uint32_t s = 2; s < reserved; s++) if (s != 6 && s != 7 && !disk_write(dk, lba + s, 1, z)) { kfree(z); return false; }
    for (uint32_t s = 0; s < nfats * fatsz; s += 64) {
        int n = nfats * fatsz - s < 64 ? (int)(nfats * fatsz - s) : 64;
        if (!disk_write(dk, lba + reserved + s, n, z)) { kfree(z); return false; }
    }
    /* dossier racine (cluster 2) : vide, avec le nom du volume */
    uint32_t data = reserved + nfats * fatsz;
    for (uint32_t s = 0; s < spc; s++) if (!disk_write(dk, lba + data + s, 1, z)) { kfree(z); return false; }
    kfree(z);
    memset(b, 0, 512);
    memcpy(b, "BTOS       ", 11); b[11] = 0x08;
    if (!disk_write(dk, lba + data, 1, b)) return false;
    memset(b, 0, 512);
    w32(b, 0x0FFFFFF8); w32(b + 4, 0x0FFFFFFF); w32(b + 8, 0x0FFFFFFF);
    for (uint32_t k = 0; k < nfats; k++) if (!disk_write(dk, lba + reserved + k * fatsz, 1, b)) return false;
    return true;
}
