/* BTOS — système de fichiers exFAT (lecture et écriture), écrit de zéro d'après la spécification publique de
 * Microsoft (« exFAT File System Specification », publiée en 2019). C'est le format des clés USB et cartes
 * mémoire de plus de 32 Go.
 * Différences avec FAT32 : la place libre est décrite par un « bitmap » (1 bit par cluster) ; un fichier peut
 * être contigu sans chaîne dans la FAT (indicateur NoFatChain) ; chaque fichier est un « ensemble d'entrées »
 * (entrée fichier 0x85, entrée flux 0xC0 avec la taille et le premier cluster, puis les entrées nom 0xC1 de
 * 15 caractères UTF-16), protégé par une somme de contrôle ; le nom a aussi une empreinte calculée sur sa
 * version en majuscules (table « upcase » du volume). Les dossiers n'ont pas d'entrées « . » et « .. ».
 * BTOS écrit toujours avec une chaîne dans la FAT (plus simple, et valide pour tous les systèmes). */
#include "disk.h"

#define EX_EOC 0xFFFFFFFFu

typedef struct { uint32_t first; bool nofat; uint64_t size; } obj_t;

typedef struct exvol {
    disk_t *d;
    uint64_t lba;
    uint32_t fat_off, heap_off, nclus, root, shift, spc, cbytes;
    uint8_t *bitmap; uint32_t bm_bytes, *bm_clus, bm_nclus, bm_lo, bm_hi;   /* bitmap en mémoire, zone modifiée */
    uint16_t *up;                                                          /* table des majuscules */
    uint8_t fbuf[512]; uint32_t fsec; bool fvalid, fdirty;
    uint32_t hint;
} exvol_t;

static uint16_t le16(const uint8_t *p) { return p[0] | p[1] << 8; }
static uint32_t le32(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }
static uint64_t le64(const uint8_t *p) { return le32(p) | (uint64_t)le32(p + 4) << 32; }
static void w16(uint8_t *p, uint16_t v) { p[0] = v; p[1] = v >> 8; }
static void w32(uint8_t *p, uint32_t v) { p[0] = v; p[1] = v >> 8; p[2] = v >> 16; p[3] = v >> 24; }
static void w64(uint8_t *p, uint64_t v) { w32(p, (uint32_t)v); w32(p + 4, (uint32_t)(v >> 32)); }

static bool rd(exvol_t *v, uint32_t rel, uint32_t n, void *b) {
    for (uint32_t k = 0; k < n; k += 128)
        if (!disk_read(v->d, v->lba + rel + k, n - k > 128 ? 128 : n - k, (uint8_t *)b + k * 512)) return false;
    return true;
}
static bool wr(exvol_t *v, uint32_t rel, uint32_t n, const void *b) {
    for (uint32_t k = 0; k < n; k += 128)
        if (!disk_write(v->d, v->lba + rel + k, n - k > 128 ? 128 : n - k, (const uint8_t *)b + k * 512)) return false;
    return true;
}
static uint32_t csec(exvol_t *v, uint32_t c) { return v->heap_off + ((c - 2) << v->shift); }
static bool valid(exvol_t *v, uint32_t c) { return c >= 2 && c < v->nclus + 2; }

/* ================================================================ FAT et bitmap */
static bool fflush_(exvol_t *v) {
    if (v->fdirty && !wr(v, v->fat_off + v->fsec, 1, v->fbuf)) return false;
    v->fdirty = false;
    return true;
}
static bool fload(exvol_t *v, uint32_t s) {
    if (v->fvalid && v->fsec == s) return true;
    if (!fflush_(v) || !rd(v, v->fat_off + s, 1, v->fbuf)) { v->fvalid = false; return false; }
    v->fsec = s; v->fvalid = true;
    return true;
}
static uint32_t fget(exvol_t *v, uint32_t c) { return fload(v, c / 128) ? le32(v->fbuf + (c % 128) * 4) : EX_EOC; }
static void fset(exvol_t *v, uint32_t c, uint32_t val) { if (fload(v, c / 128)) { w32(v->fbuf + (c % 128) * 4, val); v->fdirty = true; } }

