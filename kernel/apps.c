/* BTOS — applications intégrées : Terminal, Fichiers, Bloc-notes, À propos */
#include "disk.h"
#include "wm.h"
#include "son.h"
#include "vfs.h"
#include "pe.h"
#include "net.h"
#include "js.h"
#include "jsrun.h"

#define VERSION "0.11 « Racines »"
static const uint32_t TEXT = RGB(20, 24, 40);
static const uint32_t ACCENT = RGB(80, 120, 255);

static int utf8_put(char *d, int c) {
    if (c < 0x80) { d[0] = c; return 1; }
    d[0] = 0xC0 | (c >> 6); d[1] = 0x80 | (c & 0x3F); return 2;
}
static int utf8_prev(const char *s, int i) {
    if (i <= 0) return 0;
    i--;
    while (i > 0 && ((uint8_t)s[i] & 0xC0) == 0x80) i--;
    return i;
}
static bool in_r(rect_t r, int x, int y) { return x >= r.x && y >= r.y && x < r.x + r.w && y < r.y + r.h; }

static void button(surface_t *s, rect_t r, const char *label, bool primary) {
    fill_round(s, r.x, r.y, r.w, r.h, 9, primary ? ACCENT : RGBA(255, 255, 255, 170));
    stroke_round(s, r.x, r.y, r.w, r.h, 9, primary ? RGBA(255, 255, 255, 90) : RGBA(20, 24, 40, 40));
    draw_text_center(s, font_ui, r, label, primary ? RGB(255, 255, 255) : TEXT);
}

/* ================================================================ chemins */
static void path_resolve(const char *cwd, const char *arg, char *out, int max) {
    char tmp[256];
    if ((arg[0] == 'C' || arg[0] == 'c') && arg[1] == ':') arg += 2;
    if (arg[0] == '/' || arg[0] == '\\') strncpy(tmp, arg, sizeof tmp);
    else snprintf(tmp, sizeof tmp, "%s/%s", strcmp(cwd, "/") ? cwd : "", arg);
    for (char *c = tmp; *c; c++) if (*c == '\\') *c = '/';
    /* normalise . et .. */
    char *parts[32]; int n = 0;
    for (char *p = tmp; *p;) {
        while (*p == '/') *p++ = 0;
        if (!*p) break;
        char *start = p;
        while (*p && *p != '/') p++;
        if (*p) *p++ = 0;
        if (!strcmp(start, ".")) continue;
        if (!strcmp(start, "..")) { if (n) n--; continue; }
        if (n < 32) parts[n++] = start;
    }
    int len = 0;
    out[0] = 0;
    for (int i = 0; i < n; i++) len += snprintf(out + len, max - len, "/%s", parts[i]);
    if (!n) strcpy(out, "/");
    /* restitue la casse réelle */
    vfs_file_t *f = vfs_find(out);
    if (f) strncpy(out, f->name, max);
}

static bool ends_with(const char *s, const char *suf) {
    int a = strlen(s), b = strlen(suf);
    return a >= b && !stricmp(s + a - b, suf);
}

/* ================================================================ Terminal */
#define TL 300
#define TW 240
typedef struct {
    char lines[TL][TW];
    uint8_t color[TL];
    int n;                      /* nombre de lignes, la dernière est la ligne courante */
    char input[256]; int ilen;
    char cwd[128];
    bool reading, ready;        /* lecture en cours pour un .exe (ReadConsoleA) */
    uint8_t cur;
    js_t *js;                   /* console JavaScript active */
} term_t;

static const uint32_t con_pal[16] = {
    RGB(12, 12, 12), RGB(70, 110, 230), RGB(90, 200, 120), RGB(80, 200, 210),
    RGB(230, 80, 90), RGB(190, 110, 230), RGB(230, 180, 80), RGB(215, 220, 235),
    RGB(130, 135, 150), RGB(120, 160, 255), RGB(126, 230, 186), RGB(130, 235, 245),
    RGB(255, 120, 130), RGB(230, 150, 255), RGB(255, 225, 120), RGB(255, 255, 255),
};

static void term_paint(window_t *w, surface_t *s, rect_t c);
static void term_key(window_t *w, int k);

bool term_is(window_t *w) { return w && w->paint == term_paint; }

static int term_cols(window_t *w) {
    int cw = font_mono->glyphs['M' - 32].adv;
    int cols = (wm_client(w).w - 28) / cw;
    if (cols > TW / 2 - 4) cols = TW / 2 - 4;
    return cols < 10 ? 10 : cols;
}

static int line_chars(const char *s) { int n = 0; while (*s) { utf8_next(&s); n++; } return n; }

static void term_newline(term_t *t) {
    if (t->n == TL) {
        memmove(t->lines[0], t->lines[1], (TL - 1) * TW);
        memmove(t->color, t->color + 1, TL - 1);
        t->n--;
    }
    t->lines[t->n][0] = 0;
    t->color[t->n] = t->cur;
    t->n++;
}

static void term_prompt(window_t *w);

void term_write(window_t *w, const char *s, int len) {
    if (!wm_alive(w) || !term_is(w)) return;
    term_t *t = w->data;
    int cols = term_cols(w);
    for (int i = 0; i < len; i++) {
        uint8_t ch = s[i];
        if (ch == 0x1b && i + 1 < len) {
            i++;
            if (s[i] == 'c') { t->n = 0; term_newline(t); }
            if (s[i] == 'p') term_prompt(w);
            continue;
        }
        if (ch == '\r') continue;
        if (ch == '\n') { term_newline(t); continue; }
        if (ch == '\t') { for (int k = 0; k < 4; k++) term_write(w, " ", 1); continue; }
        if (ch < 32) continue;
        char *line = t->lines[t->n - 1];
        int l = strlen(line);
        bool lead = (ch & 0xC0) != 0x80;
        if (lead && (line_chars(line) >= cols || l >= TW - 4)) { term_newline(t); line = t->lines[t->n - 1]; l = 0; }
        line[l] = ch; line[l + 1] = 0;
        t->color[t->n - 1] = t->cur;
    }
    wm_dirty();
}

