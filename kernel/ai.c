/* BTOS — Assistant IA : discute avec un modèle d'IA qui tourne en local sur le PC hôte
 * grâce à Ollama (http://10.0.2.2:11434 vu depuis QEMU). Rien ne part sur Internet.
 * Écrit de zéro : requête HTTP POST, réponse « chunked » lue en continu, lignes JSON. */
#include "wm.h"
#include "net.h"
#include "vfs.h"
#include "js.h"
#include "jsrun.h"

#define SLOT 2
#define AI_HOST "10.0.2.2"
#define AI_PORT 11434
#define MAXMSG 200
#define BAR_H 46
#define INPUT_H 52

static const char *SYSTEM_PROMPT =
    "Tu es BTIA, l'intelligence artificielle intégrée à BTOS, un système d'exploitation écrit de zéro par deux amis. "
    "Tu tournes en local sur leur PC. Réponds en français, clairement, sauf si on te parle une autre langue. "
    "Tu as accès à tout BTOS grâce à des outils : fichiers (dossiers /Documents, /Programmes, /Systeme), Terminal, "
    "JavaScript, applications, fenêtres et réglages. Quand on te demande d'agir sur l'ordinateur, utilise les outils "
    "au lieu d'expliquer comment faire, puis résume ce que tu as fait. Les fichiers sont gardés en mémoire jusqu'au "
    "redémarrage. Tu ne peux pas modifier le code compilé du noyau pendant qu'il tourne, mais tu peux créer et "
    "lancer des programmes JavaScript (.js) et modifier les fichiers et réglages.";

/* outils proposés au modèle (format « function calling » d'Ollama) */
#define TOOL(n, d, props, req) "{\"type\":\"function\",\"function\":{\"name\":\"" n "\",\"description\":\"" d "\",\"parameters\":{\"type\":\"object\",\"properties\":{" props "},\"required\":[" req "]}}}"
#define P(n, d) "\"" n "\":{\"type\":\"string\",\"description\":\"" d "\"}"
static const char *TOOLS =
    "[" TOOL("lister_fichiers", "Liste le contenu d'un dossier de BTOS.", P("dossier", "chemin, par exemple / ou /Documents"), "\"dossier\"")
    "," TOOL("lire_fichier", "Lit le contenu d'un fichier texte de BTOS.", P("chemin", "chemin complet du fichier"), "\"chemin\"")
    "," TOOL("ecrire_fichier", "Crée ou remplace un fichier (les dossiers manquants sont créés).", P("chemin", "chemin complet") "," P("contenu", "texte du fichier"), "\"chemin\",\"contenu\"")
    "," TOOL("supprimer", "Supprime un fichier ou un dossier (l'utilisateur doit confirmer).", P("chemin", "chemin complet"), "\"chemin\"")
    "," TOOL("commande_terminal", "Exécute une commande du Terminal de BTOS et renvoie ce qu'elle affiche (commandes : ls, cat, cd, mem, ver, heure, reseau, ping, js fichier.js, web adresse, clavier, fuseau...).", P("commande", "la commande à exécuter"), "\"commande\"")
    "," TOOL("executer_javascript", "Exécute du JavaScript avec le moteur de BTOS ; console.log renvoie du texte.", P("code", "le code JavaScript"), "\"code\"")
    "," TOOL("ouvrir", "Ouvre une application (terminal, fichiers, navigateur, bloc-notes, a-propos, ecran-distant), un fichier ou une adresse web.", P("cible", "nom d'application, chemin de fichier ou adresse https://..."), "\"cible\"")
    "," TOOL("fenetres", "Liste les fenêtres ouvertes.", "", "")
    "," TOOL("fermer_fenetre", "Ferme une fenêtre d'après son titre.", P("titre", "titre ou partie du titre"), "\"titre\"")
    "," TOOL("changer_reglage", "Change un réglage : fond_ecran (violet, ocean, foret, coucher, nuit), clavier (azerty, qwerty), fuseau (décalage horaire, ex. 1).", P("nom", "fond_ecran, clavier ou fuseau") "," P("valeur", "nouvelle valeur"), "\"nom\",\"valeur\"")
    "," TOOL("infos_systeme", "Donne l'état de BTOS : version, mémoire, réseau, écran, heure, fichiers.", "", "")
    "," TOOL("notifier", "Affiche une notification à l'écran.", P("texte", "le message"), "\"texte\"")
    "," TOOL("alimentation", "Éteint ou redémarre l'ordinateur (l'utilisateur doit confirmer).", P("action", "eteindre ou redemarrer"), "\"action\"")
    "]";

/* ================================================================ outils JSON */
static int json_escape(const char *s, char *out, int max) {
    int k = 0;
    for (; *s && k < max - 8; s++) {
        uint8_t c = *s;
        if (c == '"' || c == '\\') { out[k++] = '\\'; out[k++] = c; }
        else if (c == '\n') { out[k++] = '\\'; out[k++] = 'n'; }
        else if (c == '\r') { out[k++] = '\\'; out[k++] = 'r'; }
        else if (c == '\t') { out[k++] = '\\'; out[k++] = 't'; }
        else if (c < 32) k += snprintf(out + k, max - k, "\\u%04x", c);
        else out[k++] = c;
    }
    out[k] = 0;
    return k;
}

static bool strchr_k(const char *s, char c) { for (; *s; s++) if (*s == c) return true; return false; }
static int hexd(int c) { c |= 32; return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : 0; }
static void put_cp(char *o, int *k, int max, int cp) {
    if (*k > max - 5) return;
    if (cp < 0x80) o[(*k)++] = cp;
    else if (cp < 0x800) { o[(*k)++] = 0xC0 | (cp >> 6); o[(*k)++] = 0x80 | (cp & 63); }
    else if (cp < 0x10000) { o[(*k)++] = 0xE0 | (cp >> 12); o[(*k)++] = 0x80 | ((cp >> 6) & 63); o[(*k)++] = 0x80 | (cp & 63); }
    else { o[(*k)++] = 0xF0 | (cp >> 18); o[(*k)++] = 0x80 | ((cp >> 12) & 63); o[(*k)++] = 0x80 | ((cp >> 6) & 63); o[(*k)++] = 0x80 | (cp & 63); }
}