static bool bm_get(exvol_t *v, uint32_t c) { c -= 2; return v->bitmap[c / 8] & (1 << (c % 8)); }
static void bm_set(exvol_t *v, uint32_t c, bool on) {
    c -= 2;
    if (on) v->bitmap[c / 8] |= 1 << (c % 8); else v->bitmap[c / 8] &= ~(1 << (c % 8));
    if (c / 8 < v->bm_lo) v->bm_lo = c / 8;
    if (c / 8 + 1 > v->bm_hi) v->bm_hi = c / 8 + 1;
}

static bool flush(exvol_t *v) {
    if (v->bm_hi > v->bm_lo) {                       /* clusters du bitmap touchés par les modifications */
        for (uint32_t k = v->bm_lo / v->cbytes; k <= (v->bm_hi - 1) / v->cbytes && k < v->bm_nclus; k++) {
            uint8_t *tmp = kcalloc(v->cbytes);
            uint32_t n = v->bm_bytes - k * v->cbytes < v->cbytes ? v->bm_bytes - k * v->cbytes : v->cbytes;
            memcpy(tmp, v->bitmap + k * v->cbytes, n);
            bool ok = wr(v, csec(v, v->bm_clus[k]), v->spc, tmp);
            kfree(tmp);
            if (!ok) return false;
        }
        v->bm_lo = 0xFFFFFFFF; v->bm_hi = 0;
    }
    return fflush_(v);
}

/* un cluster libre, accroché après prev (0 : début d'une chaîne) */
static uint32_t alloc(exvol_t *v, uint32_t prev) {
    for (uint32_t k = 0; k < v->nclus; k++) {
        uint32_t c = 2 + (v->hint - 2 + k) % v->nclus;
        if (!bm_get(v, c)) {
            bm_set(v, c, true);
            fset(v, c, EX_EOC);
            if (prev) fset(v, prev, c);
            v->hint = c + 1 >= v->nclus + 2 ? 2 : c + 1;
            return c;
        }
    }
    return 0;
}

static void free_obj(exvol_t *v, obj_t o) {
    if (!valid(v, o.first)) return;
    if (o.nofat) {
        uint32_t n = (uint32_t)((o.size + v->cbytes - 1) / v->cbytes);
        for (uint32_t i = 0; i < n && valid(v, o.first + i); i++) bm_set(v, o.first + i, false);
        return;
    }
    for (uint32_t c = o.first, g = 0; valid(v, c) && g < v->nclus; g++) { uint32_t nx = fget(v, c); bm_set(v, c, false); c = nx; }
}

/* liste des clusters d'un objet (max : 0 = sans limite) */
static uint32_t *chain(exvol_t *v, obj_t o, uint32_t *n) {
    uint32_t cap = 16, k = 0;
    uint32_t *l = kmalloc(cap * 4);
    *n = 0;
    if (!l) return 0;
    uint32_t want = o.nofat ? (uint32_t)((o.size + v->cbytes - 1) / v->cbytes) : 0xFFFFFFFF;
    for (uint32_t c = o.first; valid(v, c) && k < want && k < v->nclus; c = o.nofat ? c + 1 : fget(v, c)) {
        if (k == cap) { uint32_t *m = kmalloc(cap * 8); if (!m) { kfree(l); return 0; } memcpy(m, l, cap * 4); kfree(l); l = m; cap *= 2; }
        l[k++] = c;
    }
    *n = k;
    return l;
}

static uint8_t *read_obj(exvol_t *v, obj_t o, uint64_t *len) {
    uint32_t n; uint32_t *l = chain(v, o, &n);
    if (!l || (uint64_t)n * v->cbytes >= 0x7FFFFFFF) { if (l) kfree(l); return 0; }   /* calcul sur 32 bits */
    uint8_t *buf = kmalloc(n * v->cbytes + 1);
    if (!buf) { kfree(l); return 0; }
    for (uint32_t i = 0; i < n; i++)
        if (!rd(v, csec(v, l[i]), v->spc, buf + i * v->cbytes)) { kfree(l); kfree(buf); return 0; }
    kfree(l);
    if (len) *len = (uint64_t)n * v->cbytes;
    return buf;
}