static void tprintf(window_t *w, const char *fmt, ...) {
    char buf[600];
    __builtin_va_list ap; __builtin_va_start(ap, fmt);
    int n = vsnprintf(buf, sizeof buf, fmt, ap);
    __builtin_va_end(ap);
    term_write(w, buf, n < (int)sizeof buf ? n : (int)sizeof buf - 1);
}

void term_color(window_t *w, int attr) {
    if (!term_is(w)) return;
    term_t *t = w->data;
    t->cur = attr & 15;
    if (t->n) t->color[t->n - 1] = t->cur;
}

static void term_prompt(window_t *w) {
    term_t *t = w->data;
    if (t->js) { t->cur = 14; term_write(w, "js> ", 4); t->cur = 7; return; }
    t->cur = 11;
    char p[160];
    snprintf(p, sizeof p, "btos:%s> ", t->cwd);
    term_write(w, p, strlen(p));
    t->cur = 7;
}

int term_read_line(window_t *w, char *buf, int max) {
    if (!term_is(w)) return -1;
    term_t *t = w->data;
    t->reading = true; t->ready = false; t->ilen = 0; t->input[0] = 0;
    wm_dirty();
    while (wm_alive(w) && !t->ready) wm_pump();
    if (!wm_alive(w)) return -1;
    t->reading = false;
    int n = t->ilen < max ? t->ilen : max;
    memcpy(buf, t->input, n);
    buf[n] = 0;
    t->ilen = 0; t->input[0] = 0;
    return n;
}

/* « bip » : une seconde de la (440 Hz), pour vérifier le son. */
static void cmd_bip(window_t *w) {
    uint32_t hz = snd_set_rate(48000);
    if (!hz) { tprintf(w, "Pas de carte son.\n"); return; }
    int16_t *pcm = kmalloc(hz * 4);
    if (!pcm) return;
    uint32_t reste = 0;                 /* position dans la période, en 1/hz */
    for (uint32_t i = 0; i < hz; i++) {
        /* sinus approché en entiers (Bhaskara), sur une demi-période de 32768 */
        uint32_t phase = reste * 65536 / hz;
        uint32_t x = phase & 0x7FFF, y = x * (0x8000 - x) >> 15;        /* 0 à 8192 */
        int32_t v = (int32_t)(12000u * 16 * y / (5 * 8192 * 4 - 4 * y));
        if (phase & 0x8000) v = -v;
        pcm[2 * i] = pcm[2 * i + 1] = v;
        reste = (reste + 440) % hz;
    }
    snd_push(pcm, hz);
    kfree(pcm);
    tprintf(w, "Bip : 440 Hz pendant 1 s à %u Hz.\n", hz);
}

static void cmd_help(window_t *w) {
    tprintf(w,
        "Commandes disponibles :\n"
        "  aide              affiche cette aide\n"
        "  ls [dossier]      liste les fichiers (alias : dir)\n"
        "  cd <dossier>      change de dossier\n"
        "  cat <fichier>     affiche un fichier texte (alias : type)\n"
        "  ouvrir <fichier>  ouvre un fichier ou un dossier dans son application\n"
        "  <programme.exe>   lance un programme Windows\n"
        "  echo <texte> [> fichier]  affiche un texte, ou l'écrit dans un fichier\n"
        "  md <dossier>      crée un dossier ; del <nom> supprime\n"
        "  heure             affiche la date et l'heure\n"
        "  mem               mémoire utilisée\n"
        "  reseau            état de la connexion (alias : ipconfig)\n"
        "  ping <adresse>    mesure la latence (utile pour les jeux en ligne)\n"
        "  web [adresse]     ouvre le navigateur\n"
        "  js [fichier.js]   console JavaScript, ou exécute un fichier\n"
        "  distant [ip:port] écran distant (VNC), par défaut 10.0.2.2:5905\n"
        "  ia [question]     assistant IA local (fenêtre, ou réponse ici)\n"
        "  ver               version de BTOS\n"
        "  clavier azerty|qwerty   change la disposition du clavier\n"
        "  ecran [LxH]       taille de l'écran (ex : ecran 1280x720)\n"
        "  fuseau <décalage> règle le fuseau horaire (ex : fuseau +1)\n"
        "  effacer           efface l'écran (alias : cls, clear)\n"
        "  disque            où est enregistré C:\\ ; « disque installer » ouvre l'installateur\n"
        "  usb [ejecter]     ouvre la clé USB dans C:\\USB (FAT32 ou exFAT), ou la libère\n"
        "  redemarrer, eteindre\n");
}

/* ---------- console JavaScript ---------- */
static void js_print(void *ud, const char *s, int len) { term_write((window_t *)ud, s, len); }
static void js_alert(void *ud, const char *msg) { (void)ud; wm_message_box("JavaScript", msg); }

static js_t *term_new_js(window_t *w) {
    js_host_t h; memset(&h, 0, sizeof h);
    h.ud = w; h.print = js_print; h.alert = js_alert;
    return js_new(8u << 20, &h);
}

static void js_line(window_t *w, const char *src, int len, bool show_result) {
    term_t *t = w->data;
    char res[600], err[220];
    bool ok = kjs_run(t->js, src, len, res, sizeof res, err, sizeof err);
    if (!wm_alive(w)) return;
    if (!ok) { t->cur = 12; tprintf(w, "%s\n", err); t->cur = 7; }
    else if (show_result && strcmp(res, "undefined")) { t->cur = 8; tprintf(w, "%s\n", res); t->cur = 7; }
}

