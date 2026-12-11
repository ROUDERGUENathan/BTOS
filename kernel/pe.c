/* BTOS — chargeur de programmes Windows (.exe, format PE32) et première couche
 * de compatibilité Win32. Les fonctions de kernel32.dll / user32.dll sont réimplémentées
 * ici, de zéro, au-dessus des services de BTOS. */
#include "wm.h"
#include "vfs.h"
#include "pe.h"

#define WINAPI __attribute__((stdcall))
typedef uint32_t DWORD; typedef int BOOL; typedef void *HANDLE;

/* ---------------------------------------------------------------- état du programme en cours */
static void *jmp[5];
static bool running;
static uint32_t exit_code;
static window_t *console;
static bool console_lost;
static uint8_t *image;
static char cmdline[160];
static void *allocs[256]; static int nallocs;

#define H_STDIN  ((HANDLE)0x10)
#define H_STDOUT ((HANDLE)0x11)
#define H_STDERR ((HANDLE)0x12)
#define H_HEAP   ((HANDLE)0x20)

static void need_console(void) {
    if (!wm_alive(console)) { console_lost = true; __builtin_longjmp(jmp, 1); }
}

static void *track(void *p) { if (p && nallocs < 256) allocs[nallocs++] = p; return p; }
static void untrack(void *p) {
    for (int i = 0; i < nallocs; i++) if (allocs[i] == p) { allocs[i] = allocs[--nallocs]; kfree(p); return; }
}

/* ---------------------------------------------------------------- kernel32.dll */
static void WINAPI k_ExitProcess(DWORD code) { exit_code = code; __builtin_longjmp(jmp, 1); }

static HANDLE WINAPI k_GetStdHandle(DWORD n) {
    switch ((int)n) { case -10: return H_STDIN; case -11: return H_STDOUT; case -12: return H_STDERR; }
    return (HANDLE)-1;
}

static BOOL WINAPI k_WriteConsoleA(HANDLE h, const char *buf, DWORD n, DWORD *written, void *r) {
    (void)h; (void)r;
    need_console();
    term_write(console, buf, n);
    if (written) *written = n;
    return 1;
}

static BOOL WINAPI k_WriteFile(HANDLE h, const char *buf, DWORD n, DWORD *written, void *ov) {
    (void)ov;
    if (h != H_STDOUT && h != H_STDERR) { if (written) *written = 0; return 0; }
    return k_WriteConsoleA(h, buf, n, written, 0);
}

static BOOL WINAPI k_ReadConsoleA(HANDLE h, char *buf, DWORD n, DWORD *nread, void *ctl) {
    (void)h; (void)ctl;
    need_console();
    char line[256];
    int len = term_read_line(console, line, sizeof line - 2);
    if (len < 0) need_console();
    line[len++] = '\r'; line[len++] = '\n';
    if ((DWORD)len > n) len = n;
    memcpy(buf, line, len);
    if (nread) *nread = len;
    return 1;
}

static BOOL WINAPI k_ReadFile(HANDLE h, char *buf, DWORD n, DWORD *nread, void *ov) {
    (void)ov;
    if (h != H_STDIN) { if (nread) *nread = 0; return 0; }
    return k_ReadConsoleA(h, buf, n, nread, 0);
}

static BOOL WINAPI k_SetConsoleTextAttribute(HANDLE h, uint16_t attr) {
    (void)h; need_console(); term_color(console, attr); return 1;
}
static BOOL WINAPI k_SetConsoleTitleA(const char *t) { need_console(); strncpy(console->title, t, sizeof console->title); wm_dirty(); return 1; }
static DWORD WINAPI k_GetTickCount(void) { return ticks * 10; }
static void WINAPI k_Sleep(DWORD ms) {
    uint32_t end = ticks + (ms + 9) / 10;
    while ((int32_t)(end - ticks) > 0) wm_pump();
}
static const char *WINAPI k_GetCommandLineA(void) { return cmdline; }
static HANDLE WINAPI k_GetModuleHandleA(const char *name) { return name ? 0 : image; }
static DWORD WINAPI k_GetLastError(void) { return 0; }
static HANDLE WINAPI k_GetProcessHeap(void) { return H_HEAP; }
static void *WINAPI k_HeapAlloc(HANDLE h, DWORD flags, DWORD size) {
    (void)h;
    void *p = track(kmalloc(size ? size : 1));
    if (p && (flags & 8)) memset(p, 0, size);
    return p;
}
static BOOL WINAPI k_HeapFree(HANDLE h, DWORD flags, void *p) { (void)h; (void)flags; untrack(p); return 1; }
static void *WINAPI k_VirtualAlloc(void *addr, DWORD size, DWORD type, DWORD prot) {
    (void)addr; (void)type; (void)prot;
    return track(kcalloc(size));
}
static BOOL WINAPI k_VirtualFree(void *p, DWORD size, DWORD type) { (void)size; (void)type; untrack(p); return 1; }
static int WINAPI k_lstrlenA(const char *s) { return s ? (int)strlen(s) : 0; }