/* ================================================================ dossiers */
typedef struct { obj_t o; uint32_t *clus, n; uint8_t *buf; int nent; } dir_t;
typedef struct { int idx, cnt; char name[300]; uint16_t u[256]; int ulen; uint16_t attr; obj_t o; } xent_t;

static void dir_free(dir_t *d) { if (d->clus) kfree(d->clus); if (d->buf) kfree(d->buf); d->clus = 0; d->buf = 0; }

static bool dir_load(exvol_t *v, obj_t o, dir_t *d) {
    memset(d, 0, sizeof *d);
    d->o = o;
    d->clus = chain(v, o, &d->n);
    if (!d->n || (uint64_t)d->n * v->cbytes > (16u << 20)) { dir_free(d); return false; }   /* 16 Mo de dossier au plus */
    d->buf = kmalloc(d->n * v->cbytes);
    if (!d->buf) { dir_free(d); return false; }
    for (uint32_t i = 0; i < d->n; i++)
        if (!rd(v, csec(v, d->clus[i]), v->spc, d->buf + i * v->cbytes)) { dir_free(d); return false; }
    d->nent = d->n * v->cbytes / 32;
    return true;
}

static bool dir_save(exvol_t *v, dir_t *d) {
    for (uint32_t i = 0; i < d->n; i++) if (!wr(v, csec(v, d->clus[i]), v->spc, d->buf + i * v->cbytes)) return false;
    return true;
}

static int put_utf8(char *o, int n, int max, uint32_t c) {
    if (c < 0x80) { if (n < max) o[n++] = c; }
    else if (c < 0x800) { if (n + 1 < max) { o[n++] = 0xC0 | (c >> 6); o[n++] = 0x80 | (c & 0x3F); } }
    else if (n + 2 < max) { o[n++] = 0xE0 | (c >> 12); o[n++] = 0x80 | ((c >> 6) & 0x3F); o[n++] = 0x80 | (c & 0x3F); }
    return n;
}

/* ensemble d'entrées suivant (fichier ou dossier) */
static bool dir_next(dir_t *d, int *pos, xent_t *x) {
    for (; *pos < d->nent; (*pos)++) {
        uint8_t *e = d->buf + *pos * 32;
        if (e[0] == 0) return false;                         /* fin du dossier */
        if (e[0] != 0x85) continue;                          /* entrée libre, effacée, bitmap, majuscules, nom du volume… */
        int sec = e[1];
        if (sec < 2 || sec > 18 || *pos + sec >= d->nent) continue;
        uint8_t *s = e + 32;
        if (s[0] != 0xC0) continue;
        x->idx = *pos; x->cnt = sec + 1;
        x->attr = le16(e + 4);
        x->o.nofat = s[1] & 2;
        x->o.first = le32(s + 20);
        x->o.size = le64(s + 24);
        int L = s[3], k = 0;
        for (int i = 2; i <= sec && k < L; i++) {
            uint8_t *nm = e + i * 32;
            if (nm[0] != 0xC1) break;
            for (int j = 0; j < 15 && k < L; j++) x->u[k++] = le16(nm + 2 + j * 2);
        }
        x->ulen = k;
        int n = 0;
        for (int i = 0; i < k; i++) n = put_utf8(x->name, n, 290, x->u[i]);
        x->name[n] = 0;
        *pos += sec + 1;
        return true;
    }
    return false;
}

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

static bool same(exvol_t *v, const uint16_t *a, int la, const uint16_t *b, int lb) {
    if (la != lb) return false;
    for (int i = 0; i < la; i++) if (v->up[a[i]] != v->up[b[i]]) return false;
    return true;
}

static bool dir_find(exvol_t *v, dir_t *d, const char *name, xent_t *x) {
    uint16_t u[256]; int L = to_ucs2(name, u, 255);
    int pos = 0;
    while (dir_next(d, &pos, x)) if (same(v, u, L, x->u, x->ulen)) return true;
    return false;
}

static void set_checksum(uint8_t *set, int cnt) {
    uint16_t c = 0;
    for (int i = 0; i < cnt * 32; i++) {
        if (i == 2 || i == 3) continue;
        c = (uint16_t)(((c & 1) ? 0x8000 : 0) + (c >> 1) + set[i]);
    }
    w16(set + 2, c);
}