static void term_exec(window_t *w, char *line) {
    term_t *t = w->data;
    while (*line == ' ') line++;
    int l = strlen(line);
    while (l && line[l - 1] == ' ') line[--l] = 0;
    if (!*line) return;
    char *arg = line;
    while (*arg && *arg != ' ') arg++;
    if (*arg) { *arg++ = 0; while (*arg == ' ') arg++; }
    char path[160];

    if (!stricmp(line, "aide") || !stricmp(line, "help") || !strcmp(line, "?")) cmd_help(w);
    else if (!stricmp(line, "effacer") || !stricmp(line, "cls") || !stricmp(line, "clear")) { t->n = 0; term_newline(t); }
    else if (!stricmp(line, "ver")) tprintf(w, "BTOS version %s — noyau 32 bits écrit de zéro.\n", VERSION);
    else if (!stricmp(line, "echo")) {
        char *gt = arg; while (*gt && *gt != '>') gt++;    /* echo texte > fichier */
        if (!*gt) gt = 0;
        if (!gt) tprintf(w, "%s\n", arg);
        else {
            char *e = gt; while (e > arg && e[-1] == ' ') e--;
            *e = 0; gt++; while (*gt == ' ') gt++;
            path_resolve(t->cwd, gt, path, sizeof path);
            char txt[300]; int n = snprintf(txt, sizeof txt, "%s\n", arg);
            if (!*gt || !vfs_write(path, txt, n)) tprintf(w, "Impossible d'écrire %s\n", gt);
        }
    }
    else if (!stricmp(line, "md") || !stricmp(line, "mkdir")) {
        path_resolve(t->cwd, arg, path, sizeof path);
        if (!*arg || !vfs_mkdir(path)) tprintf(w, "Impossible de créer %s\n", arg);
    }
    else if (!stricmp(line, "del") || !stricmp(line, "rm")) {
        path_resolve(t->cwd, arg, path, sizeof path);
        if (!*arg || !strnicmp(path, "/Systeme", 8)) tprintf(w, "Refusé : %s\n", arg);
        else if (!wm_confirm("Supprimer", "Supprimer définitivement ce fichier ou ce dossier ?")) tprintf(w, "Annulé.\n");
        else if (!vfs_remove(path)) tprintf(w, "Introuvable : %s\n", arg);
    }
    else if (!stricmp(line, "mem")) tprintf(w, "Mémoire : %u Ko utilisés sur %u Ko\n", heap_used() / 1024, heap_total() / 1024);
    else if (!stricmp(line, "heure") || !stricmp(line, "date")) {
        rtc_time_t r; rtc_read(&r);
        tprintf(w, "%02d/%02d/%d %02d:%02d:%02d (%s, UTC%s%d)\n", r.day, r.month, r.year, (r.hour + tz_offset + 24) % 24, r.min, r.sec,
                tz_name, tz_offset >= 0 ? "+" : "", tz_offset);
    }
    else if (!stricmp(line, "clavier")) {
        if (!stricmp(arg, "qwerty")) kbd_azerty = false;
        else if (!stricmp(arg, "azerty")) kbd_azerty = true;
        tprintf(w, "Clavier : %s\n", kbd_azerty ? "AZERTY (français)" : "QWERTY (US)");
    }
    else if (!stricmp(line, "fuseau")) {
        if (*arg) { int s = 1; const char *p = arg; if (*p == '+') p++; else if (*p == '-') { s = -1; p++; }
                    int v = 0; while (*p >= '0' && *p <= '9') v = v * 10 + *p++ - '0';
                    tz_offset = s * v; strcpy(tz_name, "perso"); wm_dirty(); }
        tprintf(w, "Fuseau horaire : UTC%s%d\n", tz_offset >= 0 ? "+" : "", tz_offset);
    }
    else if (!stricmp(line, "ls") || !stricmp(line, "dir")) {
        path_resolve(t->cwd, *arg ? arg : ".", path, sizeof path);
        int count = 0;
        for (int i = 0; i < vfs_count(); i++) {
            vfs_file_t *f = vfs_get(i);
            if (!vfs_in_dir(f->name, path)) continue;
            if (f->is_dir) { t->cur = 9; tprintf(w, "  [dossier]  %s\n", vfs_basename(f->name)); }
            else { t->cur = ends_with(f->name, ".exe") ? 10 : 7; tprintf(w, "  %7u o  %s\n", f->size, vfs_basename(f->name)); }
            count++;
        }
        t->cur = 7;
        if (!count) tprintf(w, "  (dossier vide ou introuvable)\n");
    }
    else if (!stricmp(line, "cd")) {
        path_resolve(t->cwd, *arg ? arg : "/", path, sizeof path);
        vfs_file_t *f = vfs_find(path);
        if (!strcmp(path, "/") || (f && f->is_dir)) strncpy(t->cwd, path, sizeof t->cwd);
        else tprintf(w, "Dossier introuvable : %s\n", path);
    }
    else if (!stricmp(line, "cat") || !stricmp(line, "type")) {
        path_resolve(t->cwd, arg, path, sizeof path);
        vfs_file_t *f = vfs_find(path);
        if (!f || f->is_dir) tprintf(w, "Fichier introuvable : %s\n", arg);
        else if (ends_with(path, ".exe")) tprintf(w, "C'est un programme : tapez son nom pour le lancer.\n");
        else { term_write(w, (const char *)f->data, f->size); tprintf(w, "\n"); }
    }
    else if (!stricmp(line, "ouvrir") || !stricmp(line, "start")) {
        path_resolve(t->cwd, arg, path, sizeof path);
        if (!vfs_find(path) && strcmp(path, "/")) tprintf(w, "Introuvable : %s\n", arg);
        else open_path(path, 0);
    }
    else if (!stricmp(line, "reseau") || !stricmp(line, "ipconfig")) {
        if (!net.up) tprintf(w, "Aucune carte réseau compatible détectée (pilote : Realtek RTL8139).\n");
        else {
            char a1[16], a2[16], a3[16], a4[16];
            ip_str(net.ip, a1); ip_str(net.mask, a2); ip_str(net.gateway, a3); ip_str(net.dns, a4);
            tprintf(w, "Carte      : %s\nMAC        : %02x:%02x:%02x:%02x:%02x:%02x\n", net.card,
                    net.mac[0], net.mac[1], net.mac[2], net.mac[3], net.mac[4], net.mac[5]);
            if (net.configured) tprintf(w, "Adresse IP : %s\nMasque     : %s\nPasserelle : %s\nDNS        : %s\n", a1, a2, a3, a4);
            else tprintf(w, "Pas d'adresse (DHCP sans réponse). Tapez « reseau dhcp » pour réessayer.\n");
            if (!stricmp(arg, "dhcp")) tprintf(w, net_dhcp() ? "DHCP : adresse obtenue.\n" : "DHCP : échec.\n");
        }
    }
    else if (!stricmp(line, "ping")) {
        char host[128]; int count = 4;
        strncpy(host, *arg ? arg : "", sizeof host);
        for (char *c = host; *c; c++) if (*c == ' ') { *c = 0; int v = 0; for (char *d = c + 1; *d >= '0' && *d <= '9'; d++) v = v * 10 + *d - '0'; if (v) count = v > 50 ? 50 : v; break; }
        uint32_t ip;
        if (!host[0]) { tprintf(w, "Usage : ping <adresse> [nombre]\n"); }
        else if (!net.configured) tprintf(w, "Pas de connexion réseau.\n");
        else if (!dns_resolve(host, &ip)) tprintf(w, "Adresse introuvable : %s\n", host);
        else {
            char a1[16]; ip_str(ip, a1);
            tprintf(w, "Ping de %s [%s] :\n", host, a1);
            int ok = 0, sum = 0, mn = 1 << 30, mx = 0;
            for (int i = 0; i < count && wm_alive(w); i++) {
                int ms = net_ping(ip, 2000);
                if (!wm_alive(w)) return;
                if (ms < 0) tprintf(w, "  Délai d'attente dépassé.\n");
                else { ok++; sum += ms; if (ms < mn) mn = ms; if (ms > mx) mx = ms; tprintf(w, "  Réponse de %s : temps=%d ms\n", a1, ms); }
                uint32_t end = ticks + 50; while ((int32_t)(end - ticks) > 0 && wm_alive(w)) wm_pump();
            }
            if (ok) tprintf(w, "Reçus %d/%d, latence min %d ms, moy %d ms, max %d ms\n", ok, count, mn, sum / ok, mx);
            else tprintf(w, "Aucune réponse (%d paquets perdus).\n", count);
        }
    }
    else if (!stricmp(line, "web")) app_browser(*arg ? arg : 0);
    else if (!stricmp(line, "ecran") || !stricmp(line, "écran")) {
        int ew = 0, eh = 0; const char *c = arg;
        while (*c >= '0' && *c <= '9') ew = ew * 10 + *c++ - '0';
        while (*c == 'x' || *c == 'X' || *c == ' ' || *c == '*') c++;
        while (*c >= '0' && *c <= '9') eh = eh * 10 + *c++ - '0';
        if (!*arg) {
            tprintf(w, "Écran : %d x %d. Tailles proposées :", screen.w, screen.h);
            for (int i = 0; screen_modes[i][0]; i++) tprintf(w, " %dx%d", screen_modes[i][0], screen_modes[i][1]);
            tprintf(w, "\n%s", gfx_can_set_mode() ? "Exemple : ecran 1280x720\n" : "Cette carte graphique ne permet pas de changer la taille.\n");
        } else if (!ew || !eh) tprintf(w, "Taille invalide (exemple : ecran 1280x720)\n");
        else if (wm_set_resolution(ew, eh)) tprintf(w, "Écran : %d x %d\n", screen.w, screen.h);
        else tprintf(w, "Impossible de passer en %d x %d sur cette machine.\n", ew, eh);
    }
    else if (!stricmp(line, "distant")) app_remote(*arg ? arg : 0);
    else if (!stricmp(line, "ia")) {
        if (!*arg) app_ai();
        else { t->cur = 10; ai_ask_terminal(w, arg); if (wm_alive(w)) t->cur = 7; }
    }
    else if (!stricmp(line, "js")) {
        if (*arg) {                                          /* js fichier.js */
            path_resolve(t->cwd, arg, path, sizeof path);
            vfs_file_t *f = vfs_find(path);
            if (!f || f->is_dir) { tprintf(w, "Fichier introuvable : %s\n", arg); return; }
            t->js = term_new_js(w);
            if (!t->js) { tprintf(w, "Mémoire insuffisante.\n"); return; }
            js_line(w, (const char *)f->data, f->size, false);
            if (wm_alive(w)) { js_free(t->js); t->js = 0; }
        } else {
            t->js = term_new_js(w);
            if (!t->js) { tprintf(w, "Mémoire insuffisante.\n"); return; }
            t->cur = 14; tprintf(w, "Console JavaScript de BTOS (moteur écrit de zéro).\n");
            t->cur = 8; tprintf(w, "Tapez du JavaScript, par exemple : [1,2,3].map(x => x * 2)\nTapez .quitter pour revenir au terminal.\n");
            t->cur = 7;
        }
    }
    else if (!stricmp(line, "disque") && !stricmp(arg, "installer")) app_installer();
    else if (!stricmp(line, "usb")) {
        char msg[300];
        if (!stricmp(arg, "ejecter") || !stricmp(arg, "éjecter")) usb_eject(msg, sizeof msg);
        else { tprintf(w, "Recherche des clés USB...\n"); usb_mount(msg, sizeof msg); }
        tprintf(w, "%s\n", msg);
        wm_notify(msg);
    }
    else if (!stricmp(line, "disque")) {
        tprintf(w, "%s\n", storage_info());
        for (int i = 0; i < disk_count(); i++) tprintf(w, "  disque %d : %s, %u Mo (%s)\n", i, disk_get(i)->model, (uint32_t)(disk_get(i)->sectors / 2048),
                                        disk_get(i)->kind == DISK_AHCI ? "SATA" : disk_get(i)->kind == DISK_USB ? "clé USB" : "IDE");
        if (!disk_count()) tprintf(w, "  aucun disque IDE ou SATA détecté\n");
    }
    else if (!stricmp(line, "bip")) cmd_bip(w);
    else if (!stricmp(line, "redemarrer")) reboot();
    else if (!stricmp(line, "eteindre")) power_off();
    else {
        /* programme ? on accepte « bonjour », « bonjour.exe », « Programmes\bonjour.exe » */
        char name[160];
        snprintf(name, sizeof name, "%s%s", line, ends_with(line, ".exe") ? "" : ".exe");
        path_resolve(t->cwd, name, path, sizeof path);
        if (!vfs_find(path)) { char alt[160]; snprintf(alt, sizeof alt, "/Programmes/%s", name); path_resolve("/", alt, path, sizeof path); }
        if (vfs_find(path)) pe_run(path, w);
        else tprintf(w, "Commande inconnue : %s (tapez « aide »)\n", line);
    }
}