typedef struct { uint16_t year, month, dow, day, hour, minute, second, ms; } SYSTEMTIME;
static void WINAPI k_GetLocalTime(SYSTEMTIME *st) {
    rtc_time_t t; rtc_read(&t);
    int h = (t.hour + tz_offset + 24) % 24;
    *st = (SYSTEMTIME){ t.year, t.month, 0, t.day, h, t.min, t.sec, 0 };
}

/* ---------------------------------------------------------------- user32.dll */
static int WINAPI u_MessageBoxA(HANDLE hwnd, const char *text, const char *caption, DWORD type) {
    (void)hwnd; (void)type;
    wm_message_box(caption ? caption : "Message", text ? text : "");
    return 1;   /* IDOK */
}

/* ---------------------------------------------------------------- table d'exportations */
typedef struct { const char *dll, *name; void *fn; } export_t;
static const export_t exports[] = {
    { "kernel32.dll", "ExitProcess", k_ExitProcess },
    { "kernel32.dll", "GetStdHandle", k_GetStdHandle },
    { "kernel32.dll", "WriteConsoleA", k_WriteConsoleA },
    { "kernel32.dll", "WriteFile", k_WriteFile },
    { "kernel32.dll", "ReadConsoleA", k_ReadConsoleA },
    { "kernel32.dll", "ReadFile", k_ReadFile },
    { "kernel32.dll", "SetConsoleTextAttribute", k_SetConsoleTextAttribute },
    { "kernel32.dll", "SetConsoleTitleA", k_SetConsoleTitleA },
    { "kernel32.dll", "GetTickCount", k_GetTickCount },
    { "kernel32.dll", "Sleep", k_Sleep },
    { "kernel32.dll", "GetCommandLineA", k_GetCommandLineA },
    { "kernel32.dll", "GetModuleHandleA", k_GetModuleHandleA },
    { "kernel32.dll", "GetLastError", k_GetLastError },
    { "kernel32.dll", "GetProcessHeap", k_GetProcessHeap },
    { "kernel32.dll", "HeapAlloc", k_HeapAlloc },
    { "kernel32.dll", "HeapFree", k_HeapFree },
    { "kernel32.dll", "VirtualAlloc", k_VirtualAlloc },
    { "kernel32.dll", "VirtualFree", k_VirtualFree },
    { "kernel32.dll", "lstrlenA", k_lstrlenA },
    { "kernel32.dll", "GetLocalTime", k_GetLocalTime },
    { "user32.dll", "MessageBoxA", u_MessageBoxA },
};
#define NEXPORTS (int)(sizeof exports / sizeof *exports)

int pe_export_count(void) { return NEXPORTS; }

static void *resolve(const char *dll, const char *name) {
    for (int i = 0; i < NEXPORTS; i++)
        if (!stricmp(exports[i].dll, dll) && !strcmp(exports[i].name, name)) return exports[i].fn;
    return 0;
}

/* ---------------------------------------------------------------- structures PE */
typedef struct { uint16_t machine, nsections; uint32_t time, symtab, nsyms; uint16_t opt_size, flags; } __attribute__((packed)) coff_t;
typedef struct {
    uint16_t magic; uint8_t lmaj, lmin; uint32_t code_size, idata_size, udata_size, entry, code_base, data_base, image_base;
    uint32_t sect_align, file_align; uint16_t os_maj, os_min, img_maj, img_min, sub_maj, sub_min;
    uint32_t win32_ver, image_size, headers_size, checksum; uint16_t subsystem, dll_flags;
    uint32_t stack_res, stack_commit, heap_res, heap_commit, loader_flags, ndirs;
    struct { uint32_t rva, size; } dirs[16];
} __attribute__((packed)) opt32_t;
typedef struct { char name[8]; uint32_t vsize, vaddr, raw_size, raw_ptr, reloc_ptr, line_ptr; uint16_t nreloc, nline; uint32_t flags; } __attribute__((packed)) section_t;
typedef struct { uint32_t orig_thunk, time, fwd, name, thunk; } import_desc_t;

