/* BTOS — système de fichiers en mémoire, initialisé depuis une archive TAR chargée au démarrage */
#include "vfs.h"

static vfs_file_t files[VFS_MAX];
static int nfiles;
static const vfs_store_t *store;

void vfs_set_store(const vfs_store_t *s) { store = s; }

static uint32_t octal(const char *s, int n) {
    uint32_t v = 0;
    while (n-- && *s >= '0' && *s <= '7') v = v * 8 + (*s++ - '0');
    return v;
}

void vfs_init(const uint8_t *tar, size_t len) {
    size_t off = 0;
    while (off + 512 <= len && tar[off] && nfiles < VFS_MAX) {
        const char *h = (const char *)tar + off;
        uint32_t size = octal(h + 124, 12);
        char type = h[156];
        const char *name = h;
        if (name[0] == '.' && name[1] == '/') name += 2;
        if (*name && (type == '0' || type == 0 || type == '5')) {
            vfs_file_t *f = &files[nfiles++];
            f->name[0] = '/';
            strncpy(f->name + 1, name, sizeof f->name - 1);
            int l = strlen(f->name);
            if (l > 1 && f->name[l - 1] == '/') f->name[l - 1] = 0;
            f->is_dir = type == '5';
            f->size = size;
            f->data = (uint8_t *)tar + off + 512;
        }
        off += 512 + ((size + 511) & ~511u);
    }
    kprintf("VFS : %d entrees\n", nfiles);
}

int vfs_count(void) { return nfiles; }
vfs_file_t *vfs_get(int i) { return i >= 0 && i < nfiles ? &files[i] : 0; }

vfs_file_t *vfs_find(const char *path) {
    for (int i = 0; i < nfiles; i++) if (!stricmp(files[i].name, path)) return &files[i];
    return 0;
}

vfs_file_t *vfs_write(const char *path, const void *data, uint32_t size) {
    vfs_file_t *f = vfs_find(path);
    if (f && f->is_dir) return 0;
    if (!f) {
        char parent[128]; strncpy(parent, path, sizeof parent);
        char *sl = 0;
        for (char *c = parent; *c; c++) if (*c == '/') sl = c;
        if (sl && sl != parent) { *sl = 0; if (!vfs_mkdir(parent)) return 0; }    /* dossiers parents */
        if (nfiles >= VFS_MAX) return 0;
        f = &files[nfiles++];
        strncpy(f->name, path, sizeof f->name);
        vfs_file_t *pd = sl && sl != parent ? vfs_find(parent) : 0;          /* même casse que le dossier existant */
        if (pd && strlen(pd->name) == (size_t)(sl - parent)) memcpy(f->name, pd->name, sl - parent);
        f->is_dir = false; f->owned = false; f->data = 0;
    }
    uint8_t *buf = kmalloc(size + 1);
    memcpy(buf, data, size);
    buf[size] = 0;
    if (f->owned && f->data) kfree(f->data);        /* après la copie : data peut être l'ancien contenu */
    f->data = buf;
    f->owned = true;
    f->size = size;
    if (store && !store->write(path, data, size)) kprintf("VFS : %s non enregistre sur le disque\n", path);
    return f;
}

/* vrai si `path` est un enfant direct du dossier `dir` */
bool vfs_in_dir(const char *path, const char *dir) {
    size_t dl = strlen(dir);
    if (dl == 1) dl = 0;                       /* racine "/" */
    if (strnicmp(path, dir, dl) != 0 || path[dl] != '/' || !path[dl + 1]) return false;
    for (const char *p = path + dl + 1; *p; p++) if (*p == '/') return false;
    return true;
}

const char *vfs_basename(const char *path) {
    const char *b = path;
    for (const char *p = path; *p; p++) if (*p == '/' && p[1]) b = p + 1;
    return b;
}

/* supprime un fichier ou un dossier (avec son contenu) ; renvoie le nombre d'entrées supprimées */
int vfs_remove(const char *path) {
    int removed = 0, pl = strlen(path);
    for (int i = 0; i < nfiles; ) {
        const char *n = files[i].name;
        if (!stricmp(n, path) || (!strnicmp(n, path, pl) && n[pl] == '/')) {
            memmove(&files[i], &files[i + 1], (nfiles - i - 1) * sizeof(vfs_file_t));
            nfiles--; removed++;
        } else i++;
    }
    if (removed && store) store->remove(path);
    return removed;
}

/* crée un dossier (et ses parents) */
bool vfs_mkdir(const char *path) {
    char p[128]; strncpy(p, path, sizeof p);
    bool created = false;
    for (char *c = p + 1;; c++) {
        if (*c == '/' || !*c) {
            char save = *c; *c = 0;
            vfs_file_t *e = vfs_find(p);
            if (e && !e->is_dir) return false;                 /* un fichier porte déjà ce nom */
            if (!e) {
                if (nfiles >= VFS_MAX) return false;
                created = true;
                vfs_file_t *f = &files[nfiles++];
                strncpy(f->name, p, sizeof f->name);
                f->is_dir = true; f->data = 0; f->size = 0; f->owned = false;
            }
            *c = save;
            if (!save) break;
        }
    }
    if (store && created) store->mkdir(path);
    return true;
}