static void term_key(window_t *w, int k) {
    term_t *t = w->data;
    if (k == '\b') { if (t->ilen) { t->ilen = utf8_prev(t->input, t->ilen); t->input[t->ilen] = 0; } return; }
    if (k == '\n') {
        char line[256];
        strcpy(line, t->input);
        uint8_t c = t->cur; t->cur = 15;
        term_write(w, t->input, t->ilen);
        t->cur = c;
        term_write(w, "\n", 1);
        if (t->reading) { t->ready = true; return; }
        t->ilen = 0; t->input[0] = 0;
        if (pe_running()) return;           /* pas de commande pendant qu'un .exe tourne */
        if (t->js) {
            if (!strcmp(line, ".quitter") || !strcmp(line, ".exit")) { js_free(t->js); t->js = 0; }
            else js_line(w, line, strlen(line), true);
            if (wm_alive(w)) term_prompt(w);
            return;
        }
        term_exec(w, line);
        if (wm_alive(w)) term_prompt(w);
        return;
    }
    if (k >= 32 && k < 256 && k != 127 && t->ilen < 250) {
        t->ilen += utf8_put(t->input + t->ilen, k);
        t->input[t->ilen] = 0;
    }
}

static void term_paint(window_t *w, surface_t *s, rect_t c) {
    term_t *t = w->data;
    fill_round(s, c.x, c.y, c.w, c.h, 10, RGBA(14, 17, 32, 218));
    int lh = font_mono->height + 2;
    int rows = (c.h - 20) / lh;
    bool show_input = t->reading || !pe_running();
    int first = t->n - rows; if (first < 0) first = 0;
    int y = c.y + 10;
    for (int i = first; i < t->n; i++) {
        draw_text(s, font_mono, c.x + 14, y, t->lines[i], con_pal[t->color[i] & 15]);
        if (i == t->n - 1 && show_input) {
            int x = c.x + 14 + text_width(font_mono, t->lines[i]);
            draw_text(s, font_mono, x, y, t->input, RGB(255, 255, 255));
            x += text_width(font_mono, t->input);
            fill_rect(s, x + 1, y + 2, 8, font_mono->height - 3, RGBA(126, 230, 186, 200));
        }
        y += lh;
    }
}