static uint16_t name_hash(exvol_t *v, const uint16_t *u, int L) {
    uint16_t h = 0;
    for (int i = 0; i < L; i++) {
        uint16_t c = v->up[u[i]];
        h = (uint16_t)(((h & 1) ? 0x8000 : 0) + (h >> 1) + (c & 0xFF));
        h = (uint16_t)(((h & 1) ? 0x8000 : 0) + (h >> 1) + (c >> 8));
    }
    return h;
}

static void stamp(uint8_t *e, bool create) {
    rtc_time_t t; rtc_read(&t);
    int y = t.year < 1980 ? 0 : t.year - 1980;
    uint32_t ts = (uint32_t)((y << 9) | (t.month << 5) | t.day) << 16 | (uint32_t)((t.hour << 11) | (t.min << 5) | (t.sec / 2));
    if (create) { w32(e + 8, ts); e[20] = 0; e[22] = 0; }
    w32(e + 12, ts); w32(e + 16, ts); e[21] = 0; e[23] = 0; e[24] = 0;
}

/* met à jour le flux (premier cluster, taille) d'un ensemble déjà dans le tampon, et sa somme de contrôle */
static void set_stream(uint8_t *set, int cnt, obj_t o) {
    uint8_t *s = set + 32;
    s[1] = 1 | (o.nofat ? 2 : 0);                             /* allocation possible ; chaîne FAT ou contigu */
    w32(s + 20, o.size ? o.first : 0);
    w64(s + 8, o.size); w64(s + 24, o.size);
    stamp(set, false);
    set_checksum(set, cnt);
}

/* ================================================================ chemins */
typedef struct { obj_t o; char path[256]; } dirref_t;

static bool update_entry(exvol_t *v, const char *path, obj_t o);

/* agrandit un dossier d'un cluster (il passe en chaîne FAT s'il était contigu) */
static bool dir_grow(exvol_t *v, dir_t *d, const char *path) {
    if (d->o.nofat) {                                         /* écrit la chaîne des clusters existants */
        for (uint32_t i = 0; i + 1 < d->n; i++) fset(v, d->clus[i], d->clus[i + 1]);
        fset(v, d->clus[d->n - 1], EX_EOC);
        d->o.nofat = false;
    }
    uint32_t c = alloc(v, d->clus[d->n - 1]);
    if (!c) return false;
    uint8_t *z = kcalloc(v->cbytes);
    bool ok = wr(v, csec(v, c), v->spc, z);
    kfree(z);
    if (!ok) return false;
    uint32_t *nc = kmalloc((d->n + 1) * 4); memcpy(nc, d->clus, d->n * 4); kfree(d->clus); d->clus = nc;
    uint8_t *nb = kmalloc((d->n + 1) * v->cbytes); memcpy(nb, d->buf, d->n * v->cbytes);
    memset(nb + d->n * v->cbytes, 0, v->cbytes); kfree(d->buf); d->buf = nb;
    d->clus[d->n++] = c;
    d->nent = d->n * v->cbytes / 32;
    d->o.size = (uint64_t)d->n * v->cbytes;
    if (strcmp(path, "/") && !update_entry(v, path, d->o)) return false;   /* la racine n'a pas d'entrée */
    return true;
}

/* ajoute un ensemble d'entrées ; renvoie son indice ou -1 */
static int dir_add(exvol_t *v, dir_t *d, const char *dpath, const char *name, uint16_t attr, obj_t o) {
    uint16_t u[256];
    int L = to_ucs2(name, u, 255);
    if (!L) return -1;
    int nn = (L + 14) / 15, cnt = 2 + nn, run = -1;
    for (;;) {
        int c = 0;
        for (int i = 0; i < d->nent; i++) {
            if (!(d->buf[i * 32] & 0x80)) { if (!c) run = i; if (++c == cnt) break; }
            else c = 0;
        }
        if (c == cnt) break;
        if (!dir_grow(v, d, dpath)) return -1;
    }
    uint8_t *set = d->buf + run * 32;
    memset(set, 0, cnt * 32);
    set[0] = 0x85; set[1] = cnt - 1; w16(set + 4, attr);
    stamp(set, true);
    uint8_t *s = set + 32;
    s[0] = 0xC0; s[3] = L; w16(s + 4, name_hash(v, u, L));
    for (int k = 0; k < nn; k++) {
        uint8_t *e = set + (2 + k) * 32;
        e[0] = 0xC1;
        for (int j = 0; j < 15 && k * 15 + j < L; j++) w16(e + 2 + j * 2, u[k * 15 + j]);
    }
    set_stream(set, cnt, o);
    return run;
}