/* valeur texte d'une clé JSON (première occurrence après `from`) ; renvoie la position de fin ou -1 */
static int json_str(const char *s, int len, int from, const char *key, char *out, int max) {
    char pat[40]; int pl = snprintf(pat, sizeof pat, "\"%s\":", key);
    for (int i = from; i + pl < len; i++) {
        if (strncmp(s + i, pat, pl)) continue;
        int p = i + pl;
        while (p < len && s[p] == ' ') p++;
        if (p >= len || s[p] != '"') continue;
        p++;
        int k = 0;
        while (p < len && s[p] != '"') {
            if (s[p] == '\\' && p + 1 < len) {
                char e = s[++p];
                if (e == 'n') { if (k < max - 1) out[k++] = '\n'; }
                else if (e == 't') { if (k < max - 1) out[k++] = '\t'; }
                else if (e == 'r') { }
                else if (e == 'u' && p + 4 < len) {
                    int cp = hexd(s[p + 1]) << 12 | hexd(s[p + 2]) << 8 | hexd(s[p + 3]) << 4 | hexd(s[p + 4]);
                    p += 4;
                    if (cp >= 0xD800 && cp < 0xDC00 && p + 6 < len && s[p + 1] == '\\' && s[p + 2] == 'u') {
                        int lo = hexd(s[p + 3]) << 12 | hexd(s[p + 4]) << 8 | hexd(s[p + 5]) << 4 | hexd(s[p + 6]);
                        cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00); p += 6;
                    }
                    put_cp(out, &k, max, cp);
                } else if (k < max - 1) out[k++] = e;
                p++;
                continue;
            }
            if (k < max - 1) out[k++] = s[p];
            p++;
        }
        out[k] = 0;
        return p;
    }
    return -1;
}

/* ================================================================ client HTTP vers Ollama */
typedef bool (*line_cb)(void *ud, const char *line, int len);    /* false = arrêter */

/* envoie une requête et appelle `cb` pour chaque ligne du corps. Renvoie le code HTTP (0 = échec de connexion). */
static int ai_request(const char *method, const char *path, const char *body, line_cb cb, void *ud, char *err, int emax) {
    uint32_t ip;
    if (!net.configured) { snprintf(err, emax, "pas de connexion réseau"); return 0; }
    ip_parse(AI_HOST, &ip);
    int prev = tcp_use(SLOT);
    int status = 0;
    if (!tcp_connect(ip, AI_PORT)) { tcp_use(prev); snprintf(err, emax, "IA locale introuvable"); return 0; }
    int bl = body ? strlen(body) : 0;
    char hdr[300];
    int hl = snprintf(hdr, sizeof hdr, "%s %s HTTP/1.1\r\nHost: localhost:%d\r\nContent-Type: application/json\r\n"
                      "Content-Length: %d\r\nConnection: close\r\n\r\n", method, path, AI_PORT, bl);
    if (!tcp_send(hdr, hl) || (bl && !tcp_send(body, bl))) { tcp_close(); tcp_use(prev); snprintf(err, emax, "connexion interrompue"); return 0; }

    /* lecture : en-têtes, puis corps (éventuellement « chunked »), découpé en lignes */
    int cap = 8192, n = 0; char *line = kmalloc(cap);
    char hbuf[2048]; int hn = 0; bool in_body = false, chunked = false;
    int chunk_left = -1; char szbuf[16]; int szn = 0; int crlf_skip = 0;
    uint8_t buf[2048];
    bool go = true;
    while (go) {
        tcp_use(SLOT);
        int k = tcp_read(buf, sizeof buf, 180000);          /* un modèle peut mettre du temps à se charger */
        if (k <= 0) break;
        for (int i = 0; i < k && go; i++) {
            uint8_t c = buf[i];
            if (!in_body) {
                if (hn < (int)sizeof hbuf - 1) hbuf[hn++] = c;
                if (hn >= 4 && !memcmp(hbuf + hn - 4, "\r\n\r\n", 4)) {
                    hbuf[hn] = 0;
                    in_body = true;
                    if (hn > 12) status = (hbuf[9] - '0') * 100 + (hbuf[10] - '0') * 10 + (hbuf[11] - '0');
                    for (int j = 0; j + 26 < hn; j++) if (!strnicmp(hbuf + j, "transfer-encoding: chunked", 26)) chunked = true;
                }
                continue;
            }
            if (chunked) {
                if (crlf_skip) { crlf_skip--; continue; }
                if (chunk_left <= 0) {                        /* lecture de la taille du morceau */
                    if (c == '\r') continue;
                    if (c != '\n') { if (szn < 15) szbuf[szn++] = c; continue; }
                    int v = 0; for (int j = 0; j < szn; j++) { if (szbuf[j] == ';') break; v = v * 16 + hexd(szbuf[j]); }
                    szn = 0;
                    if (v == 0) { go = false; break; }
                    chunk_left = v;
                    continue;
                }
                chunk_left--;
                if (!chunk_left) crlf_skip = 2;
            }
            if (c == '\n') {
                line[n] = 0;
                tcp_use(prev);
                if (n && !cb(ud, line, n)) go = false;
                tcp_use(SLOT);
                n = 0;
            } else {
                if (n + 2 > cap) { int nc = cap * 2; char *nl = kmalloc(nc); memcpy(nl, line, n); kfree(line); line = nl; cap = nc; }
                line[n++] = c;
            }
        }
    }
    if (n) { line[n] = 0; tcp_use(prev); cb(ud, line, n); }
    kfree(line);
    tcp_use(SLOT); tcp_close(); tcp_use(prev);
    if (!status) snprintf(err, emax, "pas de réponse de l'IA locale");
    return status;
}

/* ================================================================ conversation */
enum { R_USER, R_AI, R_INFO, R_TOOL };
typedef struct {
    int role; char *text; int len, cap;
    char *calls;                   /* R_AI : appels d'outils demandés par le modèle (JSON brut) */
    char label[160];               /* R_TOOL : ce qui est affiché à l'écran */
} msg_t;

typedef struct {
    window_t *win;
    msg_t m[MAXMSG]; int n;
    char input[2048]; int ilen;
    bool busy, stop, no_tools;
    char models[16][64]; int nmodels, sel;
    int scroll;
    char status[120];
} chat_t;

static chat_t C;

static void msg_free(msg_t *m) { kfree(m->text); if (m->calls) kfree(m->calls); }

static msg_t *msg_add(int role, const char *t) {
    if (C.n == MAXMSG) { msg_free(&C.m[0]); memmove(C.m, C.m + 1, (MAXMSG - 1) * sizeof(msg_t)); C.n--; }
    msg_t *m = &C.m[C.n++];
    memset(m, 0, sizeof *m);
    m->role = role;
    m->len = strlen(t); m->cap = m->len + 256;
    m->text = kmalloc(m->cap);
    memcpy(m->text, t, m->len + 1);
    C.scroll = 0;
    wm_dirty();
    return m;
}