window_t *app_terminal(void) {
    window_t *w = wm_open("Terminal", ICON_TERMINAL, 680, 430);
    term_t *t = kcalloc(sizeof *t);
    strcpy(t->cwd, "/");
    t->cur = 7;
    w->data = t; w->paint = term_paint; w->key = term_key;
    term_newline(t);
    t->cur = 14; tprintf(w, "BTOS %s\n", VERSION);
    t->cur = 8; tprintf(w, "Tapez « aide » pour la liste des commandes.\n\n");
    t->cur = 7;
    term_prompt(w);
    return w;
}

/* ================================================================ Fichiers */
typedef struct { char dir[128]; int sel; } files_t;
#define CELL_W 104
#define CELL_H 100

static int file_icon(vfs_file_t *f) {
    if (f->is_dir) return ICON_FOLDER;
    if (ends_with(f->name, ".exe")) return ICON_EXE;
    if (ends_with(f->name, ".txt") || ends_with(f->name, ".md") || ends_with(f->name, ".ini")) return ICON_TEXT;
    return ICON_FILE;
}

/* liste les entrées du dossier courant dans out[] ; renvoie leur nombre */
static int files_list(files_t *fs, vfs_file_t **out, int max) {
    int n = 0;
    for (int pass = 0; pass < 2; pass++)                      /* dossiers d'abord */
        for (int i = 0; i < vfs_count() && n < max; i++) {
            vfs_file_t *f = vfs_get(i);
            if (f->is_dir == (pass == 0) && vfs_in_dir(f->name, fs->dir)) out[n++] = f;
        }
    return n;
}

static rect_t files_cell(rect_t c, int i) {
    int cols = (c.w - 24) / CELL_W; if (cols < 1) cols = 1;
    return (rect_t){ 12 + (i % cols) * CELL_W, 64 + (i / cols) * CELL_H, CELL_W - 6, CELL_H - 6 };
}