static bool split(const char *path, char *parent, char *base) {
    int l = strlen(path);
    while (l > 1 && path[l - 1] == '/') l--;
    int s = l;
    while (s > 0 && path[s - 1] != '/') s--;
    if (s == l || l - s > 255 || s > 255) return false;
    memcpy(parent, path, s); parent[s] = 0;
    if (s > 1) parent[s - 1] = 0;                              /* sans la barre finale */
    if (!parent[0]) strcpy(parent, "/");
    memcpy(base, path + s, l - s); base[l - s] = 0;
    return true;
}

static obj_t root_obj(exvol_t *v) { obj_t o = { v->root, false, 0 }; return o; }

/* objet du dossier « path » (créé avec ses parents si create) */
static bool open_dir(exvol_t *v, const char *path, bool create, obj_t *out) {
    obj_t cur = root_obj(v);
    char sofar[1024] = "/";
    const char *p = path;
    while (*p) {
        while (*p == '/') p++;
        if (!*p) break;
        char comp[256]; int n = 0;
        while (*p && *p != '/' && n < 255) comp[n++] = *p++;
        comp[n] = 0;
        dir_t d; xent_t x;
        if (!dir_load(v, cur, &d)) return false;
        char next[1024];
        snprintf(next, sizeof next, "%.700s%s%.255s", sofar, strcmp(sofar, "/") ? "/" : "", comp);
        if (dir_find(v, &d, comp, &x)) {
            dir_free(&d);
            if (!(x.attr & 0x10)) return false;
            cur = x.o;
        } else {
            if (!create) { dir_free(&d); return false; }
            uint32_t c = alloc(v, 0);
            if (!c) { dir_free(&d); return false; }
            uint8_t *z = kcalloc(v->cbytes);
            bool ok = wr(v, csec(v, c), v->spc, z);
            kfree(z);
            obj_t o = { c, false, v->cbytes };
            ok = ok && dir_add(v, &d, sofar, comp, 0x10, o) >= 0 && dir_save(v, &d);
            dir_free(&d);
            if (!ok) return false;
            cur = o;
        }
        strcpy(sofar, next);
    }
    *out = cur;
    return true;
}

/* change le premier cluster et la taille de l'objet « path » dans son dossier parent */
static bool update_entry(exvol_t *v, const char *path, obj_t o) {
    char parent[256], base[256]; obj_t po;
    if (!split(path, parent, base) || !open_dir(v, parent, false, &po)) return false;
    dir_t d; xent_t x;
    if (!dir_load(v, po, &d)) return false;
    bool ok = dir_find(v, &d, base, &x);
    if (ok) { set_stream(d.buf + x.idx * 32, x.cnt, o); ok = dir_save(v, &d); }
    dir_free(&d);
    return ok;
}

/* ================================================================ fonctions publiques (appelées par fat.c) */
bool ex_mkdir(exvol_t *v, const char *path) { obj_t o; bool ok = open_dir(v, path, true, &o); return flush(v) && ok; }