static void msg_append(msg_t *m, const char *t) {
    int l = strlen(t);
    if (m->len + l + 1 > m->cap) {
        int nc = (m->len + l + 1) * 2;
        char *nt = kmalloc(nc); memcpy(nt, m->text, m->len + 1); kfree(m->text);
        m->text = nt; m->cap = nc;
    }
    memcpy(m->text + m->len, t, l + 1); m->len += l;
}

static bool models_cb(void *ud, const char *line, int len) {
    (void)ud;
    int p = 0; char name[64];
    while ((p = json_str(line, len, p, "name", name, sizeof name)) >= 0 && C.nmodels < 16) {
        bool dup = false;
        for (int i = 0; i < C.nmodels; i++) if (!strcmp(C.models[i], name)) dup = true;
        if (!dup) strcpy(C.models[C.nmodels++], name);
    }
    return true;
}

static bool ai_connect_models(void) {
    char err[120] = "";
    C.nmodels = 0;
    snprintf(C.status, sizeof C.status, "Connexion à l'IA locale...");
    wm_dirty(); wm_pump();
    int st = ai_request("GET", "/api/tags", 0, models_cb, 0, err, sizeof err);
    if (st != 200) { snprintf(C.status, sizeof C.status, "IA locale introuvable"); return false; }
    if (!C.nmodels) { snprintf(C.status, sizeof C.status, "Aucun modèle installé"); return false; }
    if (C.sel >= C.nmodels) C.sel = 0;
    snprintf(C.status, sizeof C.status, "BTIA est prête");
    return true;
}

/* ---------------------------------------------------------------- lecture de la réponse */
typedef struct { msg_t *target; window_t *term; bool any; char err[200]; char *calls; int clen; } stream_t;

/* trouve le tableau JSON qui suit `key` et renvoie sa longueur (crochets équilibrés) */
static int json_array_after(const char *s, int len, const char *key, int *start) {
    int kl = strlen(key);
    for (int i = 0; i + kl < len; i++) {
        if (strncmp(s + i, key, kl)) continue;
        int p = i + kl;
        while (p < len && (s[p] == ' ' || s[p] == ':')) p++;
        if (p >= len || s[p] != '[') return 0;
        int depth = 0; char q = 0;
        for (int x = p; x < len; x++) {
            char c = s[x];
            if (q) { if (c == '\\') x++; else if (c == q) q = 0; continue; }
            if (c == '"') q = c;
            else if (c == '[' || c == '{') depth++;
            else if ((c == ']' || c == '}') && --depth == 0) { *start = p; return x + 1 - p; }
        }
        return 0;
    }
    return 0;
}

static bool chat_cb(void *ud, const char *line, int len) {
    stream_t *s = ud;
    char piece[4096];
    if (json_str(line, len, 0, "error", piece, sizeof piece) >= 0) { snprintf(s->err, sizeof s->err, "%s", piece); return false; }
    int p = 0;
    for (int i = 0; i + 10 < len; i++) if (!strncmp(line + i, "\"message\"", 9)) { p = i; break; }
    if (json_str(line, len, p, "content", piece, sizeof piece) >= 0 && piece[0]) {
        s->any = true;
        if (s->target) { msg_append(s->target, piece); wm_dirty(); }
        if (s->term && wm_alive(s->term)) term_write(s->term, piece, strlen(piece));
    }
    int st, n = json_array_after(line, len, "\"tool_calls\"", &st);
    if (n > 2) {                                         /* on fusionne les appels reçus */
        char *nc = kmalloc(s->clen + n + 4);
        if (s->clen) { memcpy(nc, s->calls, s->clen - 1); nc[s->clen - 1] = ','; memcpy(nc + s->clen, line + st + 1, n - 1); s->clen += n - 1; kfree(s->calls); }
        else { memcpy(nc, line + st, n); s->clen = n; }
        nc[s->clen] = 0;
        s->calls = nc;
        s->any = true;
    }
    if (C.stop) return false;
    return !strstr(line, "\"done\":true");
}

/* ---------------------------------------------------------------- corps de la requête */
static void add(char **b, int *k, int *cap, const char *s, int n) {
    if (*k + n + 1 > *cap) { int nc = (*cap + n) * 2; char *nb = kmalloc(nc); memcpy(nb, *b, *k); kfree(*b); *b = nb; *cap = nc; }
    memcpy(*b + *k, s, n); *k += n; (*b)[*k] = 0;
}
static void add_s(char **b, int *k, int *cap, const char *s) { add(b, k, cap, s, strlen(s)); }
static void add_json(char **b, int *k, int *cap, const char *s) {
    int l = strlen(s); char *t = kmalloc(l * 6 + 16);
    int n = json_escape(s, t, l * 6 + 16);
    add(b, k, cap, t, n); kfree(t);
}

static char *build_body(const char *model, const char *single_question, bool tools) {
    int cap = 8192, k = 0; char *b = kmalloc(cap); b[0] = 0;
    add_s(&b, &k, &cap, "{\"model\":\""); add_json(&b, &k, &cap, model);
    add_s(&b, &k, &cap, "\",\"stream\":true,");
    if (tools) { add_s(&b, &k, &cap, "\"tools\":"); add_s(&b, &k, &cap, TOOLS); add_s(&b, &k, &cap, ","); }
    add_s(&b, &k, &cap, "\"messages\":[{\"role\":\"system\",\"content\":\"");
    add_json(&b, &k, &cap, SYSTEM_PROMPT);
    add_s(&b, &k, &cap, "\"}");
    if (single_question) {
        add_s(&b, &k, &cap, ",{\"role\":\"user\",\"content\":\""); add_json(&b, &k, &cap, single_question); add_s(&b, &k, &cap, "\"}");
    } else
        for (int i = 0; i < C.n; i++) {
            msg_t *m = &C.m[i];
            if (m->role == R_INFO) continue;
            if (m->role == R_AI && !m->len && !m->calls) continue;
            const char *role = m->role == R_USER ? "user" : m->role == R_AI ? "assistant" : "tool";
            add_s(&b, &k, &cap, ",{\"role\":\""); add_s(&b, &k, &cap, role); add_s(&b, &k, &cap, "\",\"content\":\"");
            add_json(&b, &k, &cap, m->text);
            add_s(&b, &k, &cap, "\"");
            if (m->calls && tools) { add_s(&b, &k, &cap, ",\"tool_calls\":"); add_s(&b, &k, &cap, m->calls); }
            add_s(&b, &k, &cap, "}");
        }
    add_s(&b, &k, &cap, "]}");
    return b;
}