static void files_paint(window_t *w, surface_t *s, rect_t c) {
    files_t *fs = w->data;
    /* barre d'outils */
    fill_round(s, c.x, c.y, c.w, 46, 10, RGBA(255, 255, 255, 120));
    button(s, (rect_t){ c.x + 8, c.y + 7, 40, 32 }, "<", false);
    fill_round(s, c.x + 56, c.y + 7, c.w - 64, 32, 9, RGBA(255, 255, 255, 190));
    char p[160]; snprintf(p, sizeof p, "C:%s", fs->dir);
    for (char *q = p; *q; q++) if (*q == '/') *q = '\\';
    draw_text(s, font_ui, c.x + 68, c.y + 7 + (32 - font_ui->height) / 2, p, TEXT);
    /* contenu */
    fill_round(s, c.x, c.y + 54, c.w, c.h - 54, 10, RGBA(255, 255, 255, 95));
    vfs_file_t *items[64];
    int n = files_list(fs, items, 64);
    for (int i = 0; i < n; i++) {
        rect_t r = files_cell(c, i);
        r.x += c.x; r.y += c.y;
        if (i == fs->sel) fill_round(s, r.x, r.y, r.w, r.h, 10, RGBA(80, 120, 255, 70));
        draw_icon(s, file_icon(items[i]), r.x + (r.w - 48) / 2, r.y + 8, 48);
        const char *name = vfs_basename(items[i]->name);
        char shortn[40]; strncpy(shortn, name, 15);
        if (strlen(name) > 14) strcpy(shortn + 12, "...");
        draw_text_center(s, font_ui, (rect_t){ r.x, r.y + 62, r.w, 22 }, shortn, TEXT);
    }
    char st[48]; snprintf(st, sizeof st, "%d élément%s", n, n > 1 ? "s" : "");
    draw_text(s, font_ui, c.x + 14, c.y + c.h - font_ui->height - 8, st, RGBA(20, 24, 40, 160));
}

static void files_go(window_t *w, const char *dir) {
    files_t *fs = w->data;
    strncpy(fs->dir, dir, sizeof fs->dir);
    fs->sel = -1;
    snprintf(w->title, sizeof w->title, "Fichiers — %s", strcmp(dir, "/") ? vfs_basename(dir) : "Ordinateur");
}

static void files_up(window_t *w) {
    files_t *fs = w->data;
    char p[128]; path_resolve(fs->dir, "..", p, sizeof p);
    files_go(w, p);
}

static void files_mouse(window_t *w, int ev, int x, int y) {
    files_t *fs = w->data;
    if (ev != EV_DOWN && ev != EV_DBLCLICK) return;
    rect_t c = wm_client(w);
    if (in_r((rect_t){ 8, 7, 40, 32 }, x, y)) { files_up(w); return; }
    vfs_file_t *items[64];
    int n = files_list(fs, items, 64);
    fs->sel = -1;
    for (int i = 0; i < n; i++)
        if (in_r(files_cell(c, i), x, y)) {
            fs->sel = i;
            if (ev == EV_DBLCLICK) {
                if (items[i]->is_dir) files_go(w, items[i]->name);
                else open_path(items[i]->name, 0);
            }
            return;
        }
}

static void files_key(window_t *w, int k) {
    files_t *fs = w->data;
    vfs_file_t *items[64];
    int n = files_list(fs, items, 64);
    if (k == '\b') files_up(w);
    else if (k == KEY_RIGHT || k == KEY_DOWN) fs->sel = fs->sel + 1 < n ? fs->sel + 1 : n - 1;
    else if (k == KEY_LEFT || k == KEY_UP) fs->sel = fs->sel > 0 ? fs->sel - 1 : 0;
    else if (k == '\n' && fs->sel >= 0 && fs->sel < n) {
        if (items[fs->sel]->is_dir) files_go(w, items[fs->sel]->name);
        else open_path(items[fs->sel]->name, 0);
    }
}

window_t *app_files(const char *dir) {
    window_t *w = wm_open("Fichiers", ICON_FILES, 640, 440);
    w->data = kcalloc(sizeof(files_t));
    w->paint = files_paint; w->mouse = files_mouse; w->key = files_key;
    files_go(w, dir);
    return w;
}

/* ================================================================ Bloc-notes */
#define NOTE_MAX 16384
typedef struct { char path[128]; char *buf; int len, cur; bool modified; } notes_t;

static rect_t notes_save_btn(rect_t c) { return (rect_t){ c.w - 128, 7, 120, 32 }; }