bool ex_write(exvol_t *v, const char *path, const void *data, uint32_t size) {
    char parent[256], base[256]; obj_t po;
    if (!split(path, parent, base) || !open_dir(v, parent, true, &po)) return false;
    dir_t d; xent_t x;
    if (!dir_load(v, po, &d)) return false;
    bool exists = dir_find(v, &d, base, &x);
    if (exists && (x.attr & 0x10)) { dir_free(&d); return false; }
    obj_t old = exists ? x.o : (obj_t){ 0, false, 0 };
    obj_t o = { 0, false, size };
    uint32_t prev = 0;
    uint8_t *tmp = kmalloc(v->cbytes);
    bool ok = true;
    for (uint32_t off = 0; off < size && ok; off += v->cbytes) {
        uint32_t c = alloc(v, prev);
        if (!c) { ok = false; break; }
        if (!o.first) o.first = c;
        uint32_t n = size - off < v->cbytes ? size - off : v->cbytes;
        memcpy(tmp, (const uint8_t *)data + off, n);
        if (n < v->cbytes) memset(tmp + n, 0, v->cbytes - n);
        ok = wr(v, csec(v, c), v->spc, tmp);
        prev = c;
    }
    kfree(tmp);
    if (ok) {
        if (exists) set_stream(d.buf + x.idx * 32, x.cnt, o);
        else ok = dir_add(v, &d, parent, base, 0x20, o) >= 0;
        ok = ok && dir_save(v, &d);
    }
    free_obj(v, ok ? old : o);                                /* en cas d'échec, l'ancien contenu reste */
    ok = flush(v) && ok;
    dir_free(&d);
    return ok;
}

uint8_t *ex_read(exvol_t *v, const char *path, uint32_t *size) {
    char parent[256], base[256]; obj_t po;
    if (!split(path, parent, base) || !open_dir(v, parent, false, &po)) return 0;
    dir_t d; xent_t x;
    if (!dir_load(v, po, &d)) return 0;
    bool f = dir_find(v, &d, base, &x);
    dir_free(&d);
    if (!f || (x.attr & 0x10) || x.o.size > 0x7FFFFFFF) return 0;
    if (!x.o.size) { uint8_t *b = kmalloc(1); b[0] = 0; *size = 0; return b; }
    uint64_t got;
    uint8_t *b = read_obj(v, x.o, &got);
    if (!b || got < x.o.size) { if (b) kfree(b); return 0; }
    b[x.o.size] = 0;
    *size = (uint32_t)x.o.size;
    return b;
}

bool ex_remove(exvol_t *v, const char *path) {
    char parent[256], base[256]; obj_t po;
    if (!split(path, parent, base) || !open_dir(v, parent, false, &po)) return false;
    dir_t d; xent_t x;
    if (!dir_load(v, po, &d)) return false;
    if (!dir_find(v, &d, base, &x)) { dir_free(&d); return false; }
    if (x.attr & 0x10) {                                      /* on vide d'abord le dossier */
        dir_free(&d);
        for (int guard = 0; guard < 100000; guard++) {
            dir_t sub; xent_t sx; int pos = 0;
            if (!dir_load(v, x.o, &sub)) break;
            bool any = dir_next(&sub, &pos, &sx);
            int cl = any ? strlen(path) + strlen(sx.name) + 2 : 0;
            char *child = any ? kmalloc(cl) : 0;
            if (any) snprintf(child, cl, "%s/%s", path, sx.name);
            dir_free(&sub);
            if (!any) break;
            bool k = ex_remove(v, child);
            kfree(child);
            if (!k) return false;
        }
        if (!dir_load(v, po, &d) || !dir_find(v, &d, base, &x)) { dir_free(&d); return false; }
    }
    free_obj(v, x.o);
    for (int i = 0; i < x.cnt; i++) d.buf[(x.idx + i) * 32] &= 0x7F;   /* entrées marquées « effacées » */
    bool ok = dir_save(v, &d) && flush(v);
    dir_free(&d);
    return ok;
}

static void walk(exvol_t *v, obj_t o, const char *prefix, int depth,
                 void (*cb)(const char *, bool, const uint8_t *, uint32_t, void *), void *u, uint32_t *budget) {
    dir_t d; xent_t x;
    if (depth > 16 || !dir_load(v, o, &d)) return;
    int pos = 0;
    while (dir_next(&d, &pos, &x)) {
        char path[600];
        snprintf(path, sizeof path, "%s/%s", prefix, x.name);
        if (x.attr & 0x10) { cb(path, true, 0, 0, u); walk(v, x.o, path, depth + 1, cb, u, budget); continue; }
        uint32_t sz = x.o.size > 0xFFFFFFFFull ? 0xFFFFFFFF : (uint32_t)x.o.size;
        if ((budget && sz > *budget) || x.o.size > 0x7FFFFFFF) { cb(path, false, 0, sz, u); continue; }
        uint8_t *data;
        if (!sz) { data = kmalloc(1); }
        else { uint64_t got; data = read_obj(v, x.o, &got); if (data && got < sz) { kfree(data); data = 0; } }
        if (data) { if (budget) *budget -= sz; cb(path, false, data, sz, u); kfree(data); }
    }
    dir_free(&d);
}