/* ---------------------------------------------------------------- outils : exécution */
extern const char *btos_version(void);

/* valeur d'un argument (texte, nombre ou booléen) */
static void arg(const char *args, int len, const char *key, char *out, int max) {
    out[0] = 0;
    if (json_str(args, len, 0, key, out, max) >= 0) return;
    char pat[48]; int pl = snprintf(pat, sizeof pat, "\"%s\":", key);
    for (int i = 0; i + pl < len; i++)
        if (!strncmp(args + i, pat, pl)) {
            int p = i + pl, k = 0;
            while (p < len && args[p] == ' ') p++;
            while (p < len && args[p] != ',' && args[p] != '}' && k < max - 1) out[k++] = args[p++];
            out[k] = 0;
            return;
        }
}

static void norm_path(const char *in, char *out, int max) {
    if (in[0] == '/') snprintf(out, max, "%s", in); else snprintf(out, max, "/%s", in);
    int l = strlen(out);
    while (l > 1 && out[l - 1] == '/') out[--l] = 0;
    vfs_file_t *f = vfs_find(out);
    if (f) snprintf(out, max, "%s", f->name);       /* casse réelle */
}

typedef struct { char *buf; int len, max; } capt_t;
static void capt_print(void *ud, const char *s, int n) {
    capt_t *c = ud;
    if (c->len + n >= c->max) n = c->max - c->len - 1;
    if (n > 0) { memcpy(c->buf + c->len, s, n); c->len += n; c->buf[c->len] = 0; }
}
static void capt_alert(void *ud, const char *m) { (void)ud; wm_message_box("BTIA (JavaScript)", m); }