static int fail(window_t *out, const char *msg) {
    if (out) { term_write(out, msg, strlen(msg)); term_write(out, "\n", 1); }
    else wm_message_box("Impossible de lancer le programme", msg);
    return -1;
}

/* Un .exe peut être abîmé ou malveillant : toute adresse lue dans le fichier
 * est vérifiée avant d'être utilisée. */
#define IMAGE_MAX (64u << 20)

/* La zone [rva, rva + len[ tient-elle dans une zone de « taille » octets ? */
static bool dans(uint32_t rva, uint32_t len, uint32_t taille) {
    return rva <= taille && len <= taille - rva;
}

/* La chaîne qui commence à rva se termine-t-elle dans l'image ? */
static bool chaine_ok(uint32_t rva, uint32_t taille) {
    while (rva < taille) if (!image[rva++]) return true;
    return false;
}

int pe_run(const char *path, window_t *out) {
    char msg[600];
    vfs_file_t *f = vfs_find(path);
    if (!f) return fail(out, "Fichier introuvable.");
    if (running) return fail(out, "Un programme Windows est déjà en cours d'exécution.");
    const uint8_t *d = f->data;
    if (f->size < 0x40 || d[0] != 'M' || d[1] != 'Z') return fail(out, "Ce fichier n'est pas un .exe valide (signature MZ absente).");
    uint32_t pe = *(uint32_t *)(d + 0x3C);
    if (!dans(pe, 24, f->size) || memcmp(d + pe, "PE\0\0", 4)) return fail(out, "En-tête PE introuvable.");
    coff_t *coff = (coff_t *)(d + pe + 4);
    if (coff->machine != 0x14C) return fail(out, "Seuls les programmes Windows 32 bits (x86) sont pris en charge pour l'instant.");
    opt32_t *opt = (opt32_t *)(coff + 1);
    uint32_t avant_dirs = sizeof(opt32_t) - sizeof opt->dirs;
    if (coff->opt_size < avant_dirs
        || !dans(pe + 24, coff->opt_size + coff->nsections * sizeof(section_t), f->size))
        return fail(out, "En-têtes du .exe tronqués.");
    if (opt->magic != 0x10B) return fail(out, "Format PE32+ (64 bits) pas encore pris en charge.");
    section_t *sec = (section_t *)((uint8_t *)opt + coff->opt_size);

    /* 1. projection en mémoire */
    uint32_t taille = opt->image_size;
    uint32_t ndirs = opt->ndirs < 16 ? opt->ndirs : 16;
    if (!taille || taille > IMAGE_MAX || opt->entry >= taille || ndirs * 8 > coff->opt_size - avant_dirs)
        return fail(out, "En-têtes du .exe incohérents.");
    uint8_t *raw = kcalloc(taille + 4096);
    if (!raw) return fail(out, "Mémoire insuffisante.");
    image = (uint8_t *)(((uintptr_t)raw + 4095) & ~4095u);
    uint32_t entetes = opt->headers_size < f->size ? opt->headers_size : f->size;
    memcpy(image, d, entetes < taille ? entetes : taille);
    for (int i = 0; i < coff->nsections; i++) {
        uint32_t n = sec[i].raw_size < sec[i].vsize || !sec[i].vsize ? sec[i].raw_size : sec[i].vsize;
        if (!dans(sec[i].raw_ptr, n, f->size)) n = f->size > sec[i].raw_ptr ? f->size - sec[i].raw_ptr : 0;
        if (!dans(sec[i].vaddr, n, taille)) goto invalide;
        memcpy(image + sec[i].vaddr, d + sec[i].raw_ptr, n);
    }

    /* 2. relocalisation */
    uint32_t delta = (uint32_t)image - opt->image_base;
    if (delta) {
        if (ndirs <= 5 || !opt->dirs[5].size) { kfree(raw); return fail(out, "Ce .exe ne contient pas de table de relocalisation."); }
        if (!dans(opt->dirs[5].rva, opt->dirs[5].size, taille)) goto invalide;
        uint32_t pos = opt->dirs[5].rva, fin = pos + opt->dirs[5].size;
        while (fin - pos >= 8) {
            uint32_t page = *(uint32_t *)(image + pos), size = *(uint32_t *)(image + pos + 4);
            if (!size) break;
            if (size < 8 || size > fin - pos) goto invalide;
            uint16_t *e = (uint16_t *)(image + pos + 8);
            for (uint32_t i = 0; i < (size - 8) / 2; i++) {
                if (e[i] >> 12 != 3) continue;
                if (!dans(page, (e[i] & 0xFFF) + 4, taille)) goto invalide;
                *(uint32_t *)(image + page + (e[i] & 0xFFF)) += delta;
            }
            pos += size;
        }
    }

    /* 3. résolution des imports vers notre couche Win32 */
    int missing = 0;
    int mlen = snprintf(msg, sizeof msg, "Fonctions Windows pas encore disponibles dans BTOS :\n");
    if (ndirs > 1 && opt->dirs[1].size) {
        for (uint32_t pos = opt->dirs[1].rva; ; pos += sizeof(import_desc_t)) {
            if (!dans(pos, sizeof(import_desc_t), taille)) goto invalide;
            import_desc_t *imp = (import_desc_t *)(image + pos);
            if (!imp->name) break;
            if (!chaine_ok(imp->name, taille)) goto invalide;
            const char *dll = (const char *)image + imp->name;
            uint32_t orig = imp->orig_thunk ? imp->orig_thunk : imp->thunk, thunk = imp->thunk;
            for (uint32_t i = 0; ; i++) {
                if (!dans(orig, (i + 1) * 4, taille) || !dans(thunk, (i + 1) * 4, taille)) goto invalide;
                uint32_t *names = (uint32_t *)(image + orig);
                uint32_t *iat = (uint32_t *)(image + thunk);
                if (!names[i]) break;
                void *fn = 0;
                const char *name = "(ordinal)";
                if (!(names[i] & 0x80000000u)) {
                    if (names[i] > taille - 2 || !chaine_ok(names[i] + 2, taille)) goto invalide;
                    name = (const char *)image + names[i] + 2;
                    fn = resolve(dll, name);
                }
                if (!fn) {
                    if (missing < 8 && mlen < (int)sizeof msg - 80)
                        mlen += snprintf(msg + mlen, sizeof msg - mlen, "  %s ! %s\n", dll, name);
                    missing++;
                }
                iat[i] = (uint32_t)fn;
            }
        }
    }
    if (missing) {
        if (missing > 8) snprintf(msg + mlen, sizeof msg - mlen, "  ... et %d autres", missing - 8);
        kfree(raw);
        return fail(out, msg);
    }

    /* 4. console : un programme console (sous-système 3) reçoit une fenêtre de terminal */
    console = out;
    if (opt->subsystem == 3 && !console) {
        console = app_terminal();
        strncpy(console->title, vfs_basename(path), sizeof console->title);
        console->icon = ICON_EXE;
        term_write(console, "\x1b" "c", 2);   /* efface l'invite */
    }
    snprintf(cmdline, sizeof cmdline, "C:%s", path);
    for (char *c = cmdline; *c; c++) if (*c == '/') *c = '\\';

    /* 5. exécution */
    kprintf("PE : %s charge a %p, point d'entree %p\n", path, image, image + opt->entry);
    running = true; exit_code = 0; console_lost = false; nallocs = 0;
    void (*entry)(void) = (void (*)(void))(image + opt->entry);
    if (__builtin_setjmp(jmp) == 0) {
        entry();
    }
    running = false;
    for (int i = 0; i < nallocs; i++) kfree(allocs[i]);
    nallocs = 0;
    kfree(raw);
    if (wm_alive(console) && !console_lost && opt->subsystem == 3) {
        snprintf(msg, sizeof msg, "\n[%s terminé, code %u]\n", vfs_basename(path), exit_code);
        term_write(console, msg, strlen(msg));
        if (!out) term_write(console, "\x1b" "p", 2);   /* réaffiche l'invite */
    }
    return exit_code;

invalide:
    kfree(raw);
    return fail(out, "Ce .exe est abîmé : une adresse sort de l'image.");
}

bool pe_running(void) { return running; }