static void notes_paint(window_t *w, surface_t *s, rect_t c) {
    notes_t *n = w->data;
    fill_round(s, c.x, c.y, c.w, 46, 10, RGBA(255, 255, 255, 120));
    char t[160];
    snprintf(t, sizeof t, "%s%s", n->path[0] ? vfs_basename(n->path) : "Sans titre", n->modified ? " •" : "");
    draw_text(s, font_bold, c.x + 14, c.y + (46 - font_bold->height) / 2, t, TEXT);
    rect_t b = notes_save_btn(c); b.x += c.x; b.y += c.y;
    button(s, b, "Enregistrer", true);

    rect_t a = { c.x, c.y + 54, c.w, c.h - 54 };
    fill_round(s, a.x, a.y, a.w, a.h, 10, RGBA(255, 255, 255, 205));
    surface_t clip = *s;
    set_clip(&clip, (rect_t){ a.x + 4, a.y + 4, a.w - 8, a.h - 8 });
    /* rendu avec retour à la ligne automatique ; on repère la position du curseur */
    int lh = font_ui->height + 3;
    int x = a.x + 16, y = a.y + 12, maxx = a.x + a.w - 18;
    int cx = x, cy = y;
    /* défilement simple : on saute les premières lignes si le curseur est trop bas */
    int total_lines = 1; { int xx = x; for (int i = 0; i < n->len;) { const char *p = n->buf + i; int ch = utf8_next(&p);
        int adv = ch == '\n' ? 0 : font_ui->glyphs[(ch < 32 || ch > 255 ? '?' : ch) - 32].adv;
        if (ch == '\n' || xx + adv > maxx) { total_lines++; xx = a.x + 16; } if (ch != '\n') xx += adv; i = p - n->buf; if (i >= n->cur) break; } }
    int visible = (a.h - 24) / lh;
    int skip = total_lines > visible ? total_lines - visible : 0;
    y -= skip * lh;
    char ch_s[4];
    for (int i = 0; i <= n->len; ) {
        if (i == n->cur) { cx = x; cy = y; }
        if (i == n->len) break;
        const char *p = n->buf + i;
        int ch = utf8_next(&p);
        int nb = p - (n->buf + i);
        if (ch == '\n') { x = a.x + 16; y += lh; i += nb; continue; }
        int adv = font_ui->glyphs[(ch < 32 || ch > 255 ? '?' : ch) - 32].adv;
        if (x + adv > maxx) { x = a.x + 16; y += lh; if (i == n->cur) { cx = x; cy = y; } }
        memcpy(ch_s, n->buf + i, nb); ch_s[nb] = 0;
        if (y > a.y - lh && y < a.y + a.h) draw_text(&clip, font_ui, x, y, ch_s, TEXT);
        x += adv; i += nb;
    }
    if (w == wm_focused()) fill_rect(&clip, cx, cy + 1, 2, font_ui->height - 1, ACCENT);
}

static void notes_save(window_t *w) {
    notes_t *n = w->data;
    if (!n->path[0]) {
        int k = 1;
        do { snprintf(n->path, sizeof n->path, k == 1 ? "/Documents/Sans titre.txt" : "/Documents/Sans titre %d.txt", k); k++; }
        while (vfs_find(n->path));
    }
    vfs_write(n->path, n->buf, n->len);
    n->modified = false;
    snprintf(w->title, sizeof w->title, "Bloc-notes — %s", vfs_basename(n->path));
    char m[160]; snprintf(m, sizeof m, "Enregistré : %s", n->path);
    wm_notify(m);
}

static void notes_key(window_t *w, int k) {
    notes_t *n = w->data;
    if (k == KEY_LEFT) n->cur = utf8_prev(n->buf, n->cur);
    else if (k == KEY_RIGHT) { if (n->cur < n->len) { const char *p = n->buf + n->cur; utf8_next(&p); n->cur = p - n->buf; } }
    else if (k == KEY_HOME) { while (n->cur > 0 && n->buf[n->cur - 1] != '\n') n->cur--; }
    else if (k == KEY_END) { while (n->cur < n->len && n->buf[n->cur] != '\n') n->cur++; }
    else if (k == '\b') {
        if (!n->cur) return;
        int p = utf8_prev(n->buf, n->cur);
        memmove(n->buf + p, n->buf + n->cur, n->len - n->cur);
        n->len -= n->cur - p; n->cur = p; n->modified = true;
    } else if (k == KEY_DEL) {
        if (n->cur >= n->len) return;
        const char *q = n->buf + n->cur; utf8_next(&q);
        int nb = q - (n->buf + n->cur);
        memmove(n->buf + n->cur, n->buf + n->cur + nb, n->len - n->cur - nb);
        n->len -= nb; n->modified = true;
    } else if ((k == '\n' || k == '\t' || (k >= 32 && k < 256 && k != 127)) && n->len < NOTE_MAX - 4) {
        char e[4]; int nb = k == '\t' ? (e[0] = ' ', 1) : utf8_put(e, k);
        memmove(n->buf + n->cur + nb, n->buf + n->cur, n->len - n->cur);
        memcpy(n->buf + n->cur, e, nb);
        n->len += nb; n->cur += nb; n->modified = true;
    }
}

static void notes_mouse(window_t *w, int ev, int x, int y) {
    if (ev == EV_DOWN && in_r(notes_save_btn(wm_client(w)), x, y)) notes_save(w);
}

window_t *app_notes(const char *path) {
    window_t *w = wm_open("Bloc-notes", ICON_NOTES, 600, 440);
    notes_t *n = kcalloc(sizeof *n);
    n->buf = kcalloc(NOTE_MAX);
    if (path) {
        vfs_file_t *f = vfs_find(path);
        strncpy(n->path, path, sizeof n->path);
        if (f) {
            /* convertit les octets Latin-1 isolés en UTF-8 */
            for (uint32_t i = 0; i < f->size && n->len < NOTE_MAX - 4; ) {
                const char *p = (const char *)f->data + i;
                int ch = utf8_next(&p);
                i = (const uint8_t *)p - f->data;
                if (ch == '\r') continue;
                n->len += utf8_put(n->buf + n->len, ch > 255 ? '?' : ch);
            }
        }
        snprintf(w->title, sizeof w->title, "Bloc-notes — %s", vfs_basename(path));
    }
    w->data = n; w->paint = notes_paint; w->key = notes_key; w->mouse = notes_mouse;
    return w;
}