static void tool_exec(const char *name, const char *args, int alen, char *res, int rmax, char *label, int lmax) {
    char a1[1024], a2[8192], path[160];
    res[0] = 0;
    if (!strcmp(name, "lister_fichiers")) {
        arg(args, alen, "dossier", a1, sizeof a1);
        norm_path(a1[0] ? a1 : "/", path, sizeof path);
        snprintf(label, lmax, "BTIA a regardé le dossier %s", path);
        int k = 0, n = 0;
        for (int i = 0; i < vfs_count() && k < rmax - 200; i++) {
            vfs_file_t *f = vfs_get(i);
            if (!vfs_in_dir(f->name, path)) continue;
            k += f->is_dir ? snprintf(res + k, rmax - k, "[dossier] %s\n", vfs_basename(f->name))
                           : snprintf(res + k, rmax - k, "%s (%u octets)\n", vfs_basename(f->name), f->size);
            n++;
        }
        if (!n) snprintf(res, rmax, strcmp(path, "/") && !vfs_find(path) ? "Dossier introuvable : %s" : "Dossier vide.", path);
    } else if (!strcmp(name, "lire_fichier")) {
        arg(args, alen, "chemin", a1, sizeof a1); norm_path(a1, path, sizeof path);
        snprintf(label, lmax, "BTIA a lu %s", path);
        vfs_file_t *f = vfs_find(path);
        if (!f || f->is_dir) snprintf(res, rmax, "Fichier introuvable : %s", path);
        else if (f->size > 4 && f->data[0] == 'M' && f->data[1] == 'Z') snprintf(res, rmax, "C'est un programme Windows (.exe) de %u octets, pas un fichier texte.", f->size);
        else { int n = f->size < (uint32_t)rmax - 40 ? (int)f->size : rmax - 40; memcpy(res, f->data, n); res[n] = 0; if (n < (int)f->size) snprintf(res + n, rmax - n, "\n[... fichier tronqué]"); }
    } else if (!strcmp(name, "ecrire_fichier")) {
        arg(args, alen, "chemin", a1, sizeof a1); norm_path(a1, path, sizeof path);
        arg(args, alen, "contenu", a2, sizeof a2);
        char dir[160]; strcpy(dir, path);
        char *sl = dir + strlen(dir); while (sl > dir && *sl != '/') sl--;
        *sl = 0; if (dir[0]) vfs_mkdir(dir);
        vfs_file_t *f = vfs_write(path, a2, strlen(a2));
        snprintf(label, lmax, "BTIA a écrit %s (%d octets)", path, (int)strlen(a2));
        snprintf(res, rmax, f ? "Fichier %s enregistré (%d octets)." : "Impossible d'écrire %s (trop de fichiers).", path, (int)strlen(a2));
    } else if (!strcmp(name, "supprimer")) {
        arg(args, alen, "chemin", a1, sizeof a1); norm_path(a1, path, sizeof path);
        char q[300]; snprintf(q, sizeof q, "BTIA veut supprimer :\n%s\n\nAccepter ?", path);
        if (!vfs_find(path)) { snprintf(res, rmax, "Introuvable : %s", path); snprintf(label, lmax, "BTIA a voulu supprimer %s (introuvable)", path); }
        else if (wm_confirm("BTIA demande une confirmation", q)) { int n = vfs_remove(path); snprintf(res, rmax, "%d élément(s) supprimé(s).", n); snprintf(label, lmax, "BTIA a supprimé %s", path); }
        else { snprintf(res, rmax, "L'utilisateur a refusé la suppression."); snprintf(label, lmax, "Suppression de %s refusée", path); }
    } else if (!strcmp(name, "commande_terminal")) {
        arg(args, alen, "commande", a1, sizeof a1);
        snprintf(label, lmax, "BTIA a lancé dans le Terminal : %s", a1);
        char first[16] = ""; int i = 0; while (a1[i] && a1[i] != ' ' && i < 15) { first[i] = a1[i]; i++; } first[i] = 0;
        if (!stricmp(first, "ia")) snprintf(res, rmax, "La commande ia n'est pas disponible depuis BTIA.");
        else if (!stricmp(first, "eteindre") || !stricmp(first, "redemarrer")) snprintf(res, rmax, "Utilise l'outil alimentation pour cela.");
        else if (!term_run_capture(a1, res, rmax)) snprintf(res, rmax, "(la commande n'a rien affiché)");
    } else if (!strcmp(name, "executer_javascript")) {
        arg(args, alen, "code", a2, sizeof a2);
        snprintf(label, lmax, "BTIA a exécuté du JavaScript (%d caractères)", (int)strlen(a2));
        capt_t c = { res, 0, rmax };
        js_host_t h; memset(&h, 0, sizeof h); h.ud = &c; h.print = capt_print; h.alert = capt_alert;
        js_t *js = js_new(16u << 20, &h);
        char r[400], e[220];
        if (!js) snprintf(res, rmax, "Mémoire insuffisante.");
        else {
            if (kjs_run(js, a2, strlen(a2), r, sizeof r, e, sizeof e)) { if (strcmp(r, "undefined")) { char t[460]; snprintf(t, sizeof t, "Résultat : %s\n", r); capt_print(&c, t, strlen(t)); } }
            else { char t[260]; snprintf(t, sizeof t, "Erreur : %s\n", e); capt_print(&c, t, strlen(t)); }
            js_free(js);
            if (!c.len) snprintf(res, rmax, "(aucune sortie)");
        }
    } else if (!strcmp(name, "ouvrir")) {
        arg(args, alen, "cible", a1, sizeof a1);
        static const struct { const char *n, *t; } apps[] = {
            { "terminal", "app:terminal" }, { "fichiers", "app:files" }, { "navigateur", "app:browser" },
            { "bloc-notes", "app:notes" }, { "notes", "app:notes" }, { "a-propos", "app:about" }, { "à propos", "app:about" },
            { "ecran-distant", "app:remote" }, { "écran distant", "app:remote" }, { "youtube", "app:remote" } };
        const char *t = 0;
        for (unsigned i = 0; i < sizeof apps / sizeof *apps; i++) if (!stricmp(a1, apps[i].n)) t = apps[i].t;
        if (t) {
            if (!strcmp(t, "app:terminal")) app_terminal(); else if (!strcmp(t, "app:files")) app_files("/");
            else if (!strcmp(t, "app:browser")) app_browser(0); else if (!strcmp(t, "app:notes")) app_notes(0);
            else if (!strcmp(t, "app:about")) app_about(); else app_remote(0);
            snprintf(res, rmax, "Application ouverte : %s", a1);
        } else if (!strnicmp(a1, "http", 4) || strchr_k(a1, '.')) {
            if (a1[0] == '/') { norm_path(a1, path, sizeof path); if (vfs_find(path)) { open_path(path, 0); snprintf(res, rmax, "Fichier ouvert : %s", path); } else snprintf(res, rmax, "Introuvable : %s", path); }
            else { app_browser(a1); snprintf(res, rmax, "Page ouverte dans BTNav : %s", a1); }
        } else {
            norm_path(a1, path, sizeof path);
            if (vfs_find(path)) { open_path(path, 0); snprintf(res, rmax, "Ouvert : %s", path); }
            else snprintf(res, rmax, "Je ne sais pas ouvrir « %s ». Applications : terminal, fichiers, navigateur, bloc-notes, a-propos, ecran-distant.", a1);
        }
        snprintf(label, lmax, "BTIA a ouvert %s", a1);
    } else if (!strcmp(name, "fenetres")) {
        wm_list_windows(res, rmax);
        snprintf(label, lmax, "BTIA a regardé les fenêtres ouvertes");
    } else if (!strcmp(name, "fermer_fenetre")) {
        arg(args, alen, "titre", a1, sizeof a1);
        bool self = C.win && (strstr(C.win->title, a1) || !stricmp(a1, "BTIA"));
        if (self) snprintf(res, rmax, "Je ne peux pas fermer ma propre fenêtre.");
        else snprintf(res, rmax, wm_close_title(a1) ? "Fenêtre fermée : %s" : "Aucune fenêtre ne correspond à « %s ».", a1);
        snprintf(label, lmax, "BTIA a fermé la fenêtre %s", a1);
    } else if (!strcmp(name, "changer_reglage")) {
        arg(args, alen, "nom", a1, sizeof a1); arg(args, alen, "valeur", a2, 200);
        if (!stricmp(a1, "fond_ecran") || !stricmp(a1, "theme")) {
            if (wm_set_theme(a2)) snprintf(res, rmax, "Fond d'écran changé : %s", a2);
            else snprintf(res, rmax, "Thème inconnu. Thèmes : %s", wm_theme_list());
        } else if (!stricmp(a1, "clavier")) {
            if (!stricmp(a2, "qwerty")) kbd_azerty = false; else if (!stricmp(a2, "azerty")) kbd_azerty = true;
            snprintf(res, rmax, "Clavier : %s", kbd_azerty ? "AZERTY" : "QWERTY");
        } else if (!stricmp(a1, "fuseau")) {
            int sgn = 1, v = 0; const char *q = a2; if (*q == '+') q++; else if (*q == '-') { sgn = -1; q++; }
            while (*q >= '0' && *q <= '9') v = v * 10 + *q++ - '0';
            tz_offset = sgn * v; strcpy(tz_name, "perso");
            snprintf(res, rmax, "Fuseau horaire : UTC%s%d", tz_offset >= 0 ? "+" : "", tz_offset);
        } else snprintf(res, rmax, "Réglage inconnu (fond_ecran, clavier, fuseau).");
        snprintf(label, lmax, "BTIA a changé le réglage %s : %s", a1, a2);
        wm_dirty();
    } else if (!strcmp(name, "infos_systeme")) {
        char ip[16]; ip_str(net.ip, ip);
        rtc_time_t t; rtc_read(&t);
        snprintf(res, rmax, "BTOS %s\nMémoire : %u Mo utilisés sur %u Mo\nRéseau : %s (%s)\nÉcran : %dx%d\nAllumé depuis %u s\n"
                 "Heure : %02d:%02d (UTC%+d)\nFichiers : %d\nClavier : %s\nIA : %s",
                 btos_version(), heap_used() >> 20, heap_total() >> 20, net.configured ? "connecté" : "hors ligne", ip,
                 screen.w, screen.h, ticks / 100, (t.hour + tz_offset + 24) % 24, t.min, tz_offset, vfs_count(),
                 kbd_azerty ? "AZERTY" : "QWERTY", C.nmodels ? C.models[C.sel] : "?");
        snprintf(label, lmax, "BTIA a consulté les informations du système");
    } else if (!strcmp(name, "notifier")) {
        arg(args, alen, "texte", a1, sizeof a1);
        wm_notify(a1); snprintf(res, rmax, "Notification affichée."); snprintf(label, lmax, "BTIA a affiché une notification");
    } else if (!strcmp(name, "alimentation")) {
        arg(args, alen, "action", a1, sizeof a1);
        bool off = !stricmp(a1, "eteindre") || !stricmp(a1, "éteindre");
        if (wm_confirm("BTIA demande une confirmation", off ? "BTIA veut éteindre l'ordinateur.\nAccepter ?" : "BTIA veut redémarrer l'ordinateur.\nAccepter ?")) {
            if (off) power_off(); else reboot();
        }
        snprintf(res, rmax, "L'utilisateur a refusé.");
        snprintf(label, lmax, "BTIA a demandé à %s", off ? "éteindre" : "redémarrer");
    } else {
        snprintf(res, rmax, "Outil inconnu : %s", name);
        snprintf(label, lmax, "BTIA a demandé un outil inconnu (%s)", name);
    }
}