void ex_walk(exvol_t *v, void (*cb)(const char *, bool, const uint8_t *, uint32_t, void *), void *u, uint32_t *budget) {
    walk(v, root_obj(v), "", 0, cb, u, budget);
}

void ex_unmount(exvol_t *v) {
    if (!v) return;
    flush(v);
    kfree(v->up); kfree(v->bitmap); kfree(v->bm_clus); kfree(v);
}

exvol_t *ex_mount(disk_t *dk, uint64_t lba) {
    uint8_t b[512];
    if (!disk_read(dk, lba, 1, b) || memcmp(b + 3, "EXFAT   ", 8) || b[510] != 0x55 || b[511] != 0xAA) return 0;
    if (b[108] != 9 || b[109] > 12) { kprintf("exFAT : secteurs ou clusters trop grands\n"); return 0; }
    exvol_t *v = kcalloc(sizeof *v);
    v->d = dk; v->lba = lba;
    v->fat_off = le32(b + 80); v->heap_off = le32(b + 88); v->nclus = le32(b + 92); v->root = le32(b + 96);
    v->shift = b[109]; v->spc = 1u << v->shift; v->cbytes = v->spc * 512;
    if (b[110] == 2 && (le16(b + 106) & 1)) v->fat_off += le32(b + 84);   /* deuxième FAT active (rare) */
    v->hint = 2; v->bm_lo = 0xFFFFFFFF;
    /* au-delà, « nclus + 7 » déborderait et le bitmap ne tiendrait pas en mémoire */
    if (!v->nclus || v->nclus > 0x2000000) { kprintf("exFAT : nombre de clusters refusé\n"); kfree(v); return 0; }
    /* dossier racine : bitmap (0x81) et table des majuscules (0x82) */
    dir_t d;
    if (!valid(v, v->root) || !dir_load(v, root_obj(v), &d)) { kfree(v); return 0; }
    obj_t bm = { 0, false, 0 }, up = { 0, false, 0 };
    for (int i = 0; i < d.nent; i++) {
        uint8_t *e = d.buf + i * 32;
        if (!e[0]) break;
        if (e[0] == 0x81 && !(e[1] & 1) && !bm.first) { bm.first = le32(e + 20); bm.size = le64(e + 24); }
        if (e[0] == 0x82) { up.first = le32(e + 20); up.size = le64(e + 24); }
    }
    dir_free(&d);
    if (!valid(v, bm.first) || bm.size < (v->nclus + 7) / 8 || bm.size > (16u << 20)) { kprintf("exFAT : bitmap introuvable\n"); kfree(v); return 0; }
    v->bm_bytes = (uint32_t)bm.size;
    v->bm_clus = chain(v, bm, &v->bm_nclus);
    uint64_t got;
    v->bitmap = read_obj(v, bm, &got);
    if (!v->bitmap || got < v->bm_bytes) { kprintf("exFAT : bitmap illisible\n"); kfree(v); return 0; }
    v->up = kmalloc(65536 * 2);
    if (!v->up) { ex_unmount(v); return 0; }
    for (uint32_t i = 0; i < 65536; i++) v->up[i] = i;
    if (valid(v, up.first) && up.size && up.size < 0x40000) {   /* table compressée : 0xFFFF n = n caractères inchangés */
        uint8_t *t = read_obj(v, up, &got);
        if (t) {
            uint32_t ch = 0, lu = up.size < got ? (uint32_t)up.size : (uint32_t)got;   /* chaîne plus courte qu'annoncé */
            for (uint32_t i = 0; i + 1 < lu && ch < 65536; i += 2) {
                uint16_t val = le16(t + i);
                if (val == 0xFFFF && i + 3 < lu) { ch += le16(t + i + 2); i += 2; }
                else v->up[ch++] = val;
            }
            kfree(t);
        }
    } else for (int c = 'a'; c <= 'z'; c++) v->up[c] = c - 32;
    return v;
}