/* ================================================================ À propos */
static void about_paint(window_t *w, surface_t *s, rect_t c) {
    (void)w;
    fill_round(s, c.x, c.y, c.w, c.h, 10, RGBA(255, 255, 255, 150));
    draw_icon(s, ICON_PRISM, c.x + (c.w - 96) / 2, c.y + 18, 96);
    draw_text_center(s, font_big, (rect_t){ c.x, c.y + 120, c.w, 36 }, "BTOS", TEXT);
    draw_text_center(s, font_ui, (rect_t){ c.x, c.y + 156, c.w, 20 }, "Version " VERSION, RGBA(20, 24, 40, 170));
    draw_text_center(s, font_ui, (rect_t){ c.x, c.y + 186, c.w, 20 }, "Un système d'exploitation écrit de zéro,", TEXT);
    draw_text_center(s, font_ui, (rect_t){ c.x, c.y + 206, c.w, 20 }, "ni Linux, ni Windows.", TEXT);
    char l1[96], l2[96], l3[96];
    snprintf(l1, sizeof l1, "Mémoire : %u Mo utilisés / %u Mo", heap_used() >> 20, heap_total() >> 20);
    snprintf(l2, sizeof l2, "Écran : %d × %d   •   Allumé depuis %u s", screen.w, screen.h, ticks / 100);
    snprintf(l3, sizeof l3, "Compatibilité .exe : %d fonctions Win32", pe_export_count());
    fill_round(s, c.x + 20, c.y + 240, c.w - 40, 82, 10, RGBA(255, 255, 255, 140));
    draw_text_center(s, font_ui, (rect_t){ c.x, c.y + 248, c.w, 22 }, l1, TEXT);
    draw_text_center(s, font_ui, (rect_t){ c.x, c.y + 270, c.w, 22 }, l2, TEXT);
    draw_text_center(s, font_ui, (rect_t){ c.x, c.y + 292, c.w, 22 }, l3, TEXT);
}

window_t *app_about(void) {
    window_t *w = wm_open("À propos de BTOS", ICON_ABOUT, 440, 390);
    w->paint = about_paint;
    w->resizable = false;
    return w;
}

/* ================================================================ taille de l'écran */
const int screen_modes[][2] = {
    { 800, 600 }, { 1024, 768 }, { 1280, 720 }, { 1280, 800 }, { 1280, 1024 },
    { 1360, 768 }, { 1440, 900 }, { 1600, 900 }, { 1680, 1050 }, { 1920, 1080 }, { 0, 0 }
};
#define NMODES 10

static rect_t mode_btn(rect_t c, int i) {
    int bw = (c.w - 60) / 2;
    return (rect_t){ c.x + 20 + (i % 2) * (bw + 20), c.y + 70 + (i / 2) * 46, bw, 36 };
}

static void screen_paint(window_t *w, surface_t *s, rect_t c) {
    (void)w;
    fill_round(s, c.x, c.y, c.w, c.h, 10, RGBA(255, 255, 255, 150));
    char t[80];
    snprintf(t, sizeof t, "Taille actuelle : %d × %d", screen.w, screen.h);
    draw_text(s, font_bold, c.x + 20, c.y + 22, t, TEXT);
    if (!gfx_can_set_mode()) {
        draw_text(s, font_ui, c.x + 20, c.y + 60, "La carte graphique de cet ordinateur ne permet pas", TEXT);
        draw_text(s, font_ui, c.x + 20, c.y + 80, "encore de changer la taille (possible dans QEMU", TEXT);
        draw_text(s, font_ui, c.x + 20, c.y + 100, "et VirtualBox).", TEXT);
        return;
    }
    for (int i = 0; i < NMODES; i++) {
        rect_t r = mode_btn(c, i);
        bool cur = screen_modes[i][0] == screen.w && screen_modes[i][1] == screen.h;
        fill_round(s, r.x, r.y, r.w, r.h, 10, cur ? RGB(80, 120, 255) : RGBA(255, 255, 255, 190));
        snprintf(t, sizeof t, "%d × %d", screen_modes[i][0], screen_modes[i][1]);
        draw_text_center(s, font_ui, r, t, cur ? RGB(255, 255, 255) : TEXT);
    }
}

static void screen_mouse(window_t *w, int ev, int x, int y) {
    if (ev != EV_DOWN || !gfx_can_set_mode()) return;
    rect_t c = wm_client(w); c.x = c.y = 0;
    for (int i = 0; i < NMODES; i++) {
        rect_t r = mode_btn(c, i);
        if (x < r.x || y < r.y || x >= r.x + r.w || y >= r.y + r.h) continue;
        if (!wm_set_resolution(screen_modes[i][0], screen_modes[i][1]))
            wm_notify("Cette taille n'est pas possible sur cette machine.");
        wm_dirty();
        return;
    }
}

window_t *app_screen(void) {
    window_t *w = wm_open("Taille de l'écran", ICON_SCREEN, 420, 366);
    w->paint = screen_paint; w->mouse = screen_mouse;
    w->resizable = false;
    return w;
}

/* ================================================================ ouverture d'un fichier */
void open_path(const char *path, window_t *console) {
    vfs_file_t *f = vfs_find(path);
    if (!strcmp(path, "/") || (f && f->is_dir)) { app_files(path); return; }
    if (!f) { wm_message_box("Fichier introuvable", path); return; }
    if (ends_with(path, ".exe")) { pe_run(path, console); return; }
    app_notes(path);
}

/* ================================================================ Terminal de BTIA */
static window_t *btia_term;

int term_run_capture(const char *cmd, char *out, int max) {
    if (!wm_alive(btia_term)) {
        btia_term = app_terminal();
        strcpy(btia_term->title, "Terminal de BTIA");
    }
    term_t *t = btia_term->data;
    int start = t->n - 1;                     /* ligne d'invite courante */
    char line[256]; strncpy(line, cmd, sizeof line);
    uint8_t c = t->cur; t->cur = 15;
    term_write(btia_term, line, strlen(line));
    t->cur = c;
    term_write(btia_term, "\n", 1);
    term_exec(btia_term, line);
    int k = 0; out[0] = 0;
    if (!wm_alive(btia_term)) return 0;
    for (int i = start + 1; i < t->n && k < max - 2; i++) {
        int l = strlen(t->lines[i]);
        if (i == t->n - 1 && !l) break;
        if (k + l + 2 > max) break;
        memcpy(out + k, t->lines[i], l); k += l; out[k++] = '\n';
    }
    out[k] = 0;
    term_prompt(btia_term);
    return k;
}

const char *btos_version(void) { return VERSION; }