/* ---------------------------------------------------------------- dialogue (boucle d'agent) */
static void chat_send(void) {
    if (C.busy || !C.ilen) return;
    if (!C.nmodels && !ai_connect_models()) {
        msg_add(R_INFO, "BTIA ne répond pas. Sur ton PC, lance : sh tools/ia-locale.sh (puis réessaie).");
        return;
    }
    char q[2048]; strcpy(q, C.input);
    C.ilen = 0; C.input[0] = 0;
    msg_add(R_USER, q);
    C.busy = true; C.stop = false;
    for (int step = 0; step < 10 && !C.stop; step++) {
        snprintf(C.status, sizeof C.status, step ? "BTIA agit..." : "BTIA réfléchit...");
        msg_add(R_AI, "");
        int idx = C.n - 1;
        char *body = build_body(C.models[C.sel], 0, !C.no_tools);
        stream_t s; memset(&s, 0, sizeof s);
        s.target = &C.m[idx];
        char err[120] = "";
        int st = ai_request("POST", "/api/chat", body, chat_cb, &s, err, sizeof err);
        kfree(body);
        if (!C.win || !wm_alive(C.win)) { if (s.calls) kfree(s.calls); C.busy = false; return; }
        msg_t *m = idx < C.n ? &C.m[idx] : 0;
        if (s.err[0] && strstr(s.err, "does not support tools") && !C.no_tools) {   /* modèle sans outils */
            C.no_tools = true;
            if (m && !m->len) { msg_free(m); C.n--; }
            msg_add(R_INFO, "Ce modèle ne sait pas utiliser les outils : BTIA répond, mais ne peut pas agir sur BTOS. Choisis plutôt llama3.2, qwen2.5 ou mistral.");
            step--; continue;
        }
        if (s.err[0]) { char e2[300]; snprintf(e2, sizeof e2, "Erreur de l'IA : %s", s.err); msg_add(R_INFO, e2); if (s.calls) kfree(s.calls); break; }
        if (st != 200 && !s.any) { char e2[200]; snprintf(e2, sizeof e2, "Échec : %s (code %d)", err[0] ? err : "réponse invalide", st); msg_add(R_INFO, e2); break; }
        if (!s.calls) {
            if (m && !m->len) { m->role = R_INFO; msg_append(m, "(pas de réponse)"); }
            break;
        }
        /* le modèle demande des actions : on les exécute puis on lui renvoie les résultats */
        m->calls = s.calls;
        int pos = 0;
        for (int guard = 0; guard < 8; guard++) {
            char fname[64];
            int e = json_str(m->calls, strlen(m->calls), pos, "name", fname, sizeof fname);
            if (e < 0) break;
            int as = 0, an = 0;
            const char *cl = m->calls; int clen = strlen(cl);
            /* arguments : objet qui suit "arguments" */
            for (int i = e; i + 12 < clen; i++) if (!strncmp(cl + i, "\"arguments\"", 11)) {
                int p = i + 11; while (p < clen && (cl[p] == ' ' || cl[p] == ':')) p++;
                as = p; int depth = 0; char qq = 0;
                for (int x = p; x < clen; x++) {
                    char c = cl[x];
                    if (qq) { if (c == '\\') x++; else if (c == qq) qq = 0; continue; }
                    if (c == '"') qq = c; else if (c == '{') depth++; else if (c == '}' && --depth == 0) { an = x + 1 - as; break; }
                }
                break;
            }
            char *argbuf = kmalloc(an + 1); if (an) memcpy(argbuf, cl + as, an); argbuf[an] = 0;
            char *res = kmalloc(8192); char label[160];
            snprintf(C.status, sizeof C.status, "BTIA utilise l'outil %s...", fname);
            wm_dirty(); wm_pump();
            tool_exec(fname, argbuf, an, res, 8192, label, sizeof label);
            if (!C.win || !wm_alive(C.win)) { kfree(argbuf); kfree(res); C.busy = false; return; }
            if (strcmp(fname, "ouvrir")) wm_focus(C.win);        /* BTIA reste au premier plan (sauf si elle ouvre une appli) */
            msg_t *tm = msg_add(R_TOOL, res);
            strncpy(tm->label, label, sizeof tm->label);
            kfree(argbuf); kfree(res);
            pos = (as && an) ? as + an : e + 1;
        }
    }
    C.busy = false;
    snprintf(C.status, sizeof C.status, C.stop ? "Réponse arrêtée" : "BTIA est prête");
    wm_dirty();
}

/* ================================================================ affichage */
static int wrap(surface_t *s, const font_t *f, int x, int y, int maxw, const char *t, uint32_t col, int *outw) {
    int lh = f->height + 3, h = 0, widest = 0;
    char line[1024]; int ln = 0, lw = 0;
    const char *p = t;
    while (1) {
        const char *wstart = p; int ww = 0;
        while (*p && *p != ' ' && *p != '\n') {
            const char *q = p; int cp = utf8_next(&q);
            if (cp == '*' && q[0] == '*') { p = q + 1; continue; }
            ww += f->glyphs[(cp < 32 || cp > 255 ? '?' : cp) - 32].adv;
            p = q;
        }
        int wlen = p - wstart;
        int spw = f->glyphs[0].adv;
        if (ln && lw + spw + ww > maxw) {
            line[ln] = 0;
            if (s) draw_text(s, f, x, y + h, line, col);
            if (lw > widest) widest = lw;
            h += lh; ln = 0; lw = 0;
        }
        if (ln) { line[ln++] = ' '; lw += spw; }
        for (int i = 0; i < wlen && ln < 1000; i++) {
            if (wstart[i] == '*' && wstart[i + 1] == '*') { i++; continue; }
            line[ln++] = wstart[i];
        }
        lw += ww;
        if (!*p || *p == '\n') {
            line[ln] = 0;
            if (s) draw_text(s, f, x, y + h, line, col);
            if (lw > widest) widest = lw;
            h += lh; ln = 0; lw = 0;
            if (!*p) break;
        }
        p++;
    }
    if (outw) *outw = widest;
    return h;
}

static rect_t btn_model(rect_t c) { (void)c; return (rect_t){ 10, 8, 250, 30 }; }
static rect_t btn_new(rect_t c) { return (rect_t){ c.w - 190, 8, 180, 30 }; }

/* texte affiché pour un message (les résultats d'outils montrent seulement leur résumé) */
static const char *shown_text(msg_t *m) {
    if (m->role == R_TOOL) return m->label;
    return m->len ? m->text : "...";
}
static bool hidden(msg_t *m) { return m->role == R_AI && !m->len && m->calls; }

static void chat_paint(window_t *w, surface_t *s, rect_t c) {
    fill_round(s, c.x, c.y, c.w, BAR_H - 6, 10, RGBA(255, 255, 255, 120));
    rect_t bm = btn_model(c); bm.x += c.x; bm.y += c.y;
    fill_round(s, bm.x, bm.y, bm.w, bm.h, 9, RGBA(255, 255, 255, 180));
    char mt[100];
    snprintf(mt, sizeof mt, "Modèle : %s", C.nmodels ? C.models[C.sel] : "(aucun)");
    surface_t cl = *s; set_clip(&cl, (rect_t){ bm.x + 8, bm.y, bm.w - 16, bm.h });
    draw_text(&cl, font_ui, bm.x + 12, bm.y + (bm.h - font_ui->height) / 2, mt, RGB(20, 24, 40));
    rect_t bn = btn_new(c); bn.x += c.x; bn.y += c.y;
    fill_round(s, bn.x, bn.y, bn.w, bn.h, 9, RGBA(255, 255, 255, 180));
    draw_text_center(s, font_ui, bn, "Nouvelle discussion", RGB(20, 24, 40));
    bool ok = !strcmp(C.status, "BTIA est prête") || C.busy;
    fill_circle(s, bm.x + bm.w + 18, c.y + BAR_H / 2 - 3, 5, ok ? RGB(60, 200, 120) : RGB(230, 150, 40));
    cl = *s; set_clip(&cl, (rect_t){ bm.x + bm.w + 28, c.y, bn.x - bm.x - bm.w - 34, BAR_H });
    draw_text(&cl, font_ui, bm.x + bm.w + 30, c.y + (BAR_H - 6 - font_ui->height) / 2, C.status, RGBA(20, 24, 40, 190));

    rect_t area = { c.x, c.y + BAR_H, c.w, c.h - BAR_H - INPUT_H - 6 };
    fill_round(s, area.x, area.y, area.w, area.h, 12, RGBA(255, 255, 255, 150));
    int maxw = area.w * 72 / 100 - 28;
    int total = 16;
    for (int i = 0; i < C.n; i++) {
        if (hidden(&C.m[i])) continue;
        bool small = C.m[i].role == R_INFO || C.m[i].role == R_TOOL;
        total += wrap(0, font_ui, 0, 0, small ? area.w - 80 : maxw, shown_text(&C.m[i]), 0, 0) + (C.m[i].role == R_TOOL ? 18 : 30);
    }
    int maxscroll = total - area.h; if (maxscroll < 0) maxscroll = 0;
    if (C.scroll > maxscroll) C.scroll = maxscroll;
    if (C.scroll < 0) C.scroll = 0;
    int y = area.y + 12 - (total - area.h > 0 ? total - area.h - C.scroll : 0);
    surface_t pc = *s; set_clip(&pc, (rect_t){ area.x + 2, area.y + 2, area.w - 4, area.h - 4 });
    if (!C.n) {
        draw_icon(&pc, ICON_AI, area.x + (area.w - 64) / 2, area.y + area.h / 2 - 140, 64);
        draw_text_center(&pc, font_big, (rect_t){ area.x, area.y + area.h / 2 - 66, area.w, 36 }, "BTIA", RGB(20, 24, 40));
        draw_text_center(&pc, font_ui, (rect_t){ area.x, area.y + area.h / 2 - 22, area.w, 20 }, "L'IA de BTOS, en local sur ton PC. Elle peut agir sur tout le système :", RGBA(20, 24, 40, 180));
        draw_text_center(&pc, font_ui, (rect_t){ area.x, area.y + area.h / 2, area.w, 20 }, "fichiers, Terminal, JavaScript, applications, fenêtres, fond d'écran...", RGBA(20, 24, 40, 180));
        draw_text_center(&pc, font_ui, (rect_t){ area.x, area.y + area.h / 2 + 30, area.w, 20 }, "Exemple : « crée un fichier de notes sur le bureau et passe le fond en océan »", RGBA(80, 120, 255, 230));
    }
    for (int i = 0; i < C.n; i++) {
        msg_t *m = &C.m[i];
        if (hidden(m)) continue;
        const char *t = shown_text(m);
        int tw;
        bool small = m->role == R_INFO || m->role == R_TOOL;
        int mw = small ? area.w - 80 : maxw;
        int th = wrap(0, font_ui, 0, 0, mw, t, 0, &tw);
        int pad = m->role == R_TOOL ? 6 : 8;
        int bw = tw + 28 + (m->role == R_TOOL ? 22 : 0), bh = th + pad * 2;
        int bx = m->role == R_USER ? area.x + area.w - bw - 14 : m->role == R_AI ? area.x + 14 : area.x + (area.w - bw) / 2;
        if (y + bh >= area.y - 40 && y <= area.y + area.h) {
            uint32_t bg = m->role == R_USER ? RGB(80, 120, 255) : m->role == R_AI ? RGBA(255, 255, 255, 235) :
                          m->role == R_TOOL ? RGBA(120, 230, 200, 90) : RGBA(255, 200, 120, 120);
            uint32_t fg = m->role == R_USER ? RGB(255, 255, 255) : m->role == R_TOOL ? RGB(20, 70, 80) : RGB(20, 24, 40);
            fill_round(&pc, bx, y, bw, bh, m->role == R_TOOL ? 10 : 12, bg);
            if (m->role == R_AI) stroke_round(&pc, bx, y, bw, bh, 12, RGBA(20, 24, 40, 30));
            int tx = bx + 14;
            if (m->role == R_TOOL) { draw_icon(&pc, ICON_AI, bx + 8, y + (bh - 16) / 2, 16); tx += 20; }
            wrap(&pc, font_ui, tx, y + pad, mw, t, fg, 0);
        }
        y += bh + (m->role == R_TOOL ? 6 : 14);
    }
    if (maxscroll > 0) {
        int thh = area.h * area.h / total; if (thh < 24) thh = 24;
        int ty = area.y + 4 + (area.h - 8 - thh) * (maxscroll - C.scroll) / maxscroll;
        fill_round(s, area.x + area.w - 9, ty, 5, thh, 2, RGBA(20, 24, 40, 70));
    }

    rect_t in = { c.x, c.y + c.h - INPUT_H, c.w, INPUT_H };
    fill_round(s, in.x, in.y, in.w, in.h, 14, RGBA(255, 255, 255, 230));
    stroke_round(s, in.x, in.y, in.w, in.h, 14, w == wm_focused() ? RGB(80, 120, 255) : RGBA(20, 24, 40, 40));
    surface_t ic = *s; set_clip(&ic, (rect_t){ in.x + 14, in.y, in.w - 120, in.h });
    const char *shown = C.input;
    while (text_width(font_ui, shown) > in.w - 150 && *shown) utf8_next(&shown);
    if (C.ilen) draw_text(&ic, font_ui, in.x + 16, in.y + (in.h - font_ui->height) / 2, shown, RGB(20, 24, 40));
    else draw_text(&ic, font_ui, in.x + 16, in.y + (in.h - font_ui->height) / 2, C.busy ? "BTIA travaille... (Échap pour arrêter)" : "Écris à BTIA...", RGBA(20, 24, 40, 110));
    if (w == wm_focused() && !C.busy) fill_rect(&ic, in.x + 17 + (C.ilen ? text_width(font_ui, shown) : 0), in.y + 16, 2, in.h - 32, RGB(80, 120, 255));
    rect_t send = { in.x + in.w - 96, in.y + 9, 84, in.h - 18 };
    fill_round(s, send.x, send.y, send.w, send.h, 10, C.busy ? RGBA(80, 120, 255, 110) : RGB(80, 120, 255));
    draw_text_center(s, font_bold, send, C.busy ? "..." : "Envoyer", RGB(255, 255, 255));
}

static int utf8_prev_i(const char *s, int i) { if (i <= 0) return 0; i--; while (i > 0 && ((uint8_t)s[i] & 0xC0) == 0x80) i--; return i; }

static void chat_key(window_t *w, int k) {
    (void)w;
    if (k == 27 && C.busy) { C.stop = true; return; }
    if (C.busy) return;
    if (k == '\n') { chat_send(); return; }
    if (k == '\b') { C.ilen = utf8_prev_i(C.input, C.ilen); C.input[C.ilen] = 0; return; }
    if (k == KEY_UP) { C.scroll += 40; return; }
    if (k == KEY_DOWN) { C.scroll -= 40; return; }
    if (k >= 32 && k < 256 && C.ilen < (int)sizeof C.input - 4) {
        if (k < 0x80) C.input[C.ilen++] = k;
        else { C.input[C.ilen++] = 0xC0 | (k >> 6); C.input[C.ilen++] = 0x80 | (k & 63); }
        C.input[C.ilen] = 0;
    }
}

static void chat_mouse(window_t *w, int ev, int x, int y) {
    if (ev != EV_DOWN) return;
    rect_t c = wm_client(w);
    rect_t bm = btn_model(c), bn = btn_new(c);
    if (x >= bm.x && y >= bm.y && x < bm.x + bm.w && y < bm.y + bm.h && !C.busy) {
        if (!C.nmodels) ai_connect_models();
        else { C.sel = (C.sel + 1) % C.nmodels; C.no_tools = false; }
        return;
    }
    if (x >= bn.x && y >= bn.y && x < bn.x + bn.w && y < bn.y + bn.h && !C.busy) {
        for (int i = 0; i < C.n; i++) msg_free(&C.m[i]);
        C.n = 0; C.scroll = 0;
        return;
    }
    if (y > c.h - INPUT_H && x > c.w - 100) chat_send();
}

static void chat_scroll(window_t *w, int dz) { (void)w; C.scroll -= dz * 60; }

static void chat_close(window_t *w) {
    (void)w;
    C.stop = true;
    if (!C.busy) { for (int i = 0; i < C.n; i++) msg_free(&C.m[i]); C.n = 0; }
    C.win = 0;
}

window_t *app_ai(void) {
    if (C.win && wm_alive(C.win)) { wm_focus(C.win); return C.win; }
    if (C.busy) return 0;
    memset(&C, 0, sizeof C);
    window_t *w = wm_open("BTIA", ICON_AI, 680, 580);
    C.win = w;
    w->paint = chat_paint; w->key = chat_key; w->mouse = chat_mouse; w->scroll = chat_scroll; w->on_close = chat_close;
    if (!ai_connect_models())
        msg_add(R_INFO, "BTIA ne répond pas encore. Sur ton PC, lance : sh tools/ia-locale.sh  (elle installe et démarre l'IA locale), puis clique sur « Modèle » pour réessayer.");
    return w;
}

/* commande « ia question » du Terminal : réponse simple, sans outils */
void ai_ask_terminal(window_t *term, const char *question) {
    if (C.busy) { term_write(term, "BTIA est déjà occupée.\n", 24); return; }
    if (!C.nmodels && !ai_connect_models()) { const char *m = "BTIA introuvable : lance tools/ia-locale.sh sur ton PC.\n"; term_write(term, m, strlen(m)); return; }
    char *body = build_body(C.models[C.sel], question, false);
    stream_t s; memset(&s, 0, sizeof s); s.term = term;
    char err[120] = "";
    C.busy = true; C.stop = false;
    int st = ai_request("POST", "/api/chat", body, chat_cb, &s, err, sizeof err);
    C.busy = false;
    kfree(body);
    if (s.calls) kfree(s.calls);
    if (!wm_alive(term)) return;
    if (s.err[0]) { term_write(term, "Erreur : ", 9); term_write(term, s.err, strlen(s.err)); }
    else if (!s.any) { char m[160]; snprintf(m, sizeof m, "Pas de réponse (%s, code %d)", err, st); term_write(term, m, strlen(m)); }
    term_write(term, "\n", 1);
}
