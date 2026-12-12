/* BTOS — Navigateur web écrit de zéro.
 * Chargement HTTP via la pile réseau de BTOS, analyse HTML tolérante, mise en page
 * (titres, paragraphes, listes, liens, texte préformaté), historique, molette. */
#include "wm.h"
#include "net.h"
#include "tls.h"
#include "jpeg.h"
#include "png.h"
#include "js.h"
#include "jsrun.h"
#include "vfs.h"
#include "video.h"
#include "css.h"
#include "btnav_logo.h"

static const uint32_t INK = RGB(20, 24, 40);
static const uint32_t LINK = RGB(60, 90, 230);
static const uint32_t ACC = RGB(80, 120, 255);
#define HOME "btos:accueil"

/* ================================================================ structures */
enum { F_UI, F_BOLD, F_H1, F_H2, F_MONO, F_FIELD = 250 /* case de saisie */, F_BOX = 251, F_VIDEO = 252, F_IMG = 253, F_BULLET = 254, F_HR = 255 };
/* morceau de page positionné : texte, image, puce, filet, vidéo ou fond d'un bloc (F_BOX : w, h, couleur, len = arrondi) */
typedef struct { int x, y; int off, len; uint8_t font, flags, radius; uint32_t color, bg; int16_t link; int16_t w, h; } run_t;
enum { RF_NOUL = 1 };                         /* lien sans soulignement (text-decoration: none) */

/* image d'une page : chargée après le texte */
enum { IMG_WAIT, IMG_OK, IMG_FAIL };
typedef struct { char url[512]; int state; int nw, nh; uint32_t *px; } img_t;
#define MAX_IMGS 48

typedef struct ytpage ytpage_t;              /* vue YouTube (voir plus bas) */

/* formulaires : les cases gardent ce qui a été tapé quand la page est remise en forme */
#define MAX_CHAMPS 96
#define MAX_FORMS 16
typedef struct { char nom[64], val[256], aide[80]; int8_t form; uint8_t cache, secret; } champ_t;
typedef struct { char action[400]; bool post; } formulaire_t;

typedef struct {
    char url[512], title[128];
    char *html; int html_len;
    /* mise en page */
    run_t *runs; int nruns, cap_runs;
    char *pool; int pool_len, pool_cap;
    char **links; int nlinks, cap_links;
    int doc_h, laid_w, scroll;
    /* interface */
    char addr[512]; int addr_len; bool addr_focus, addr_fresh;
    char hist[32][512]; int nhist, pos;
    int hover_link;
    bool loading, secure;
    img_t imgs[MAX_IMGS]; int nimgs;
    bool img_loading, pending_push; char pending[512]; int gen;
    char js_status[200];
    char status[160];
    video_t *vid; char vsrc[512];         /* lecteur de la balise <video> (un seul par page) */
    ytpage_t *yt;                          /* page YouTube dessinée par BTOS (sinon nul) */
    css_sheet_t *css;                      /* feuilles de style de la page (sinon : feuille par défaut) */
    uint32_t page_bg;                      /* fond de <body> (0 = blanc) */
    int css_files;
    bool montrer_noscript;                 /* page presque vide : on montre quand même les <noscript> */
    champ_t champs[MAX_CHAMPS]; int nchamps, champ_actif;    /* champ_actif : -1 si aucune case choisie */
    formulaire_t forms[MAX_FORMS];
    bool accueil, erreur;                  /* page d'accueil BTNav ; page d'erreur de BTNav */
    char acc_q[256]; int acc_n, acc_survol;  /* recherche tapée sur l'accueil et zone survolée */
} browser_t;

static const font_t *fnt(int f) {
    switch (f) { case F_BOLD: return font_bold; case F_H1: return font_big; case F_H2: return font_h2; case F_MONO: return font_mono; }
    return font_ui;
}

/* ================================================================ pages internes */
static const char *home_html = "<title>Accueil</title>";   /* le dessin est fait par acc_dessiner */

/* ================================================================ outils URL */
static bool starts(const char *s, const char *p) { return !strnicmp(s, p, strlen(p)); }

static void url_encode(const char *s, char *out, int max) {
    int n = 0;
    static const char hex[] = "0123456789ABCDEF";
    for (; *s && n < max - 4; s++) {
        uint8_t c = *s;
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.') out[n++] = c;
        else if (c == ' ') out[n++] = '+';
        else { out[n++] = '%'; out[n++] = hex[c >> 4]; out[n++] = hex[c & 15]; }
    }
    out[n] = 0;
}

/* « http://hote:port/chemin » -> composants */
static bool url_split(const char *url, char *host, int *port, char *path, bool *https) {
    *https = starts(url, "https://");
    if (!starts(url, "http://") && !*https) return false;
    const char *p = url + (*https ? 8 : 7);
    int i = 0;
    while (*p && *p != '/' && *p != ':' && *p != '?' && i < 250) host[i++] = *p++;
    host[i] = 0;
    *port = *https ? 443 : 80;
    if (*p == ':') { p++; *port = 0; while (*p >= '0' && *p <= '9') *port = *port * 10 + *p++ - '0'; }
    if (*p == '/') strncpy(path, p, 400);
    else snprintf(path, 400, "/%s", p);
    for (char *c = path; *c; c++) if (*c == '#') { *c = 0; break; }
    return host[0] != 0;
}

static void normalize_path(char *url) {
    char *start = strstr(url, "://");
    if (!start) return;
    char *path = start + 3;
    while (*path && *path != '/') path++;
    if (!*path) return;
    char out[512]; int n = 0;
    char *q = path; char *query = 0;
    for (char *c = path; *c; c++) if (*c == '?') { query = c; break; }
    while (*q && q != query && n < 500) {
        if (q[0] == '/' && q[1] == '.' && q[2] == '.' && (q[3] == '/' || q[3] == 0 || q + 3 == query)) {
            while (n > 0 && out[n - 1] != '/') n--;
            if (n > 0) n--;
            q += 3;
            continue;
        }
        if (q[0] == '/' && q[1] == '.' && (q[2] == '/' || q + 2 == query)) { q += 2; continue; }
        out[n++] = *q++;
    }
    if (!n) out[n++] = '/';
    out[n] = 0;
    char tail[512] = "";
    if (query) strncpy(tail, query, sizeof tail);
    snprintf(path, 512 - (path - url), "%s%s", out, tail);
}

static bool url_resolve(const char *base, const char *href, char *out, int max) {
    while (*href == ' ') href++;
    if (!*href || href[0] == '#' || starts(href, "javascript:") || starts(href, "mailto:")) return false;
    if (starts(href, "http://") || starts(href, "https://") || starts(href, "btos:")) { strncpy(out, href, max); return true; }
    if (href[0] == '/' && href[1] == '/') { snprintf(out, max, "%s:%s", starts(base, "https://") ? "https" : "http", href); return true; }
    if (!starts(base, "http://") && !starts(base, "https://")) return false;
    const char *hs = base + (starts(base, "https://") ? 8 : 7), *he = hs;
    while (*he && *he != '/' && *he != '?') he++;
    if (href[0] == '/') snprintf(out, max, "%.*s%s", (int)(he - base), base, href);
    else if (href[0] == '?') {
        const char *q = he; while (*q && *q != '?') q++;
        snprintf(out, max, "%.*s%s", (int)(q - base), base, href);
    } else {
        const char *q = he, *slash = he;
        while (*q && *q != '?') { if (*q == '/') slash = q; q++; }
        if (slash == he && *he != '/') snprintf(out, max, "%.*s/%s", (int)(he - base), base, href);
        else snprintf(out, max, "%.*s/%s", (int)(slash - base), base, href);
    }
    normalize_path(out);
    return true;
}

/* ================================================================ mise en page HTML */
#define MAXD 256
/* élément ouvert : son style et l'état de mise en page à restaurer à sa fermeture */
typedef struct {
    char tag[12];
    css_style_t st;
    int disp;                       /* affichage retenu (les enfants d'un conteneur flex passent en ligne) */
    bool blocky;
    int left, right, indent, link, list_depth;
    bool link_css, no_ul;
    uint32_t inline_bg, cur_bg; int inline_rad;
    int box, mb, pb;                /* run du fond (ou -1), marge et retrait du bas */
    /* conteneur en colonnes (rangée flex ou grille) */
    int ncols, col, rang_y, rang_bas, cg, cd;       /* rangée en cours ; bords du contenu */
    short cx[CSS_MAX_COLS], cw[CSS_MAX_COLS];
    int ecart;
    int occupe;                     /* cet élément est posé dans une colonne : nombre de colonnes prises (0 : non) */
} frame_t;

typedef struct {
    browser_t *b;
    int left, right, x, y, indent;
    int line_first;          /* premier run de la ligne courante */
    bool space, line_empty;
    int gap;                 /* espace vertical déjà ajouté (évite les doublons) */
    int link; bool link_css, no_ul;
    int list_n[8]; int list_depth;
    char word[512]; int wlen;
    frame_t *fr; css_node_t *nodes; int depth;
    css_style_t root;
    const css_style_t *st;   /* style courant (élément ouvert le plus récent) */
    uint32_t inline_bg, cur_bg; int inline_rad;
    int vw;
    int form, nform, nchamp;              /* formulaire en cours (-1 : aucun), nombre de formulaires et de cases */
} lay_t;

static int cur_font(lay_t *L) {
    const css_style_t *s = L->st;
    if (s->mono || s->pre) return F_MONO;
    if (s->font_px >= 26) return F_H1;
    if (s->font_px >= 19) return F_H2;
    if (s->weight >= 600) return F_BOLD;
    return F_UI;
}

static int pool_add(browser_t *b, const char *s, int n) {
    if (b->pool_len + n + 1 > b->pool_cap) {
        int nc = b->pool_cap ? b->pool_cap * 2 : 65536;
        while (nc < b->pool_len + n + 1) nc *= 2;
        char *np = kmalloc(nc);
        if (b->pool) { memcpy(np, b->pool, b->pool_len); kfree(b->pool); }
        b->pool = np; b->pool_cap = nc;
    }
    int off = b->pool_len;
    memcpy(b->pool + off, s, n);
    b->pool[off + n] = 0;
    b->pool_len += n + 1;
    return off;
}

static run_t *run_add(browser_t *b) {
    if (b->nruns == b->cap_runs) {
        int nc = b->cap_runs ? b->cap_runs * 2 : 1024;
        run_t *nr = kmalloc(nc * sizeof *nr);
        if (b->runs) { memcpy(nr, b->runs, b->nruns * sizeof *nr); kfree(b->runs); }
        b->runs = nr; b->cap_runs = nc;
    }
    run_t *r = &b->runs[b->nruns++];
    memset(r, 0, sizeof *r);
    return r;
}

static void finish_line(lay_t *L) {
    browser_t *b = L->b;
    int asc = 0, desc = 0, maxx = 0;
    for (int i = L->line_first; i < b->nruns; i++) {
        run_t *r = &b->runs[i];
        if (r->font == F_BOX) continue;
        if (r->font == F_IMG || r->font == F_VIDEO || r->font == F_FIELD) { if (r->h > asc) asc = r->h; if (r->x + r->w > maxx) maxx = r->x + r->w; continue; }
        if (r->font >= F_BULLET) continue;
        const font_t *f = fnt(r->font);
        if (f->ascent > asc) asc = f->ascent;
        if (f->height - f->ascent > desc) desc = f->height - f->ascent;
        if (L->st->align) { int e = r->x + text_width(f, b->pool + r->off); if (e > maxx) maxx = e; }
    }
    int h = asc + desc;
    if (!h) h = fnt(cur_font(L))->height;
    int shift = 0;                                  /* text-align: center / right */
    if (L->st->align && maxx > 0 && maxx < L->right) shift = L->st->align == 1 ? (L->right - maxx) / 2 : L->right - maxx;
    for (int i = L->line_first; i < b->nruns; i++) {
        run_t *r = &b->runs[i];
        if (r->font == F_BOX) continue;
        if (r->font == F_BULLET) r->y = L->y + asc * 6 / 10;
        else if (r->font == F_IMG || r->font == F_VIDEO || r->font == F_FIELD) r->y = L->y + asc - r->h;
        else if (r->font != F_HR) r->y = L->y + asc - fnt(r->font)->ascent;
        if (shift && r->font != F_HR) r->x += shift;
    }
    L->y += h + 4;
    L->line_first = b->nruns;
}

static void newline(lay_t *L, bool force) {
    if (L->line_empty && !force) return;
    finish_line(L);
    L->x = L->left + L->indent;
    L->line_empty = true;
    L->space = false;
    L->gap = 0;
}

static void vgap(lay_t *L, int g) {
    newline(L, false);
    if (L->gap < g) { L->y += g - L->gap; L->gap = g; }
}

static int lum(uint32_t c) { return (int)(((c >> 16) & 255) * 3 + ((c >> 8) & 255) * 6 + (c & 255)) / 10; }

/* ajoute un mot ; forced = couleur imposée (0 : couleur du style, ou des liens) */
static void emit(lay_t *L, const char *s, int n, uint32_t forced) {
    if (!n) return;
    browser_t *b = L->b;
    int f = cur_font(L);
    char tmp[512]; memcpy(tmp, s, n); tmp[n] = 0;
    int w = text_width(fnt(f), tmp);
    int sp = L->space && !L->line_empty ? fnt(f)->glyphs[0].adv : 0;
    if (!L->st->pre && !L->line_empty && L->x + sp + w > L->right) { newline(L, false); sp = 0; }
    L->x += sp;
    uint32_t col = forced ? forced : (L->link >= 0 && !L->link_css ? LINK : L->st->color);
    /* texte illisible (même teinte que le fond, ou fond en image que BTOS ne dessine pas) : on corrige */
    uint32_t bg = (L->inline_bg >> 24) >= 128 ? L->inline_bg : L->cur_bg;
    int d = lum(col) - lum(bg);
    if ((d < 0 ? -d : d) < 60 || (col >> 24) < 60) col = lum(bg) > 140 ? INK : RGB(245, 245, 245);
    run_t *r = run_add(b);
    r->x = L->x; r->y = L->y; r->off = pool_add(b, s, n); r->len = n; r->font = f;
    r->color = col; r->link = L->link;
    r->bg = L->inline_bg; r->radius = L->inline_rad; r->flags = L->link >= 0 && L->no_ul ? RF_NOUL : 0;
    L->x += w;
    L->line_empty = false; L->space = false; L->gap = 0;
}

static void flush_word(lay_t *L) {
    if (L->wlen) { emit(L, L->word, L->wlen, 0); L->wlen = 0; }
}

static void put_cp(lay_t *L, int cp) {
    if (L->wlen > 500) flush_word(L);
    if (L->st->upper) {                                   /* text-transform: uppercase */
        if (cp >= 'a' && cp <= 'z') cp -= 32;
        else if (cp >= 0xE0 && cp <= 0xFE && cp != 0xF7) cp -= 32;
    }
    if (cp > 255) {
        const char *rep = "?";
        if (cp == 0x2019 || cp == 0x2018) rep = "'";
        else if (cp == 0x201C || cp == 0x201D) rep = "\"";
        else if (cp == 0x2013 || cp == 0x2014) rep = "-";
        else if (cp == 0x2026) rep = "...";
        else if (cp == 0x153) rep = "oe";
        else if (cp == 0x152) rep = "OE";
        else if (cp == 0x2022) rep = "\xc2\xb7";
        else if (cp == 0x20AC) rep = "EUR";
        else if (cp == 0x2192) rep = "->";
        int n = strlen(rep); memcpy(L->word + L->wlen, rep, n); L->wlen += n;
        return;
    }
    if (cp < 0x80) L->word[L->wlen++] = cp;
    else { L->word[L->wlen++] = 0xC0 | (cp >> 6); L->word[L->wlen++] = 0x80 | (cp & 0x3F); }
}

static int entity(const char **pp) {
    const char *p = *pp + 1;
    static const struct { const char *n; int cp; } ents[] = {
        {"amp",'&'},{"lt",'<'},{"gt",'>'},{"quot",'"'},{"apos",'\''},{"nbsp",' '},{"eacute",0xE9},{"egrave",0xE8},
        {"ecirc",0xEA},{"euml",0xEB},{"agrave",0xE0},{"acirc",0xE2},{"ccedil",0xE7},{"ugrave",0xF9},{"ucirc",0xFB},
        {"ocirc",0xF4},{"icirc",0xEE},{"iuml",0xEF},{"Eacute",0xC9},{"Agrave",0xC0},{"copy",0xA9},{"reg",0xAE},
        {"laquo",0xAB},{"raquo",0xBB},{"middot",0xB7},{"deg",0xB0},{"hellip",0x2026},{"mdash",0x2014},{"ndash",0x2013},
        {"rsquo",0x2019},{"lsquo",0x2018},{"ldquo",0x201C},{"rdquo",0x201D},{"euro",0x20AC},{"bull",0x2022},{"times",0xD7},
        {"uuml",0xFC},{"ouml",0xF6},{"auml",0xE4},{"szlig",0xDF},{"ntilde",0xF1},{"rarr",0x2192},
    };
    if (*p == '#') {
        p++;
        int v = 0, hex = (*p == 'x' || *p == 'X');
        if (hex) p++;
        while ((*p >= '0' && *p <= '9') || (hex && ((*p | 32) >= 'a' && (*p | 32) <= 'f'))) {
            v = v * (hex ? 16 : 10) + (*p <= '9' ? *p - '0' : (*p | 32) - 'a' + 10); p++;
        }
        if (*p == ';') p++;
        *pp = p;
        return v ? v : '?';
    }
    for (unsigned i = 0; i < sizeof ents / sizeof *ents; i++) {
        int l = strlen(ents[i].n);
        if (!strncmp(p, ents[i].n, l) && p[l] == ';') { *pp = p + l + 1; return ents[i].cp; }
    }
    *pp += 1;
    return '&';
}

/* lit un attribut (href, alt…) dans le texte d'une balise */
static bool attr(const char *tag, int tlen, const char *name, char *out, int max) {
    int nl = strlen(name);
    for (int i = 0; i + nl < tlen; i++) {
        if (strnicmp(tag + i, name, nl) || (i && tag[i - 1] != ' ' && tag[i - 1] != '\n' && tag[i - 1] != '\t')) continue;
        int j = i + nl;
        while (j < tlen && tag[j] == ' ') j++;
        if (j >= tlen || tag[j] != '=') continue;
        j++;
        while (j < tlen && tag[j] == ' ') j++;
        char q = (tag[j] == '"' || tag[j] == '\'') ? tag[j++] : 0;
        int n = 0;
        while (j < tlen && n < max - 1 && (q ? tag[j] != q : (tag[j] != ' ' && tag[j] != '>'))) {
            if (tag[j] == '&') {                       /* entités : &amp; &#039; &eacute;… */
                const char *ep = tag + j;
                int cp = entity(&ep);
                j = (int)(ep - tag);
                if (cp < 0x80) out[n++] = cp;
                else if (cp < 0x800 && n < max - 2) { out[n++] = 0xC0 | (cp >> 6); out[n++] = 0x80 | (cp & 0x3F); }
                else if (n < max - 3) { out[n++] = 0xE0 | (cp >> 12); out[n++] = 0x80 | ((cp >> 6) & 0x3F); out[n++] = 0x80 | (cp & 0x3F); }
                continue;
            }
            out[n++] = tag[j++];
        }
        out[n] = 0;
        return true;
    }
    return false;
}

static bool is(const char *name, const char *t) { return !stricmp(name, t); }

static bool url_resolve(const char *base, const char *href, char *out, int max);
static int img_register(browser_t *b, const char *src) {
    char u[512];
    if (!url_resolve(b->url, src, u, sizeof u)) return -1;
    for (int i = 0; i < b->nimgs; i++) if (!strcmp(b->imgs[i].url, u)) return i;
    if (b->nimgs >= MAX_IMGS) return -1;
    img_t *im = &b->imgs[b->nimgs];
    strncpy(im->url, u, sizeof im->url);
    im->state = IMG_WAIT; im->px = 0; im->nw = im->nh = 0;
    return b->nimgs++;
}

/* attribut sans valeur (« hidden ») : on parcourt vraiment les attributs, pour ne pas le confondre avec class="hidden" */
static bool has_flag(const char *tag, int tlen, const char *name) {
    int nl = strlen(name), i = 0;
    while (i < tlen) {
        while (i < tlen && (tag[i] == ' ' || tag[i] == '\n' || tag[i] == '\t' || tag[i] == '\r' || tag[i] == '/')) i++;
        int s = i;
        while (i < tlen && tag[i] != '=' && tag[i] != ' ' && tag[i] != '\n' && tag[i] != '\t' && tag[i] != '>' && tag[i] != '/') i++;
        if (i - s == nl && !strnicmp(tag + s, name, nl)) return true;
        while (i < tlen && tag[i] == ' ') i++;
        if (i < tlen && tag[i] == '=') {
            i++;
            while (i < tlen && tag[i] == ' ') i++;
            if (i < tlen && (tag[i] == '"' || tag[i] == '\'')) { char q = tag[i++]; while (i < tlen && tag[i] != q) i++; i++; }
            else while (i < tlen && tag[i] != ' ' && tag[i] != '>') i++;
        }
        if (i == s) i++;
    }
    return false;
}

static bool is_alnum(char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-'; }

/* saute le contenu d'un élément masqué ; renvoie la position après </nom>, ou 0 si elle est introuvable */
static const char *skip_elem(const char *p, const char *end, const char *name) {
    int nl = strlen(name), d = 1;
    while (p < end) {
        if (*p != '<') { p++; continue; }
        if (end - p > 4 && !strncmp(p, "<!--", 4)) { const char *e = p + 4; while (e + 3 <= end && strncmp(e, "-->", 3)) e++; p = e + 3; continue; }
        if (end - p > 7 && !strnicmp(p, "<script", 7) && !is_alnum(p[7]) && strcmp(name, "script")) {
            p += 7; while (p + 9 <= end && strnicmp(p, "</script", 8)) p++;
            continue;
        }
        bool cl = p + 1 < end && p[1] == '/';
        const char *t = p + 1 + cl;
        if (end - t > nl && !strnicmp(t, name, nl) && !is_alnum(t[nl])) {
            if (cl) d--;
            else {
                const char *e = t; while (e < end && *e != '>') e++;
                if (e > t && e[-1] != '/') d++;
            }
            if (!d) { while (p < end && *p != '>') p++; return p < end ? p + 1 : end; }
        }
        p++;
    }
    return 0;
}

/* bloc sans texte (flèche, icône, espaceur) : on le traite en ligne pour ne pas casser la ligne */
static bool empty_elem(const char *p, const char *end, const char *name) {
    int nl = strlen(name), d = 1;
    const char *lim = end - p > 400 ? p + 400 : end;
    while (p < lim) {
        if (*p == '<') {
            bool cl = p + 1 < lim && p[1] == '/';
            const char *t = p + 1 + cl;
            if (lim - t > nl && !strnicmp(t, name, nl) && !is_alnum(t[nl])) { d += cl ? -1 : 1; if (!d) return true; }
            if (!cl && lim - t > 3 && (!strnicmp(t, "img", 3) || !strnicmp(t, "input", 5) || !strnicmp(t, "br", 2))) return false;
            while (p < lim && *p != '>') p++;
            p++;
            continue;
        }
        if (*p == '&' && lim - p > 6 && !strncmp(p, "&nbsp;", 6)) { p += 6; continue; }
        if (*p != ' ' && *p != '\n' && *p != '\t' && *p != '\r') return false;
        p++;
    }
    return false;
}

static bool in_list(const char *n, const char *const *l) { for (; *l; l++) if (!strcmp(n, *l)) return true; return false; }
static const char *const void_tags[] = { "br", "hr", "img", "input", "meta", "link", "wbr", "area", "base", "col", "embed",
                                         "param", "source", "track", "keygen", 0 };
static const char *const closes_p[] = { "p", "div", "ul", "ol", "dl", "h1", "h2", "h3", "h4", "h5", "h6", "table", "pre",
    "blockquote", "section", "article", "header", "footer", "nav", "main", "aside", "form", "hr", "figure", "address",
    "fieldset", "details", "menu", 0 };

static css_sheet_t *ua_sheet;
static const css_sheet_t *sheet_of(browser_t *b) {
    if (b->css) return b->css;
    if (!ua_sheet) ua_sheet = css_new();
    return ua_sheet;
}

static void vgap(lay_t *L, int g);
/* ferme l'élément ouvert le plus récent */
static void pop_frame(lay_t *L) {
    frame_t *f = &L->fr[L->depth - 1];
    browser_t *b = L->b;
    flush_word(L);
    if (f->blocky) {
        newline(L, false);
        if (f->ncols && f->rang_bas > L->y) L->y = f->rang_bas;          /* la plus haute colonne fait la hauteur */
        L->y += f->pb;
        if (f->box >= 0) b->runs[f->box].h = L->y - b->runs[f->box].y;
        if (f->pb || f->box >= 0) L->gap = 0;
        L->left = f->left; L->right = f->right; L->indent = f->indent;
        L->x = L->left + L->indent;
    }
    L->link = f->link; L->link_css = f->link_css; L->no_ul = f->no_ul;
    L->inline_bg = f->inline_bg; L->inline_rad = f->inline_rad; L->cur_bg = f->cur_bg;
    L->list_depth = f->list_depth;
    if (f->disp == CSS_D_INLINE_BLOCK && !L->line_empty) L->space = true;
    int mb = f->blocky ? f->mb : -1;
    L->depth--;
    L->st = L->depth ? &L->fr[L->depth - 1].st : &L->root;
    int occupe = f->occupe;
    if (mb >= 0) vgap(L, mb);
    if (occupe && L->depth) {                       /* colonne terminée : on revient aux bords du conteneur */
        frame_t *par = &L->fr[L->depth - 1];
        if (L->y > par->rang_bas) par->rang_bas = L->y;
        par->col += occupe;
        L->left = par->cg; L->right = par->cd; L->indent = 0; L->x = L->left;
        L->y = par->rang_bas; L->gap = 0;
    }
}

/* ferme jusqu'à l'élément « name » (sauf si l'on rencontre d'abord l'un des « stops ») */
static void close_to(lay_t *L, const char *name, const char *const *stops) {
    for (int i = L->depth - 1; i >= 0; i--) {
        if (!strcmp(L->fr[i].tag, name)) { while (L->depth > i) pop_frame(L); return; }
        if (stops && in_list(L->fr[i].tag, stops)) return;
    }
}

/* balises fermées implicitement par HTML (<li> suivant, <p> suivi d'un bloc…) */
static void implicit_close(lay_t *L, const char *n) {
    static const char *const s_li[] = { "ul", "ol", "menu", 0 };
    static const char *const s_cell[] = { "tr", "table", 0 };
    static const char *const s_tr[] = { "table", 0 };
    static const char *const s_dl[] = { "dl", 0 };
    static const char *const s_p[] = { "div", "section", "article", "li", "td", "th", "body", "blockquote", "main", "header",
                                       "footer", "nav", "aside", "form", "button", "table", 0 };
    if (!strcmp(n, "li")) close_to(L, "li", s_li);
    else if (!strcmp(n, "td") || !strcmp(n, "th")) { close_to(L, "td", s_cell); close_to(L, "th", s_cell); }
    else if (!strcmp(n, "tr")) close_to(L, "tr", s_tr);
    else if (!strcmp(n, "dt") || !strcmp(n, "dd")) { close_to(L, "dt", s_dl); close_to(L, "dd", s_dl); }
    if (in_list(n, closes_p)) close_to(L, "p", s_p);
}

static int clampi(int v, int a, int z) { return v < a ? a : v > z ? z : v; }

/* ajoute une adresse de lien à la page ; renvoie son numéro, ou -1 */
static int lien_ajouter(browser_t *b, const char *href) {
    if (b->nlinks >= 4000) return -1;
    if (b->nlinks == b->cap_links) {
        int nc = b->cap_links ? b->cap_links * 2 : 128;
        char **nl = kmalloc(nc * sizeof *nl);
        if (b->links) { memcpy(nl, b->links, b->nlinks * sizeof *nl); kfree(b->links); }
        b->links = nl; b->cap_links = nc;
    }
    b->links[b->nlinks] = kmalloc(strlen(href) + 1);
    strcpy(b->links[b->nlinks], href);
    return b->nlinks++;
}

/* case de saisie (ou champ caché) : la place dans la page et retient sa valeur d'une mise en forme à l'autre */
static void poser_champ(lay_t *L, const char *tag, int tlen, const char *type, int largeur_css) {
    browser_t *b = L->b;
    int i = L->nchamp;
    if (i >= MAX_CHAMPS) return;
    L->nchamp++;
    champ_t *c = &b->champs[i];
    if (i >= b->nchamps) {
        memset(c, 0, sizeof *c);
        attr(tag, tlen, "name", c->nom, sizeof c->nom);
        attr(tag, tlen, "value", c->val, sizeof c->val);
        if (!attr(tag, tlen, "placeholder", c->aide, sizeof c->aide)) attr(tag, tlen, "aria-label", c->aide, sizeof c->aide);
        c->cache = !strnicmp(type, "hidden", 7);
        c->secret = !strnicmp(type, "password", 9);
        c->form = L->form;
        b->nchamps = i + 1;
    }
    if (c->cache) return;
    int maxw = L->right - L->left - L->indent, w = largeur_css > 60 ? largeur_css : 280;
    if (w > maxw) w = maxw;
    if (w < 40) return;
    if (!L->line_empty && L->x + w > L->right) newline(L, false);
    else if (L->space && !L->line_empty) L->x += 6;
    run_t *r = run_add(b);
    r->x = L->x; r->y = L->y; r->w = w; r->h = 28; r->font = F_FIELD; r->off = i; r->len = 0; r->link = -1;
    L->x += w;
    L->line_empty = false; L->space = true; L->gap = 0;
}

/* Une rangée flex contient-elle de vraies colonnes (du texte, des images), ou seulement quelques mots côte à
 * côte (un menu) ? On regarde ses enfants directs, en ignorant ceux que le style masque. */
typedef struct { int n; int fixe[CSS_MAX_COLS], grow[CSS_MAX_COLS]; int gros; } enfants_t;

static void compter_enfants(lay_t *L, const css_sheet_t *sheet, const char *p, const char *end, int largeur,
                            const css_style_t *conteneur, enfants_t *e) {
    memset(e, 0, sizeof *e);
    int prof = 0, texte = 0, compte = -1;
    if (L->depth >= MAXD - 1) return;            /* les enfants sont posés au cran L->depth, juste sous le conteneur */
    const char *lim = end - p > 60000 ? p + 60000 : end;          /* les très gros blocs suffisent à décider */
    while (p < lim) {
        if (*p != '<') { if ((uint8_t)*p > ' ' && compte >= 0) texte++; p++; continue; }
        if (lim - p > 4 && !strncmp(p, "<!--", 4)) { p += 4; while (p + 3 <= lim && strncmp(p, "-->", 3)) p++; p += 3; continue; }
        const char *s = p + 1;
        bool fin = *s == '/';
        if (fin) s++;
        char nom[16]; int n = 0;
        while (s < lim && (is_alnum(*s) || *s == '-') && n < 15) { char c = *s++; nom[n++] = c >= 'A' && c <= 'Z' ? c + 32 : c; }
        nom[n] = 0;
        while (s < lim && (is_alnum(*s) || *s == '-')) s++;
        const char *tag = s;
        char q = 0;
        while (s < lim && (q || *s != '>')) { if (*s == '"' || *s == '\'') q = q == *s ? 0 : (q ? q : *s); s++; }
        int tlen = (int)(s - tag);
        p = s < lim ? s + 1 : lim;
        if (!n) continue;
        if (!fin && (is(nom, "script") || is(nom, "style") || is(nom, "template") || is(nom, "svg") || is(nom, "noscript"))) {
            const char *apres = skip_elem(p, end, nom);
            p = apres ? apres : lim;
            continue;
        }
        bool vide = in_list(nom, void_tags) || (tlen && tag[tlen - 1] == '/');
        if (fin) {
            if (!prof) break;                                     /* fin du conteneur */
            prof--;
            if (!prof && compte >= 0) { if (texte > 50) e->gros++; compte = -1; }
            continue;
        }
        if (compte >= 0 && is(nom, "img")) texte += 40;
        if (!prof) {                                              /* un enfant direct : est-il visible ? */
            char id[64] = "", cls[300] = "", sty[200] = "";
            attr(tag, tlen, "id", id, sizeof id);
            attr(tag, tlen, "class", cls, sizeof cls);
            attr(tag, tlen, "style", sty, sizeof sty);
            css_style_t st;
            css_node(&L->nodes[L->depth], nom, id, cls);
            css_node_attrs(&L->nodes[L->depth], tag, tlen);
            css_compute(sheet, L->nodes, L->depth, sty, conteneur, largeur, L->vw, &st);
            bool cache = st.hide || st.invisible || st.hors_flux || has_flag(tag, tlen, "hidden") || is(nom, "input")
                         || is(nom, "br") || is(nom, "meta") || is(nom, "link");
            if (!cache) {
                if (e->n < CSS_MAX_COLS) {
                    e->fixe[e->n] = st.basis > 0 ? st.basis : st.width > 0 ? st.width : 0;
                    e->grow[e->n] = st.grow;
                }
                compte = e->n++;
                texte = 0;
                if (vide) { if (is(nom, "img")) e->gros++; compte = -1; }
            }
        }
        if (!vide) prof++;
    }
}

/* choisit les colonnes d'un conteneur qui vient d'être ouvert (f->ncols = 0 : pas de colonnes) */
static void preparer_colonnes(lay_t *L, const css_sheet_t *sheet, frame_t *f, const char *p, const char *end) {
    int W = L->right - L->left, n = 0, px[CSS_MAX_COLS], part[CSS_MAX_COLS];
    int ecart = f->st.gap ? f->st.gap : 12;
    if (W < 300) return;
    if (f->st.display == CSS_D_GRID) {
        n = f->st.grid_n;
        for (int i = 0; i < n; i++) { px[i] = f->st.grid_px[i]; part[i] = f->st.grid_fr[i]; }
    } else {
        if (f->st.display != CSS_D_FLEX || f->st.flex_col) return;
        enfants_t e;
        compter_enfants(L, sheet, p, end, W, &f->st, &e);
        if (e.n < 2 || e.gros < 1) return;                    /* un menu : on le laisse en ligne */
        if (e.n > CSS_MAX_COLS) {                             /* des cartes qui passent à la ligne */
            if (!f->st.flex_wrap) return;
            int base = e.fixe[0] >= 120 ? e.fixe[0] : 240;
            n = (W + ecart) / (base + ecart);
            if (n > CSS_MAX_COLS) n = CSS_MAX_COLS;
            for (int i = 0; i < n; i++) { px[i] = 0; part[i] = 100; }
        } else {
            n = e.n;
            for (int i = 0; i < n; i++) {
                px[i] = e.fixe[i] > 0 && e.fixe[i] < W ? e.fixe[i] : 0;
                part[i] = px[i] ? 0 : e.grow[i] ? e.grow[i] * 100 : 100;
            }
        }
    }
    if (n < 2) return;
    /* les largeurs fixes d'abord, le reste se partage ; trop étroit : on reste l'un sous l'autre */
    int libre = W - ecart * (n - 1), parts = 0;
    for (int i = 0; i < n; i++) { if (px[i]) libre -= px[i]; else parts += part[i] ? part[i] : 100; }
    if (libre < 0 || (parts && libre < 90)) {
        if (n > 3) return;
        libre = W - ecart * (n - 1); parts = 100 * n;
        for (int i = 0; i < n; i++) { px[i] = 0; part[i] = 100; }
    }
    int x = L->left;
    for (int i = 0; i < n; i++) {
        int w = px[i] ? px[i] : (int)((long)libre * (part[i] ? part[i] : 100) / parts);
        if (w < 90) return;
        f->cx[i] = x; f->cw[i] = w;
        x += w + ecart;
    }
    f->ncols = n; f->col = 0; f->ecart = ecart;
    f->cg = L->left; f->cd = L->right;
    f->rang_y = f->rang_bas = L->y;
}

static void layout(browser_t *b, int width) {
    if (b->yt) {                                    /* la vue YouTube a sa propre mise en page */
        b->nruns = 0; b->pool_len = 0;
        for (int i = 0; i < b->nlinks; i++) kfree(b->links[i]);
        b->nlinks = 0; b->hover_link = -1;
        b->laid_w = width;
        return;
    }
    b->nruns = 0; b->pool_len = 0;
    for (int i = 0; i < b->nlinks; i++) kfree(b->links[i]);
    b->nlinks = 0;
    b->title[0] = 0;
    b->page_bg = 0;
    const css_sheet_t *sheet = sheet_of(b);
    lay_t L; memset(&L, 0, sizeof L);
    L.b = b; L.left = 28; L.right = width - 28; L.x = L.left; L.y = 22; L.form = -1;
    L.line_empty = true; L.link = -1;
    L.fr = kmalloc(MAXD * sizeof *L.fr);
    L.nodes = kmalloc(MAXD * sizeof *L.nodes);
    css_root_style(&L.root, INK);
    L.st = &L.root;
    L.cur_bg = RGB(255, 255, 255);
    L.vw = width;
    bool in_title = false, in_head = false;
    int tl = 0;
    const char *p = b->html, *end = b->html + b->html_len;
    while (p < end && *p) {
        if (*p == '<') {
            if (!strncmp(p, "<!--", 4)) { const char *e = p + 4; while (e + 3 <= end && strncmp(e, "-->", 3)) e++; p = e + 3; continue; }
            const char *s = p + 1;
            bool close = *s == '/';
            if (close) s++;
            if (!((*s | 32) >= 'a' && (*s | 32) <= 'z') && *s != '!') { put_cp(&L, '<'); p++; continue; }
            char name[16]; int n = 0;
            while (s < end && (((*s | 32) >= 'a' && (*s | 32) <= 'z') || (*s >= '0' && *s <= '9') || *s == '!' || *s == '-') && n < 15)
                { char c = *s++; name[n++] = (c >= 'A' && c <= 'Z') ? c + 32 : c; }
            name[n] = 0;
            while (s < end && is_alnum(*s)) s++;           /* nom trop long (éléments personnalisés) */
            const char *tag = s; const char *e = s;
            char q = 0;
            while (e < end && (q || *e != '>')) { if (*e == '"' || *e == '\'') q = q == *e ? 0 : (q ? q : *e); e++; }
            int tlen = e - tag;
            p = e < end ? e + 1 : end;

            /* <template> : le « shadow DOM » déclaratif est affiché, comme dans un navigateur ; le reste est ignoré,
             * en comptant les imbrications */
            if (is(name, "template")) {
                if (!close && !has_flag(tag, tlen, "shadowrootmode") && !has_flag(tag, tlen, "shadowroot")) {
                    const char *q2 = skip_elem(p, end, "template");
                    p = q2 ? q2 : end;
                }
                continue;
            }
            /* balises dont le contenu est ignoré */
            if (!close && (is(name, "script") || is(name, "style") || is(name, "svg") || is(name, "math"))) {
                char endtag[24]; snprintf(endtag, sizeof endtag, "</%s", name);
                int el = strlen(endtag);
                while (p < end && strnicmp(p, endtag, el)) p++;
                while (p < end && *p != '>') p++;
                if (p < end) p++;
                continue;
            }
            if (is(name, "title")) { in_title = !close; continue; }
            if (is(name, "head")) { in_head = !close; continue; }
            if (is(name, "body")) in_head = false;
            if (in_head || name[0] == '!') continue;
            flush_word(&L);
            if (close) {
                if (is(name, "br")) { if (L.line_empty) L.y += fnt(cur_font(&L))->height + 4; newline(&L, false); continue; }
                if (is(name, "form")) L.form = -1;
                close_to(&L, name, 0);
                continue;
            }

            /* ---- ouverture d'un élément : style calculé par le moteur CSS */
            bool vd = in_list(name, void_tags) || (tlen && tag[tlen - 1] == '/' && !is(name, "a") && !is(name, "div"));
            implicit_close(&L, name);
            char id[64] = "", cls[300] = "", sty[1400] = "";
            attr(tag, tlen, "id", id, sizeof id);
            attr(tag, tlen, "class", cls, sizeof cls);
            {                                               /* anciens attributs de présentation */
                char a[64]; int k = 0;
                if (attr(tag, tlen, "bgcolor", a, sizeof a)) k += snprintf(sty + k, sizeof sty - k, "background-color:%s;", a);
                if (is(name, "font") && attr(tag, tlen, "color", a, sizeof a)) k += snprintf(sty + k, sizeof sty - k, "color:%s;", a);
                if (!is(name, "img") && attr(tag, tlen, "align", a, sizeof a)) k += snprintf(sty + k, sizeof sty - k, "text-align:%s;", a);
                char st2[1200];
                if (attr(tag, tlen, "style", st2, sizeof st2)) snprintf(sty + k, sizeof sty - k, "%s", st2);
            }
            bool room = L.depth < MAXD - 1;
            css_style_t st;
            if (room) {
                css_node(&L.nodes[L.depth], name, id, cls);
                css_node_attrs(&L.nodes[L.depth], tag, tlen);
                css_compute(sheet, L.nodes, L.depth, sty, L.st, L.right - L.left - L.indent, L.vw, &st);
            } else st = *L.st;
            if (is(name, "noscript") && !b->montrer_noscript) st.hide = true;
            bool root_el = is(name, "html") || is(name, "body");
            if (!root_el && (st.hide || st.invisible || has_flag(tag, tlen, "hidden"))) {      /* élément masqué */
                if (!vd) { const char *q2 = skip_elem(p, end, name); if (q2) p = q2; }
                continue;
            }

            if (is(name, "br")) { if (L.line_empty) L.y += fnt(cur_font(&L))->height + 4; newline(&L, false); continue; }
            if (is(name, "hr")) {
                vgap(&L, 8);
                run_t *r = run_add(b); r->x = L.left + L.indent; r->y = L.y; r->len = L.right - L.left - L.indent; r->font = F_HR; r->link = -1;
                L.y += 10; L.gap = 10;
                continue;
            }
            if (is(name, "img")) {
                char alt[120] = "", src[480] = "", ws[12] = "", hs[12] = "";
                attr(tag, tlen, "alt", alt, sizeof alt);
                attr(tag, tlen, "src", src, sizeof src);
                attr(tag, tlen, "width", ws, sizeof ws);
                attr(tag, tlen, "height", hs, sizeof hs);
                int dw = 0, dh = 0;
                for (char *c = ws; *c >= '0' && *c <= '9'; c++) dw = dw * 10 + *c - '0';
                for (char *c = hs; *c >= '0' && *c <= '9'; c++) dh = dh * 10 + *c - '0';
                if (st.width > 0 && !dw) dw = st.width;
                int idx = src[0] ? img_register(b, src) : -1;
                img_t *im = idx >= 0 ? &b->imgs[idx] : 0;
                if (im && im->state == IMG_OK) {                 /* taille réelle, ajustée aux attributs */
                    if (!dw && !dh) { dw = im->nw; dh = im->nh; }
                    else if (!dh) dh = dw * im->nh / im->nw;
                    else if (!dw) dw = dh * im->nw / im->nh;
                }
                int maxw = L.right - L.left - L.indent;
                if (dw > maxw) { dh = dh * maxw / dw; dw = maxw; }
                if (im && dw >= 8 && dh >= 8 && im->state != IMG_FAIL) {
                    if (!L.line_empty && L.x + dw > L.right) newline(&L, false);
                    else if (L.space && !L.line_empty) L.x += 4;
                    run_t *r = run_add(b);
                    r->x = L.x; r->y = L.y; r->w = dw; r->h = dh; r->font = F_IMG; r->off = idx; r->len = 0;
                    r->link = L.link;
                    L.x += dw; L.line_empty = false; L.space = false; L.gap = 0;
                } else if (alt[0] && dw != 1) {
                    char t[130]; snprintf(t, sizeof t, "[%s]", alt);
                    emit(&L, t, strlen(t), RGBA(20, 24, 40, 130));
                    L.space = true;
                }
                continue;
            }
            if (is(name, "input")) {
                char v[80] = "", ty[20] = "";
                attr(tag, tlen, "type", ty, sizeof ty);
                if (is(ty, "checkbox") || is(ty, "radio") || is(ty, "file")) continue;
                if (is(ty, "submit") || is(ty, "image") || is(ty, "button") || is(ty, "reset")) {
                    if (!attr(tag, tlen, "value", v, sizeof v) || !v[0]) snprintf(v, sizeof v, "%s", is(ty, "image") ? "OK" : "");
                    if (!v[0]) continue;
                    char cible[32];
                    int ancien = L.link, lien = -1;
                    if (L.form >= 0 && (is(ty, "submit") || is(ty, "image"))) {
                        snprintf(cible, sizeof cible, "btos:envoyer:%d", L.form);
                        lien = lien_ajouter(b, cible);
                    }
                    if (!L.line_empty) { L.x += 8; L.space = false; }
                    L.link = lien; L.inline_bg = RGB(228, 231, 240); L.inline_rad = 8;
                    emit(&L, v, strlen(v), INK);
                    L.link = ancien; L.inline_bg = 0; L.inline_rad = 0; L.space = true; L.x += 6;
                    continue;
                }
                poser_champ(&L, tag, tlen, ty, st.width);
                continue;
            }
            if (is(name, "textarea")) {                      /* case de recherche de certains sites (Google) */
                poser_champ(&L, tag, tlen, "text", st.width);
                const char *q2 = skip_elem(p, end, "textarea");
                if (q2) p = q2;
                continue;
            }
            if (is(name, "form")) {
                if (L.nform < MAX_FORMS) {
                    formulaire_t *fo = &b->forms[L.nform];
                    char m[8] = "";
                    fo->action[0] = 0;
                    attr(tag, tlen, "action", fo->action, sizeof fo->action);
                    attr(tag, tlen, "method", m, sizeof m);
                    fo->post = !stricmp(m, "post");
                    L.form = L.nform++;
                }
            }
            if (is(name, "select")) {                        /* liste déroulante : on montre le premier choix */
                const char *q2 = skip_elem(p, end, "select");
                const char *o = p, *oe = q2 ? q2 : end;
                while (o < oe && strnicmp(o, "<option", 7)) o++;
                while (o < oe && *o != '>') o++;
                char t[80] = "["; int k = 1;
                for (o++; o < oe && *o != '<' && k < 70; o++) if (*o != '\n' && *o != '\r') t[k++] = *o;
                while (k > 1 && t[k - 1] == ' ') k--;
                if (k > 1) { t[k++] = ']'; t[k] = 0; emit(&L, t, k, RGBA(20, 24, 40, 150)); L.space = true; }
                if (q2) p = q2;
                continue;
            }
            if (vd || !room) continue;

            /* ---- on empile l'élément */
            frame_t *f = &L.fr[L.depth];
            strncpy(f->tag, name, sizeof f->tag - 1); f->tag[sizeof f->tag - 1] = 0;
            f->st = st;
            int disp = st.display;
            frame_t *par = L.depth ? &L.fr[L.depth - 1] : 0;
            if (par && par->disp == CSS_D_FLEX && !par->st.flex_col
                && (disp == CSS_D_BLOCK || disp == CSS_D_LIST_ITEM || disp == CSS_D_TABLE || disp == CSS_D_FLEX))
                disp = CSS_D_INLINE_BLOCK;                   /* éléments d'une rangée flex : côte à côte */
            if (disp == CSS_D_CONTENTS) disp = CSS_D_INLINE;
            bool en_colonne = par && par->ncols && !st.hors_flux && !is(name, "br");
            if (en_colonne) disp = st.display == CSS_D_GRID ? CSS_D_GRID : st.display == CSS_D_FLEX ? CSS_D_FLEX : CSS_D_BLOCK;
            if (!en_colonne && (disp == CSS_D_BLOCK || disp == CSS_D_FLEX) && !root_el && (st.bg >> 24) < 16 && empty_elem(p, end, name))
                disp = CSS_D_INLINE;
            f->disp = disp;
            f->blocky = disp == CSS_D_BLOCK || disp == CSS_D_FLEX || disp == CSS_D_GRID || disp == CSS_D_LIST_ITEM || disp == CSS_D_TABLE || disp == CSS_D_TABLE_ROW;
            f->ncols = 0; f->occupe = 0;
            f->left = L.left; f->right = L.right; f->indent = L.indent; f->link = L.link; f->list_depth = L.list_depth;
            f->link_css = L.link_css; f->no_ul = L.no_ul;
            f->inline_bg = L.inline_bg; f->inline_rad = L.inline_rad; f->cur_bg = L.cur_bg;
            f->box = -1; f->mb = 0; f->pb = 0;
            if (en_colonne) {                        /* on place l'élément dans la colonne suivante */
                int prend = st.toute_la_largeur ? par->ncols : 1;
                newline(&L, false);
                if (par->col + prend > par->ncols) {
                    par->col = 0;
                    par->rang_y = par->rang_bas + par->ecart;
                    par->rang_bas = par->rang_y;
                }
                f->occupe = prend;
                L.left = par->cx[par->col];
                L.right = prend == 1 ? L.left + par->cw[par->col] : par->cd;
                L.indent = 0; L.x = L.left; L.y = par->rang_y; L.gap = 0;
                f->left = L.left; f->right = L.right; f->indent = 0;
            }
            L.depth++;
            L.st = &f->st;
            bool has_bg = (st.bg >> 24) >= 16;
            if (root_el && (st.bg >> 24) >= 128) { b->page_bg = st.bg | 0xFF000000u; L.cur_bg = b->page_bg; has_bg = false; }

            if (f->blocky) {
                bool head = name[0] == 'h' && name[1] >= '1' && name[1] <= '6' && !name[2];
                bool list = is(name, "ul") || is(name, "ol") || is(name, "menu");
                int dt = head ? 16 : (is(name, "p") || is(name, "table")) ? 10 : (list || is(name, "blockquote")) ? (L.list_depth ? 2 : 8)
                       : is(name, "pre") ? 8 : is(name, "li") ? 3 : 2;
                int db = head ? 8 : is(name, "p") ? 10 : list ? (L.list_depth ? 2 : 8) : (is(name, "pre") || is(name, "blockquote")) ? 8 : 2;
                vgap(&L, st.m_set[0] && !st.m_auto[0] ? clampi(st.m[0], 0, 40) : dt);
                f->mb = st.m_set[2] && !st.m_auto[2] ? clampi(st.m[2], 0, 40) : db;
                /* boîte : marges, largeur maximale (centrée si margin: auto), retraits */
                int ol = L.left + L.indent, W = L.right - ol;
                int ml = st.m_auto[3] ? 0 : clampi(st.m[3], 0, W / 3), mr = st.m_auto[1] ? 0 : clampi(st.m[1], 0, W / 3);
                int bw = W - ml - mr;
                int lim = st.max_width > 0 ? st.max_width : -1;
                if (st.width > 0 && (st.m_auto[1] || st.m_auto[3] || has_bg)) lim = lim > 0 && lim < st.width ? lim : st.width;
                if (lim >= 120 && lim < bw) {
                    if (st.m_auto[3] && st.m_auto[1]) ml += (bw - lim) / 2;
                    else if (st.m_auto[3]) ml += bw - lim;
                    bw = lim;
                }
                int bl = ol + ml;
                int pl = clampi(st.p[3], 0, bw / 4), pr = clampi(st.p[1], 0, bw / 4);
                int pt = clampi(st.p[0], 0, 48);
                f->pb = clampi(st.p[2], 0, 48);
                if (has_bg) {
                    run_t *r = run_add(b);
                    r->font = F_BOX; r->x = bl; r->y = L.y; r->w = bw; r->h = 0; r->color = st.bg; r->link = -1;
                    r->radius = clampi(st.radius, 0, 16);
                    f->box = b->nruns - 1;
                    if ((st.bg >> 24) >= 128) L.cur_bg = st.bg;
                    if (!pt) pt = 6;
                    if (!f->pb) f->pb = 6;
                    if (!pl) pl = 8;
                    if (!pr) pr = 8;
                }
                if (pt) { L.y += pt; L.gap = 0; }
                L.left = bl + pl; L.right = bl + bw - pr; L.indent = 0; L.x = L.left;
                if (L.right - L.left < 60) { L.left = f->left; L.right = f->right; L.indent = f->indent; L.x = L.left + L.indent; }
                preparer_colonnes(&L, sheet, f, p, end);
                if (list) { if (L.list_depth < 8) L.list_n[L.list_depth] = is(name, "ol") ? 1 : 0; L.list_depth++; }
                if (disp == CSS_D_LIST_ITEM && !st.list_none) {           /* puce ou numéro */
                    int d = L.list_depth ? L.list_depth - 1 : 0;
                    char bullet[12];
                    run_t *r = run_add(b);
                    if (d < 8 && L.list_n[d]) {
                        snprintf(bullet, sizeof bullet, "%d.", L.list_n[d]++);
                        int bwid = text_width(fnt(cur_font(&L)), bullet);
                        r->x = L.left - bwid - 8; r->off = pool_add(b, bullet, strlen(bullet)); r->len = strlen(bullet);
                        r->font = cur_font(&L);
                    } else { r->x = L.left - 14; r->font = F_BULLET; }
                    r->y = L.y; r->color = ACC; r->link = -1;
                }
            } else if (disp == CSS_D_TABLE_CELL) {
                if (!L.line_empty) { L.x += 18; L.space = false; }
            } else if (disp == CSS_D_INLINE_BLOCK) {
                if (!L.line_empty) L.space = true;
            }
            if (has_bg && !f->blocky) {
                L.inline_bg = st.bg; L.inline_rad = clampi(st.radius, 0, 10);
                if ((st.bg >> 24) >= 128) L.cur_bg = st.bg;
            }
            if (st.color_set) L.link_css = true;
            if (is(name, "a")) {
                /* deux liens qui se suivent : les sites les séparent avec du CSS, on met un espace */
                if (b->nruns && b->runs[b->nruns - 1].link >= 0 && !L.line_empty) L.space = true;
                char href[480];
                if (attr(tag, tlen, "href", href, sizeof href) && b->nlinks < 4000) {
                    L.link = lien_ajouter(b, href);
                    L.link_css = st.color_set;
                    L.no_ul = st.no_underline;
                }
                continue;
            }
            if (is(name, "button") && L.form >= 0) {
                char ty[12] = "";
                attr(tag, tlen, "type", ty, sizeof ty);
                if (!is(ty, "button") && !is(ty, "reset")) {
                    char cible[32];
                    snprintf(cible, sizeof cible, "btos:envoyer:%d", L.form);
                    L.link = lien_ajouter(b, cible);
                    L.no_ul = true; L.link_css = true;
                }
            }
            if (is(name, "video")) {                     /* lecteur vidéo (flux BTV1 de la passerelle du PC) */
                char src[480] = "", ws[12] = "", hs[12] = "", ds[12] = "";
                attr(tag, tlen, "src", src, sizeof src);
                attr(tag, tlen, "width", ws, sizeof ws);
                attr(tag, tlen, "height", hs, sizeof hs);
                attr(tag, tlen, "data-duree", ds, sizeof ds);
                int dw = 0, dh = 0, dur = 0;
                for (char *c = ws; *c >= '0' && *c <= '9'; c++) dw = dw * 10 + *c - '0';
                for (char *c = hs; *c >= '0' && *c <= '9'; c++) dh = dh * 10 + *c - '0';
                for (char *c = ds; *c >= '0' && *c <= '9'; c++) dur = dur * 10 + *c - '0';
                if (dw <= 0) dw = 640;
                if (dh <= 0) dh = dw * 9 / 16;
                int maxw = L.right - L.left - L.indent;
                if (dw > maxw) { dh = dh * maxw / dw; dw = maxw; }
                char full[512];
                if (src[0] && url_resolve(b->url, src, full, sizeof full) && starts(full, "http://")) {
                    if (!b->vid || strcmp(b->vsrc, full)) {
                        if (b->vid) video_close(b->vid);
                        b->vid = video_open(full, dur);
                        strncpy(b->vsrc, full, sizeof b->vsrc);
                    }
                    if (!L.line_empty) newline(&L, false);
                    run_t *r = run_add(b);
                    r->x = L.x; r->y = L.y; r->w = dw; r->h = dh + 34; r->font = F_VIDEO;
                    r->link = -1;
                    L.x += dw; L.line_empty = false; L.space = false; L.gap = 0;
                    newline(&L, false);
                }
                continue;
            }
            continue;
        }

        /* texte */
        int cp;
        if (*p == '&') cp = entity(&p);
        else cp = utf8_next(&p);
        if (in_title) { if (tl < 120) { if (cp == '\n' || cp == '\t') cp = ' '; if (cp < 256 && cp >= 32) { if (cp < 0x80) b->title[tl++] = cp; else { b->title[tl++] = 0xC0 | (cp >> 6); b->title[tl++] = 0x80 | (cp & 0x3F); } b->title[tl] = 0; } } continue; }
        if (in_head) continue;
        if (L.st->pre) {
            if (cp == '\n') { flush_word(&L); if (L.line_empty) L.y += fnt(F_MONO)->height + 4; newline(&L, false); continue; }
            if (cp == '\r') continue;
            if (cp == '\t') { for (int k = 0; k < 4; k++) put_cp(&L, ' '); continue; }
            put_cp(&L, cp);
            continue;
        }
        if (cp == ' ' || cp == '\n' || cp == '\t' || cp == '\r' || cp == 0xA0) { flush_word(&L); L.space = true; continue; }
        put_cp(&L, cp);
    }
    flush_word(&L);
    while (L.depth) pop_frame(&L);
    newline(&L, false);
    kfree(L.fr); kfree(L.nodes);
    b->doc_h = L.y + 30;
    b->laid_w = width;
    /* titre : on retire les espaces superflus */
    while (b->title[0] == ' ') memmove(b->title, b->title + 1, strlen(b->title));
}

/* ================================================================ chargement */
/* ================================================================ pages qui exigent JavaScript */
/* longueur approximative du texte visible et nombre de scripts */
static void page_stats(const char *h, int len, int *text, int *scripts) {
    *text = 0; *scripts = 0;
    for (int i = 0; i < len; i++) {
        if (h[i] != '<') { if ((uint8_t)h[i] > ' ') (*text)++; continue; }
        if (!strnicmp(h + i, "<noscript", 9)) {          /* ne compte pas comme du contenu */
            while (i < len && strnicmp(h + i, "</noscript", 10)) i++;
        }
        if (!strnicmp(h + i, "<script", 7) || !strnicmp(h + i, "<style", 6)) {
            bool sc = !strnicmp(h + i, "<script", 7);
            if (sc) (*scripts)++;
            const char *endtag = sc ? "</script" : "</style";
            int el = strlen(endtag);
            while (i < len && strnicmp(h + i, endtag, el)) i++;
        }
        if (!strnicmp(h + i, "<head", 5) && h[i + 5] != 'e') { /* l'en-tête ne compte pas comme du texte visible */
            while (i < len && strnicmp(h + i, "</head", 6)) { if (!strnicmp(h + i, "<script", 7)) (*scripts)++; i++; }
        }
        while (i < len && h[i] != '>') i++;
    }
}

/* Cherche <meta http-equiv="refresh" content="N;url=..."> : renvoie l'URL cible (navigateur sans JavaScript) */
static bool meta_refresh(const char *h, int len, char *out, int max) {
    for (int i = 0; i + 10 < len && i < 200000; i++) {
        /* une redirection placée dans <noscript> vise les navigateurs sans JavaScript (Google renvoie ainsi
         * vers « activez JavaScript ») : on ne la suit pas */
        if (!strnicmp(h + i, "<noscript", 9)) {
            while (i + 10 < len && strnicmp(h + i, "</noscript", 10)) i++;
            continue;
        }
        if (strnicmp(h + i, "<meta", 5)) continue;
        int e = i; while (e < len && h[e] != '>') e++;
        bool refresh = false;
        for (int k = i; k + 7 < e; k++) if (!strnicmp(h + k, "refresh", 7)) { refresh = true; break; }
        if (!refresh) continue;
        for (int k = i; k + 4 < e; k++) {
            if (strnicmp(h + k, "url=", 4)) continue;
            k += 4;
            if (h[k] == '\'' || h[k] == '"') k++;
            int n = 0;
            while (k < e && h[k] != '"' && h[k] != '\'' && h[k] != ' ' && n < max - 1) {
                if (!strncmp(h + k, "&amp;", 5)) { out[n++] = '&'; k += 5; continue; }
                out[n++] = h[k++];
            }
            out[n] = 0;
            return n > 0;
        }
    }
    return false;
}

/* Ajoute en haut de la page un bandeau expliquant que le site a besoin de JavaScript */
static char *js_banner(const char *host, const char *html, int len, int *outlen) {
    char ban[2048];
    int n = snprintf(ban, sizeof ban,
        "<h2>Page vide dans BTOS</h2>"
        "<p>La connexion a réussi (%s), mais ce site construit toute sa page avec un JavaScript que BTOS ne gère pas "
        "encore.</p><ul>", host);
    if (strstr(host, "google."))
        n += snprintf(ban + n, sizeof ban - n,
            "<li>Pour chercher sur le web, tapez vos mots-clés dans la barre d'adresse : "
            "BTOS utilise <a href=\"https://lite.duckduckgo.com/lite/\">DuckDuckGo Lite</a>, qui fonctionne sans JavaScript.</li>");
    if (strstr(host, "youtube.") || strstr(host, "youtu.be"))
        n += snprintf(ban + n, sizeof ban - n,
            "<li>Pour parcourir les vidéos sans JavaScript, essayez une interface alternative à YouTube (service externe "
            "qui récupère YouTube pour vous) : <a href=\"https://yewtu.be/feed/popular\">yewtu.be</a> ou "
            "<a href=\"https://inv.nadeko.net/feed/popular\">inv.nadeko.net</a>. La lecture des vidéos n'est pas encore "
            "possible dans BTOS (il faut un décodeur vidéo).</li>");
    n += snprintf(ban + n, sizeof ban - n, "</ul><hr>");
    char *o = kmalloc(n + len + 1);
    memcpy(o, ban, n); memcpy(o + n, html, len); o[n + len] = 0;
    *outlen = n + len;
    return o;
}

static void yt_free(browser_t *b);
static void set_html(browser_t *b, const char *html, int len) {
    yt_free(b);
    css_free(b->css); b->css = 0; b->css_files = 0; b->page_bg = 0;
    if (b->vid) { video_close(b->vid); b->vid = 0; b->vsrc[0] = 0; }   /* nouvelle page : on arrête la vidéo */
    for (int i = 0; i < b->nimgs; i++) if (b->imgs[i].px) kfree(b->imgs[i].px);
    b->nimgs = 0;
    if (b->html) kfree(b->html);
    b->html = kmalloc(len + 1);
    memcpy(b->html, html, len);
    b->html[len] = 0;
    b->html_len = len;
    b->laid_w = 0;
    b->title[0] = 0;
    for (int i = 0; i + 7 < len; i++)
        if (!strnicmp(b->html + i, "<title>", 7)) {
            int j = i + 7, n = 0;
            while (j < len && b->html[j] != '<' && n < 100) { char c = b->html[j++]; b->title[n++] = (c == '\n' || c == '\t') ? ' ' : c; }
            b->title[n] = 0;
            break;
        }
    b->scroll = 0;
    b->hover_link = -1;
    b->nchamps = 0;
    b->champ_actif = -1;
    b->accueil = false; b->erreur = false;
}

static void error_page(browser_t *b, const char *title, const char *msg, const char *url) {
    char h[2048];
    int n = snprintf(h, sizeof h, "<title>%s</title><h1>%s</h1><p>%s</p>", title, title, msg);
    if (url && starts(url, "https://")) {
        char enc[600]; url_encode(url, enc, sizeof enc);
        n += snprintf(h + n, sizeof h - n,
            "<h2>Que faire ?</h2><ul>"
            "<li><a href=\"%s\">Réessayer</a></li>"
            "<li><a href=\"http://frogfind.com/read.php?a=%s\">Ouvrir une version simplifiée via FrogFind</a> "
            "(service externe qui récupère la page à votre place).</li>"
            "<li><a href=\"btos:accueil\">Retour à l'accueil</a></li></ul>", url, enc);
    } else n += snprintf(h + n, sizeof h - n, "<p><a href=\"btos:accueil\">Retour à l'accueil</a></p>");
    set_html(b, h, n);
    b->erreur = true;
}


/* ================================================================ JavaScript des pages */
typedef struct { char id[64]; char *html; bool text; } mutation_t;
typedef struct {
    const char *src; int len;          /* HTML d'origine */
    char *out; int olen, ocap;         /* sortie de document.write du script courant */
    mutation_t mut[32]; int nmut;
    char title[128]; bool title_set;
} page_ctx_t;

static void pc_append(page_ctx_t *p, const char *s, int n) {
    if (p->olen + n + 1 > p->ocap) {
        int nc = (p->ocap + n) * 2 + 256;
        char *nb = kmalloc(nc);
        if (p->out) { memcpy(nb, p->out, p->olen); kfree(p->out); }
        p->out = nb; p->ocap = nc;
    }
    memcpy(p->out + p->olen, s, n); p->olen += n; p->out[p->olen] = 0;
}
static void pg_write(void *ud, const char *s, int n) { pc_append(ud, s, n); }
static void pg_alert(void *ud, const char *m) { (void)ud; wm_message_box("Message de la page", m); }
static void pg_print(void *ud, const char *s, int n) { (void)ud; kprintf("[js] %.*s", n, s); }

/* trouve l'élément id="..." : renvoie le début et la fin de son contenu */
static bool find_elem(const char *h, int len, const char *id, int *cs, int *ce) {
    int il = strlen(id);
    for (int i = 0; i + il + 4 < len; i++) {
        if (strnicmp(h + i, "id=", 3)) continue;
        int k = i + 3; char q = (h[k] == '"' || h[k] == '\'') ? h[k++] : 0;
        if (strncmp(h + k, id, il) || (q ? h[k + il] != q : (h[k + il] != ' ' && h[k + il] != '>'))) continue;
        int st = i; while (st > 0 && h[st] != '<') st--;
        char tag[16]; int t = 0;
        for (int x = st + 1; x < len && t < 15 && (((h[x] | 32) >= 'a' && (h[x] | 32) <= 'z') || (h[x] >= '0' && h[x] <= '9')); x++) tag[t++] = h[x];
        tag[t] = 0;
        int x = i; while (x < len && h[x] != '>') x++;
        if (x >= len) return false;
        *cs = x + 1;
        int depth = 1, tl = t;
        for (int y = *cs; y + tl + 2 < len; y++) {
            if (h[y] != '<') continue;
            if (h[y + 1] == '/' && !strnicmp(h + y + 2, tag, tl)) { if (--depth == 0) { *ce = y; return true; } }
            else if (!strnicmp(h + y + 1, tag, tl) && !((h[y + 1 + tl] | 32) >= 'a' && (h[y + 1 + tl] | 32) <= 'z')) depth++;
        }
        *ce = len;
        return true;
    }
    return false;
}

static bool pg_get(void *ud, const char *id, char *out, int max) {
    page_ctx_t *p = ud;
    for (int m = p->nmut - 1; m >= 0; m--) if (!strcmp(p->mut[m].id, id)) { snprintf(out, max, "%s", p->mut[m].html); return true; }
    int cs, ce;
    if (!find_elem(p->src, p->len, id, &cs, &ce)) return false;
    int n = ce - cs; if (n > max - 1) n = max - 1;
    memcpy(out, p->src + cs, n); out[n] = 0;
    return true;
}
static void pg_set(void *ud, const char *id, const char *html, bool text) {
    page_ctx_t *p = ud;
    if (p->nmut == 32) return;
    mutation_t *m = &p->mut[p->nmut++];
    strncpy(m->id, id, sizeof m->id);
    int n = strlen(html);
    m->html = kmalloc(n * 5 + 1);
    if (!text) memcpy(m->html, html, n + 1);
    else {                                              /* textContent : on échappe le HTML */
        int k = 0;
        for (int i = 0; i < n; i++) {
            if (html[i] == '<') { memcpy(m->html + k, "&lt;", 4); k += 4; }
            else if (html[i] == '>') { memcpy(m->html + k, "&gt;", 4); k += 4; }
            else if (html[i] == '&') { memcpy(m->html + k, "&amp;", 5); k += 5; }
            else m->html[k++] = html[i];
        }
        m->html[k] = 0;
    }
}

/* Exécute les scripts de la page dans l'ordre et renvoie le HTML transformé (ou NULL si aucun script). */
static char *run_page_scripts(window_t *w, browser_t *b, const char *html, int len, int *outlen) {
    page_ctx_t *pc = kcalloc(sizeof *pc);
    pc->src = html; pc->len = len;
    js_host_t h; memset(&h, 0, sizeof h);
    h.ud = pc; h.print = pg_print; h.write = pg_write; h.alert = pg_alert; h.get_html = pg_get; h.set_html = pg_set;
    h.title = b->title;
    js_t *js = 0;
    int ok = 0, bad = 0, scripts = 0, ext = 0;
    char first_err[160] = "";
    char *res = 0; int rlen = 0, rcap = 0;
    int copied = 0;
    #define RAPP(s, n) do { int _n = (n); if (rlen + _n + 1 > rcap) { int nc = (rcap + _n) * 2 + 1024; char *nb = kmalloc(nc); if (res) { memcpy(nb, res, rlen); kfree(res); } res = nb; rcap = nc; } memcpy(res + rlen, (s), _n); rlen += _n; res[rlen] = 0; } while (0)
    for (int i = 0; i + 8 < len; i++) {
        if (html[i] != '<' || strnicmp(html + i, "<script", 7) || ((html[i + 7] | 32) >= 'a' && (html[i + 7] | 32) <= 'z')) continue;
        int te = i; while (te < len && html[te] != '>') te++;
        if (te >= len) break;
        char type[48] = "", src[480] = "";
        attr(html + i + 7, te - i - 7, "type", type, sizeof type);
        attr(html + i + 7, te - i - 7, "src", src, sizeof src);
        int ce = te + 1;
        while (ce + 9 <= len && strnicmp(html + ce, "</script", 8)) ce++;
        int end = ce; while (end < len && html[end] != '>') end++;
        if (end < len) end++;
        bool runnable = !type[0] || strstr(type, "javascript") || strstr(type, "ecmascript");
        if (!runnable) { i = end - 1; continue; }
        scripts++;
        if (!js) { js = js_new(32u << 20, &h); if (!js) break; }
        const char *code = html + te + 1; int clen = ce - te - 1;
        uint8_t *dl = 0;
        if (src[0]) {                                     /* script externe : seulement s'il est raisonnable */
            char u[512], host[256], path[400]; int port; bool https;
            if (ext >= 4 || !url_resolve(b->url, src, u, sizeof u) || !url_split(u, host, &port, path, &https)) { i = end - 1; continue; }
            ext++;
            snprintf(b->status, sizeof b->status, "Chargement d'un script (%s)...", host);
            wm_dirty(); wm_pump();
            http_resp_t r;
            bool got = http_get(host, port, path, https, &r);
            if (!wm_alive(w)) { if (got) kfree(r.body); break; }
            if (!got || r.status != 200 || r.len > 200000) { if (got) kfree(r.body); i = end - 1; continue; }
            dl = r.body; code = (char *)r.body; clen = r.len;
        }
        snprintf(b->status, sizeof b->status, "Exécution de JavaScript (%d)...", scripts);
        wm_dirty();
        pc->olen = 0;
        char err[200];
        if (kjs_run(js, code, clen, 0, 0, err, sizeof err)) ok++;
        else { bad++; if (!first_err[0]) snprintf(first_err, sizeof first_err, "%s", err); }
        if (dl) kfree(dl);
        if (!wm_alive(w)) break;
        /* le script est remplacé par ce qu'il a écrit avec document.write */
        RAPP(html + copied, i - copied);
        if (pc->olen) RAPP(pc->out, pc->olen);
        copied = end;
        i = end - 1;
    }
    if (js) js_free(js);
    if (!scripts) { kfree(pc); if (res) kfree(res); return 0; }
    RAPP(html + copied, len - copied);
    /* modifications faites par getElementById(...).innerHTML = ... */
    for (int m = 0; m < pc->nmut; m++) {
        int cs, ce2;
        if (find_elem(res, rlen, pc->mut[m].id, &cs, &ce2)) {
            int nl = strlen(pc->mut[m].html);
            char *nr = kmalloc(rlen - (ce2 - cs) + nl + 1);
            memcpy(nr, res, cs); memcpy(nr + cs, pc->mut[m].html, nl); memcpy(nr + cs + nl, res + ce2, rlen - ce2);
            rlen = rlen - (ce2 - cs) + nl; nr[rlen] = 0;
            kfree(res); res = nr;
        }
        kfree(pc->mut[m].html);
    }
    if (pc->out) kfree(pc->out);
    kfree(pc);
    if (bad) snprintf(b->js_status, sizeof b->js_status, "JavaScript : %d/%d scripts exécutés (%s)", ok, ok + bad, first_err);
    else snprintf(b->js_status, sizeof b->js_status, "JavaScript : %d script%s exécuté%s", ok, ok > 1 ? "s" : "", ok > 1 ? "s" : "");
    *outlen = rlen;
    return res;
}

/* ================================================================ YouTube
 * Les pages YouTube contiennent leurs données dans un script « var ytInitialData = {...}; ».
 * Le moteur JavaScript de BTOS exécute ces données, puis le script /Systeme/youtube.js qui construit la page. */
static bool is_youtube(const char *host) {
    return !stricmp(host, "youtube.com") || !stricmp(host, "www.youtube.com") || !stricmp(host, "m.youtube.com") || !stricmp(host, "youtu.be");
}

/* extrait l'objet littéral qui suit « name = » (accolades équilibrées, chaînes respectées) */
static bool extract_obj(const char *h, int len, const char *name, int *start, int *end) {
    int nl = strlen(name);
    for (int i = 0; i + nl + 4 < len; i++) {
        if (strncmp(h + i, name, nl)) continue;
        int k = i + nl;
        if (h[k] == '"' || h[k] == '\'') k++;
        if (h[k] == ']') k++;
        while (k < len && h[k] == ' ') k++;
        if (h[k] != '=') continue;
        k++;
        while (k < len && h[k] == ' ') k++;
        if (h[k] != '{') continue;
        int depth = 0; char q = 0;
        for (int x = k; x < len; x++) {
            char c = h[x];
            if (q) { if (c == '\\') x++; else if (c == q) q = 0; continue; }
            if (c == '"' || c == '\'') q = c;
            else if (c == '{') depth++;
            else if (c == '}' && --depth == 0) { *start = k; *end = x + 1; return true; }
        }
        return false;
    }
    return false;
}

static char *youtube_page(window_t *w, browser_t *b, const char *html, int len, int *outlen, char *err, int emax) {
    vfs_file_t *rf = vfs_find("/Systeme/youtube.js");
    if (!rf) { snprintf(err, emax, "script /Systeme/youtube.js introuvable"); return 0; }
    static const char *names[] = { "ytInitialData", "ytInitialPlayerResponse" };
    int total = rf->size + 64, s[2] = {0}, e[2] = {0};
    bool have[2];
    for (int i = 0; i < 2; i++) { have[i] = extract_obj(html, len, names[i], &s[i], &e[i]); if (have[i]) total += e[i] - s[i] + 64; }
    if (!have[0] && !have[1]) { snprintf(err, emax, "données YouTube introuvables dans la page"); return 0; }
    char *src = kmalloc(total); int n = 0;
    for (int i = 0; i < 2; i++) if (have[i]) {
        n += snprintf(src + n, total - n, "var %s = ", names[i]);
        memcpy(src + n, html + s[i], e[i] - s[i]); n += e[i] - s[i];
        src[n++] = ';'; src[n++] = '\n';
    }
    memcpy(src + n, rf->data, rf->size); n += rf->size;
    snprintf(b->status, sizeof b->status, "Le moteur JavaScript lit les données YouTube (%d Ko)...", n / 1024);
    wm_dirty(); wm_pump();
    if (!wm_alive(w)) { kfree(src); return 0; }
    page_ctx_t *pc = kcalloc(sizeof *pc);
    js_host_t h; memset(&h, 0, sizeof h);
    h.ud = pc; h.write = pg_write; h.print = pg_print; h.alert = pg_alert;
    js_t *js = js_new(80u << 20, &h);
    char *out = 0;
    if (!js) snprintf(err, emax, "mémoire insuffisante (lancez QEMU avec -m 512)");
    else {
        js_set_limit(js, 60000000);
        uint32_t t0 = ticks;
        if (kjs_run(js, src, n, 0, 0, err, emax) && pc->olen) {
            out = pc->out; pc->out = 0; *outlen = pc->olen;
            snprintf(b->js_status, sizeof b->js_status, "YouTube affiché par le moteur JavaScript de BTOS (%d,%d s)",
                     (ticks - t0) / 100, (ticks - t0) / 10 % 10);
        } else if (!err[0]) snprintf(err, emax, "le script d'affichage n'a rien produit");
        js_free(js);
    }
    if (pc->out) kfree(pc->out);
    kfree(pc); kfree(src);
    return out;
}

/* ================================================================ Vue YouTube
 * Quand youtube.com passe par la passerelle du PC, celle-ci renvoie des données en texte simple (format « BTYT1 »,
 * voir tools/passerelle-youtube.py) et le navigateur dessine lui-même une page dans le style de YouTube :
 * barre de recherche, catégories, grille de miniatures, page vidéo avec lecteur, description et suggestions. */
#define YT_MAX 24
#define YT_HDR 58
static void draw_img(surface_t *s, img_t *im, int x, int y, int w, int h, bool hover);
typedef struct { char id[16], title[200], chan[80], views[40], dur[16]; int img; } ytcard_t;
enum { H_CARD, H_CHIP, H_QUAL, H_PLAYER, H_LOGO, H_SEARCH, H_GO };
typedef struct { rect_t r; int kind, arg; } ythit_t;
struct ytpage {
    bool watch;
    char query[120];
    ytcard_t cards[YT_MAX]; int ncards;
    char vid[16], title[200], chan[80], views[40], date[20], qual[16];
    char *desc; int desc_len;
    ythit_t hits[64]; int nhits;
    char sq[120]; int sql; bool sfocus;   /* barre de recherche : texte tapé, curseur actif */
};

static const uint32_t YT_TXT = RGB(15, 15, 15), YT_GRIS = RGB(96, 96, 96), YT_PUCE = RGB(242, 242, 242), YT_ROUGE = RGB(255, 0, 0);
static const char *yt_cats[] = { "Tout", "Musique", "Jeux vidéo", "Actualités", "Sport", "Science", "Humour", "Cuisine" };
#define YT_NCATS 8
static const char *yt_quals[] = { "basse", "moyenne", "haute" };

static void yt_free(browser_t *b) {
    if (!b->yt) return;
    if (b->yt->desc) kfree(b->yt->desc);
    kfree(b->yt);
    b->yt = 0;
}

/* copie le champ n° i (séparés par des tabulations) de la ligne [l, e) */
static void yt_field(const char *l, const char *e, int i, char *out, int max) {
    while (i > 0 && l < e) { if (*l++ == '\t') i--; }
    int n = 0;
    while (l < e && *l != '\t' && n < max - 1) out[n++] = *l++;
    while (n > 0 && ((uint8_t)out[n - 1] & 0xC0) == 0x80 && l < e && *l != '\t') n--;   /* pas de caractère UTF-8 coupé */
    if (n > 0 && ((uint8_t)out[n - 1] & 0xC0) == 0xC0 && l < e && *l != '\t') n--;
    out[n] = 0;
}

static int yt_num(const char *l, const char *e, int i) {
    char t[16]; yt_field(l, e, i, t, sizeof t);
    int v = 0; for (char *c = t; *c >= '0' && *c <= '9'; c++) v = v * 10 + *c - '0';
    return v;
}

static void yt_parse(browser_t *b, const char *d, int len) {
    yt_free(b);
    ytpage_t *y = kcalloc(sizeof *y);
    b->yt = y;
    int dcap = len + 1;
    y->desc = kmalloc(dcap); y->desc[0] = 0;
    const char *p = d, *end = d + len;
    while (p < end) {
        const char *e = p; while (e < end && *e != '\n') e++;
        if (e - p >= 2 && p[1] == '\t') {
            char k = p[0];
            if (k == 'T') { yt_field(p, e, 1, b->title, sizeof b->title); }
            else if (k == 'Q') {
                yt_field(p, e, 1, y->query, sizeof y->query);
                bool cat = false;
                for (int i = 1; i < YT_NCATS; i++) if (!stricmp(y->query, yt_cats[i])) cat = true;
                if (!cat) { strncpy(y->sq, y->query, sizeof y->sq - 1); y->sql = strlen(y->sq); }
            }
            else if (k == 'V' && y->ncards < YT_MAX) {
                ytcard_t *c = &y->cards[y->ncards++];
                yt_field(p, e, 1, c->id, sizeof c->id);
                yt_field(p, e, 2, c->title, sizeof c->title);
                yt_field(p, e, 3, c->chan, sizeof c->chan);
                yt_field(p, e, 4, c->views, sizeof c->views);
                yt_field(p, e, 5, c->dur, sizeof c->dur);
                char u[128]; snprintf(u, sizeof u, "http://10.0.2.2:8090/thumb?v=%s", c->id);
                c->img = img_register(b, u);
            } else if (k == 'P') {
                char src[400]; yt_field(p, e, 1, src, sizeof src);
                if (b->vid) video_close(b->vid);
                b->vid = video_open(src, yt_num(p, e, 4));
                strncpy(b->vsrc, src, sizeof b->vsrc);
                y->watch = true;
            } else if (k == 'I') {
                yt_field(p, e, 1, y->vid, sizeof y->vid);
                yt_field(p, e, 2, y->title, sizeof y->title);
                yt_field(p, e, 3, y->chan, sizeof y->chan);
                yt_field(p, e, 4, y->views, sizeof y->views);
                yt_field(p, e, 5, y->date, sizeof y->date);
                yt_field(p, e, 6, y->qual, sizeof y->qual);
                y->watch = true;
            } else if (k == 'D' && y->desc_len + (e - p) + 2 < dcap) {
                memcpy(y->desc + y->desc_len, p + 2, e - p - 2);
                y->desc_len += e - p - 2;
                y->desc[y->desc_len++] = '\n';
                y->desc[y->desc_len] = 0;
            }
        }
        p = e + 1;
    }
    b->laid_w = 0;
    b->scroll = 0;
}

/* écrit un texte sur au plus maxl lignes de largeur maxw (« ... » si ça déborde) ; s peut être nul.
 * Renvoie le nombre de lignes utilisées. */
static int yt_wrap(surface_t *s, const font_t *f, int x, int y, int maxw, int lh, const char *t, uint32_t col, int maxl) {
    char line[260];
    int lines = 0;
    const char *p = t;
    while (*p && lines < maxl) {
        while (*p == ' ') p++;
        if (*p == '\n') { p++; lines++; continue; }
        int n = 0, last_sp = -1;
        const char *q = p, *cut = p;
        while (*q && *q != '\n' && n < (int)sizeof line - 8) {
            const char *c0 = q;
            utf8_next(&q);
            int k = q - c0;
            memcpy(line + n, c0, k); line[n + k] = 0;
            if (text_width(f, line) > maxw) break;
            n += k;
            if (*c0 == ' ') { last_sp = n - 1; cut = q; }
        }
        bool more = *q && *q != '\n';
        if (more && last_sp > 0 && lines < maxl - 1) { n = last_sp; q = cut; }
        if (more && lines == maxl - 1) {                   /* dernière ligne : on coupe avec « … » */
            while (n > 0) {
                line[n] = 0;
                char tmp[270]; snprintf(tmp, sizeof tmp, "%s...", line);   /* la police n'a pas le caractère « … » */
                if (text_width(f, tmp) <= maxw) { strcpy(line, tmp); n = strlen(line); break; }
                do n--; while (n > 0 && ((uint8_t)line[n] & 0xC0) == 0x80);
            }
        }
        line[n] = 0;
        if (s) draw_text(s, f, x, y + lines * lh, line, col);
        lines++;
        p = q;
        if (*p == '\n') p++;
    }
    return lines;
}

static uint32_t yt_avatar_color(const char *name) {
    static const uint32_t pal[] = { RGB(239, 108, 0), RGB(0, 137, 123), RGB(94, 53, 177), RGB(216, 27, 96),
                                    RGB(30, 136, 229), RGB(67, 160, 71), RGB(109, 76, 65), RGB(84, 110, 122) };
    uint32_t h = 0; for (const char *c = name; *c; c++) h = h * 31 + (uint8_t)*c;
    return pal[h % 8];
}

static void yt_avatar(surface_t *s, int cx, int cy, int r, const char *name) {
    fill_circle(s, cx, cy, r, yt_avatar_color(name));
    char ini[8] = "?"; const char *p = name;
    if (*p) { const char *q = p; utf8_next(&q); int k = q - p; memcpy(ini, p, k); ini[k] = 0; if (ini[0] >= 'a' && ini[0] <= 'z') ini[0] -= 32; }
    draw_text(s, font_bold, cx - text_width(font_bold, ini) / 2, cy - font_bold->height / 2, ini, RGB(255, 255, 255));
}

static void yt_hit(ytpage_t *y, int x, int yy, int w, int h, int kind, int arg) {
    if (y->nhits < 64) y->hits[y->nhits++] = (ythit_t){ { x, yy, w, h }, kind, arg };
}

/* petite pastille arrondie (catégories, qualités) ; renvoie sa largeur */
static int yt_chip(surface_t *s, int x, int y, const char *t, bool on) {
    int w = text_width(font_ui, t) + 24;
    if (s) {
        fill_round(s, x, y, w, 32, 8, on ? YT_TXT : YT_PUCE);
        draw_text(s, font_ui, x + 12, y + (32 - font_ui->height) / 2, t, on ? RGB(255, 255, 255) : YT_TXT);
    }
    return w;
}

/* carte « grille » : miniature 16:9, durée, avatar, titre sur 2 lignes, chaîne, vues ; renvoie la hauteur */
static int yt_card_grid(browser_t *b, surface_t *s, ytcard_t *c, int x, int y, int cw) {
    int th = cw * 9 / 16;
    if (s) {
        if (c->img >= 0) draw_img(s, &b->imgs[c->img], x, y, cw, th, false);
        else fill_round(s, x, y, cw, th, 10, YT_PUCE);
        if (c->dur[0]) {
            int dw = text_width(font_ui, c->dur) + 10;
            fill_round(s, x + cw - dw - 8, y + th - 26, dw, 20, 4, RGBA(0, 0, 0, 200));
            draw_text(s, font_ui, x + cw - dw - 3, y + th - 26 + (20 - font_ui->height) / 2, c->dur, RGB(255, 255, 255));
        }
        yt_avatar(s, x + 18, y + th + 12 + 18, 18, c->chan);
    }
    int tx = x + 48, tw = cw - 52, ty = y + th + 12;
    int nl = yt_wrap(s, font_bold, tx, ty, tw, 21, c->title, YT_TXT, 2);
    ty += nl * 21 + 4;
    if (s) {
        yt_wrap(s, font_ui, tx, ty, tw, 19, c->chan, YT_GRIS, 1);
        yt_wrap(s, font_ui, tx, ty + 19, tw, 19, c->views, YT_GRIS, 1);
    }
    return th + 12 + 2 * 21 + 4 + 38 + 8;
}

/* carte « liste » (suggestions) : petite miniature à gauche ; renvoie la hauteur */
static int yt_card_row(browser_t *b, surface_t *s, ytcard_t *c, int x, int y, int w) {
    int tw = 168, th = 94;
    if (s) {
        if (c->img >= 0) draw_img(s, &b->imgs[c->img], x, y, tw, th, false);
        else fill_round(s, x, y, tw, th, 8, YT_PUCE);
        if (c->dur[0]) {
            int dw = text_width(font_ui, c->dur) + 10;
            fill_round(s, x + tw - dw - 4, y + th - 24, dw, 20, 4, RGBA(0, 0, 0, 200));
            draw_text(s, font_ui, x + tw - dw + 1, y + th - 24 + (20 - font_ui->height) / 2, c->dur, RGB(255, 255, 255));
        }
    }
    int tx = x + tw + 10, ww = w - tw - 10;
    int nl = yt_wrap(s, font_bold, tx, y, ww, 20, c->title, YT_TXT, 2);
    if (s) {
        yt_wrap(s, font_ui, tx, y + nl * 20 + 4, ww, 18, c->chan, YT_GRIS, 1);
        yt_wrap(s, font_ui, tx, y + nl * 20 + 22, ww, 18, c->views, YT_GRIS, 1);
    }
    return th + 10;
}

/* met en page (s nul) ou dessine la vue YouTube dans la zone pr ; met à jour b->doc_h et les zones cliquables */
static void yt_render(browser_t *b, surface_t *s, rect_t pr) {
    ytpage_t *y = b->yt;
    y->nhits = 0;
    int w = pr.w;
    surface_t cs;                                       /* contenu, sous l'en-tête, décalé par le défilement */
    if (s) { cs = *s; set_clip(&cs, (rect_t){ pr.x, pr.y + YT_HDR, pr.w, pr.h - YT_HDR - 4 }); }
    surface_t *c = s ? &cs : 0;
    int ox = pr.x, oy = pr.y + YT_HDR - b->scroll;      /* origine du contenu à l'écran */
    int cy = 12;                                        /* position courante dans le contenu */

    if (!y->watch) {
        /* catégories */
        int x = 16;
        for (int i = 0; i < YT_NCATS; i++) {
            bool on = i == 0 ? !y->query[0] : !stricmp(y->query, yt_cats[i]);
            int cw = text_width(font_ui, yt_cats[i]) + 24;
            if (x + cw > w - 16) break;
            yt_chip(c, ox + x, oy + cy, yt_cats[i], on);
            yt_hit(y, x, cy, cw, 32, H_CHIP, i);
            x += cw + 10;
        }
        cy += 32 + 18;
        if (y->query[0] && stricmp(y->query, "tendances")) {
            bool cat = false;
            for (int i = 1; i < YT_NCATS; i++) if (!stricmp(y->query, yt_cats[i])) cat = true;
            if (!cat) {
                char t[160]; snprintf(t, sizeof t, "Résultats pour « %s »", y->query);
                if (c) draw_text(c, font_h2, ox + 16, oy + cy, t, YT_TXT);
                cy += font_h2->height + 14;
            }
        }
        /* grille */
        int cols = (w - 32 + 16) / (250 + 16);
        if (cols < 1) cols = 1;
        if (cols > 4) cols = 4;
        int cw = (w - 32 - (cols - 1) * 16) / cols;
        for (int i = 0; i < y->ncards; i += cols) {
            int rowh = 0;
            for (int k = 0; k < cols && i + k < y->ncards; k++) {
                int x0 = 16 + k * (cw + 16);
                int h = yt_card_grid(b, c, &y->cards[i + k], ox + x0, oy + cy, cw);
                yt_hit(y, x0, cy, cw, h, H_CARD, i + k);
                if (h > rowh) rowh = h;
            }
            cy += rowh + 8;
        }
        if (!y->ncards) { if (c) draw_text(c, font_ui, ox + 16, oy + cy, "Aucune vidéo trouvée.", YT_GRIS); cy += 30; }
    } else {
        bool wide = w >= 880;
        int side = wide ? 340 : 0;
        int mw = w - 32 - (wide ? side + 20 : 0);
        int ph = mw * 9 / 16 + 34;
        if (ph > 560) { ph = 560; mw = (ph - 34) * 16 / 9; }
        if (c) video_draw(b->vid, c, ox + 16, oy + cy, mw, ph);
        yt_hit(y, 16, cy, mw, ph, H_PLAYER, 0);
        int my = cy + ph + 14;
        my += yt_wrap(c, font_h2, ox + 16, oy + my, mw, font_h2->height + 4, y->title, YT_TXT, 2) * (font_h2->height + 4) + 10;
        /* chaîne + qualités */
        if (c) {
            yt_avatar(c, ox + 16 + 20, oy + my + 20, 20, y->chan);
            yt_wrap(c, font_bold, ox + 16 + 50, oy + my + 10, mw / 2, 20, y->chan, YT_TXT, 1);
        }
        int qx = 16 + mw;
        for (int i = 2; i >= 0; i--) {
            int qw = text_width(font_ui, yt_quals[i]) + 24;
            qx -= qw;
            yt_chip(c, ox + qx, oy + my + 4, yt_quals[i], !stricmp(y->qual, yt_quals[i]));
            yt_hit(y, qx, my + 4, qw, 32, H_QUAL, i);
            qx -= 8;
        }
        if (c) draw_text(c, font_ui, ox + qx - text_width(font_ui, "Qualité") - 4, oy + my + 4 + (32 - font_ui->height) / 2, "Qualité", YT_GRIS);
        my += 40 + 12;
        /* description */
        char head[100]; snprintf(head, sizeof head, "%s%s%s", y->views, y->views[0] && y->date[0] ? "  ·  " : "", y->date);
        int dl = yt_wrap(0, font_ui, 0, 0, mw - 24, 20, y->desc, YT_TXT, 14);
        int dh = 12 + 22 + dl * 20 + 12;
        if (c) {
            fill_round(c, ox + 16, oy + my, mw, dh, 12, YT_PUCE);
            draw_text(c, font_bold, ox + 28, oy + my + 12, head, YT_TXT);
            yt_wrap(c, font_ui, ox + 28, oy + my + 12 + 22, mw - 24, 20, y->desc, YT_TXT, 14);
        }
        my += dh + 20;
        /* suggestions */
        int sx = wide ? 16 + mw + 20 : 16, sy = wide ? cy : my, sw = wide ? side : w - 32;
        if (y->ncards) {
            if (!wide) { if (c) draw_text(c, font_h2, ox + sx, oy + sy, "À suivre", YT_TXT); sy += font_h2->height + 12; }
            for (int i = 0; i < y->ncards; i++) {
                int h = yt_card_row(b, c, &y->cards[i], ox + sx, oy + sy, sw);
                yt_hit(y, sx, sy, sw, h, H_CARD, i);
                sy += h;
            }
        }
        cy = my > sy ? my : sy;
    }
    b->doc_h = YT_HDR + cy + 20;

    /* en-tête fixe : logo, barre de recherche */
    if (s) {
        surface_t hs = *s; set_clip(&hs, (rect_t){ pr.x, pr.y, pr.w, YT_HDR });
        fill_round(&hs, pr.x, pr.y, pr.w, YT_HDR + 12, 12, RGB(255, 255, 255));
        fill_rect(&hs, pr.x, pr.y + YT_HDR - 1, pr.w, 1, RGBA(0, 0, 0, 25));
        int lx = pr.x + 18, ly = pr.y + 18;
        fill_round(&hs, lx, ly, 30, 21, 6, YT_ROUGE);
        for (int k = 0; k < 9; k++) fill_rect(&hs, lx + 12 + k, ly + 5 + k / 2, 1, 11 - (k / 2) * 2, RGB(255, 255, 255));
        draw_text(&hs, font_bold, lx + 36, ly + (21 - font_bold->height) / 2, "YouTube", YT_TXT);
        int sw2 = pr.w - 260; if (sw2 > 540) sw2 = 540; if (sw2 < 160) sw2 = 160;
        int sx = pr.x + (pr.w - sw2) / 2 + 40; if (sx < pr.x + 150) sx = pr.x + 150;
        int sy = pr.y + 11;
        fill_round(&hs, sx, sy, sw2, 36, 18, y->sfocus ? RGB(28, 98, 185) : RGB(204, 204, 204));
        fill_round(&hs, sx + 1, sy + 1, sw2 - 2, 34, 17, RGB(255, 255, 255));
        fill_round(&hs, sx + sw2 - 64, sy + 1, 63, 34, 17, RGB(248, 248, 248));
        fill_rect(&hs, sx + sw2 - 64, sy + 1, 1, 34, RGB(220, 220, 220));
        int mx = sx + sw2 - 36, my2 = sy + 16;              /* loupe */
        stroke_round(&hs, mx - 7, my2 - 7, 13, 13, 6, YT_TXT); stroke_round(&hs, mx - 6, my2 - 6, 11, 11, 5, YT_TXT);
        draw_line(&hs, mx + 4, my2 + 4, mx + 9, my2 + 9, YT_TXT); draw_line(&hs, mx + 5, my2 + 4, mx + 10, my2 + 9, YT_TXT);
        const char *q = y->sql || y->sfocus ? y->sq : "Rechercher";
        surface_t ts = hs; set_clip(&ts, (rect_t){ sx + 16, sy, sw2 - 90, 36 });
        int tw = text_width(font_ui, q), tx0 = sx + 18;
        if (tw > sw2 - 96) tx0 -= tw - (sw2 - 96);          /* texte long : on voit la fin */
        draw_text(&ts, font_ui, tx0, sy + (36 - font_ui->height) / 2, q, y->sql || y->sfocus ? YT_TXT : RGB(130, 130, 130));
        if (y->sfocus) fill_rect(&ts, tx0 + (y->sql ? tw : 0) + 1, sy + 9, 2, 18, RGB(28, 98, 185));
    }
    {   /* zones cliquables de l'en-tête : coordonnées négatives = fixes (non défilées) */
        int sw2 = w - 260; if (sw2 > 540) sw2 = 540; if (sw2 < 160) sw2 = 160;
        int sx = (w - sw2) / 2 + 40; if (sx < 150) sx = 150;
        yt_hit(y, 10, -YT_HDR, 130, YT_HDR, H_LOGO, 0);
        yt_hit(y, sx + sw2 - 64, -YT_HDR, 64, YT_HDR, H_GO, 0);
        yt_hit(y, sx, -YT_HDR, sw2 - 64, YT_HDR, H_SEARCH, 0);
    }
}

static void navigate(window_t *w, const char *input, bool push);

static void yt_search(window_t *w, browser_t *b) {
    ytpage_t *y = b->yt;
    if (!y->sql) return;
    char enc[400], u[512];
    url_encode(y->sq, enc, sizeof enc);
    snprintf(u, sizeof u, "https://www.youtube.com/results?search_query=%s", enc);
    y->sfocus = false;
    navigate(w, u, true);
}

/* touche tapée dans la barre de recherche YouTube ; vrai si traitée */
static bool yt_key(window_t *w, browser_t *b, int k) {
    ytpage_t *y = b->yt;
    if (!y->sfocus) {                               /* taper une lettre commence une recherche */
        if (k <= 32 || k >= 256) return false;
        y->sfocus = true; y->sql = 0; y->sq[0] = 0;
    }
    if (k == '\n') { yt_search(w, b); return true; }
    if (k == 27) { y->sfocus = false; return true; }
    if (k == '\b') {
        while (y->sql > 0 && ((uint8_t)y->sq[y->sql - 1] & 0xC0) == 0x80) y->sql--;
        if (y->sql) y->sql--;
        y->sq[y->sql] = 0;
        return true;
    }
    if (k >= 32 && k < 256 && y->sql < (int)sizeof y->sq - 3) {
        if (k < 0x80) y->sq[y->sql++] = k;
        else { y->sq[y->sql++] = 0xC0 | (k >> 6); y->sq[y->sql++] = 0x80 | (k & 0x3F); }
        y->sq[y->sql] = 0;
        return true;
    }
    return k >= 32 && k < 256;
}

/* clic dans la vue YouTube (x, y relatifs à la zone client) ; vrai si traité */
static bool yt_click(window_t *w, browser_t *b, rect_t pr, int x, int y) {
    ytpage_t *yp = b->yt;
    if (x < pr.x || x >= pr.x + pr.w || y < pr.y || y >= pr.y + pr.h) return false;
    int rx = x - pr.x;
    bool in_hdr = y < pr.y + YT_HDR;
    int ry = in_hdr ? y - pr.y - YT_HDR : y - pr.y - YT_HDR + b->scroll;
    yp->sfocus = false;
    for (int i = 0; i < yp->nhits; i++) {
        ythit_t *h = &yp->hits[i];
        if ((h->r.y < 0) != in_hdr) continue;
        if (rx < h->r.x || rx >= h->r.x + h->r.w || ry < h->r.y || ry >= h->r.y + h->r.h) continue;
        char u[512];
        switch (h->kind) {
        case H_PLAYER: video_click(b->vid, rx - h->r.x, ry - h->r.y, h->r.w, h->r.h); return true;
        case H_CARD: snprintf(u, sizeof u, "https://www.youtube.com/watch?v=%s", yp->cards[h->arg].id); navigate(w, u, true); return true;
        case H_LOGO: navigate(w, "https://www.youtube.com/", true); return true;
        case H_QUAL: snprintf(u, sizeof u, "https://www.youtube.com/watch?v=%s&q=%s", yp->vid, yt_quals[h->arg]); navigate(w, u, false); return true;
        case H_CHIP:
            if (!h->arg) navigate(w, "https://www.youtube.com/", true);
            else {
                char q[64]; url_encode(yt_cats[h->arg], q, sizeof q);
                snprintf(u, sizeof u, "https://www.youtube.com/results?search_query=%s", q);
                navigate(w, u, true);
            }
            return true;
        case H_SEARCH:
            yp->sfocus = true;
            strcpy(b->status, "Tapez votre recherche puis Entrée");
            return true;
        case H_GO:
            if (yp->sql) yt_search(w, b);
            else yp->sfocus = true;
            return true;
        }
    }
    return true;
}

/* Passerelle YouTube du PC (tools/passerelle-youtube.py, joignable en 10.0.2.2:8090) : yt-dlp y prépare les pages
 * et les vidéos. Le résultat est mémorisé 20 secondes pour ne pas la sonder à chaque page. */
#define GW_HOST "10.0.2.2"
#define GW_PORT 8090
static bool gateway_ok(void) {
    static bool known, ok;
    static uint32_t when;
    if (known && ticks - when < 100 * 20) return ok;
    http_resp_t r;
    bool got = http_get(GW_HOST, GW_PORT, "/ping", false, &r);
    ok = got && r.status == 200 && r.len >= 4 && !memcmp(r.body, "BTOS", 4);
    if (got) kfree(r.body);
    known = true; when = ticks;
    return ok;
}

static void navigate(window_t *w, const char *input, bool push);

/* feuilles de style de la page : balises <style> et fichiers <link rel="stylesheet"> (48 au plus, 6 Mo en
 * tout, et pas plus de 40 s de chargement : au-delà on affiche avec ce qu'on a) */
static bool css_tag_ok(const char *tag, int tlen) {
    char m[80];
    if (attr(tag, tlen, "media", m, sizeof m) && !strstr(m, "screen") && !strstr(m, "all") && strstr(m, "print")) return false;
    return true;
}

static void load_styles(window_t *w, browser_t *b) {
    if (!b->html || b->yt) return;
    css_sheet_t *sh = css_new();
    char page[512]; strncpy(page, b->url, sizeof page);
    int files = 0, total = 0;
    uint32_t depart = ticks;
    char *html = kmalloc(b->html_len + 1);                     /* copie : la page peut changer pendant un chargement */
    memcpy(html, b->html, b->html_len + 1);
    const char *h = html, *end = html + b->html_len;
    for (const char *p = h; p < end; p++) {
        if (*p != '<') continue;
        if (end - p > 4 && !strncmp(p, "<!--", 4)) { p += 4; while (p + 3 <= end && strncmp(p, "-->", 3)) p++; continue; }
        /* les styles d'un <template> sont réservés à un composant isolé : les appliquer à toute la page la casse */
        if (end - p > 10 && !strnicmp(p, "<template", 9) && !is_alnum(p[9])) {
            const char *q = p + 9; while (q < end && *q != '>') q++;
            const char *q2 = skip_elem(q < end ? q + 1 : end, end, "template");
            p = q2 ? q2 - 1 : end - 1;
            continue;
        }
        if (end - p > 8 && !strnicmp(p, "<script", 7) && !is_alnum(p[7])) { p += 7; while (p + 9 <= end && strnicmp(p, "</script", 8)) p++; continue; }
        if (end - p > 7 && !strnicmp(p, "<style", 6) && !is_alnum(p[6])) {
            const char *t = p + 6, *q = t; while (q < end && *q != '>') q++;
            bool ok = css_tag_ok(t, (int)(q - t));
            const char *body = q < end ? q + 1 : end, *e = body;
            while (e + 7 <= end && strnicmp(e, "</style", 7)) e++;
            if (e + 7 > end) e = end;
            if (ok) css_parse(sh, body, (int)(e - body));
            p = e;
            continue;
        }
        if (end - p > 6 && !strnicmp(p, "<link", 5) && !is_alnum(p[5])) {
            const char *t = p + 5, *q = t; while (q < end && *q != '>') q++;
            int tl = (int)(q - t);
            char rel[64] = "", href[480] = "", u[512], host[256], path[400]; int port; bool https;
            attr(t, tl, "rel", rel, sizeof rel);
            for (char *c = rel; *c; c++) if (*c >= 'A' && *c <= 'Z') *c += 32;
            if (!strstr(rel, "stylesheet") || strstr(rel, "alternate") || !css_tag_ok(t, tl)) continue;
            if (!attr(t, tl, "href", href, sizeof href) || files >= 48 || total > (6 << 20) || ticks - depart > 4000 || b->pending[0]) continue;
            if (!url_resolve(page, href, u, sizeof u) || !url_split(u, host, &port, path, &https)) continue;
            files++;
            snprintf(b->status, sizeof b->status, "Chargement de la mise en page (%d)...", files);
            wm_dirty(); wm_pump();
            if (!wm_alive(w)) { kfree(html); css_free(sh); return; }
            for (int saut = 0; saut < 3; saut++) {             /* une feuille peut être redirigée */
                http_resp_t r;
                bool got = http_get(host, port, path, https, &r);
                if (!wm_alive(w)) { if (got) kfree(r.body); kfree(html); css_free(sh); return; }
                if (got && r.status == 200 && r.len > 0) { css_parse(sh, (char *)r.body, r.len); total += r.len; }
                char suite[512];
                bool redirige = got && r.status >= 300 && r.status < 400 && r.location[0]
                                && url_resolve(u, r.location, suite, sizeof suite);
                if (got) kfree(r.body);
                if (!redirige) break;
                strncpy(u, suite, sizeof u);
                if (!url_split(u, host, &port, path, &https)) break;
            }
        }
    }
    kfree(html);
    if (strcmp(page, b->url)) { css_free(sh); return; }        /* une autre page a été ouverte entre-temps */
    css_free(b->css);
    b->css = sh; b->css_files = files;
    b->laid_w = 0;
    wm_dirty();
}

static void load(window_t *w, const char *url_in) {
    browser_t *b = w->data;
    char url[512]; strncpy(url, url_in, sizeof url);
    strncpy(b->url, url, sizeof b->url);
    strncpy(b->addr, url, sizeof b->addr); b->addr_len = strlen(b->addr);
    if (starts(url, "btos:")) {
        if (!stricmp(url, HOME) || !stricmp(url, "btos:distant")) {
            if (stricmp(url, HOME)) app_remote(0);
            set_html(b, home_html, strlen(home_html));
            b->accueil = true; b->acc_n = 0; b->acc_q[0] = 0; b->acc_survol = -1;
            b->scroll = 0;
        }
        else error_page(b, "Page inconnue", "Cette page interne de BTOS n'existe pas.", 0);
        strcpy(b->status, "Page interne");
        return;
    }
    if (!net.configured) {
        error_page(b, "Pas de connexion", "Aucune connexion réseau n'est active. Vérifiez que la machine a une carte réseau "
                   "compatible (Realtek RTL8139) et un accès DHCP.", 0);
        strcpy(b->status, "Hors ligne");
        return;
    }
    b->loading = true;
    bool via_gw = false, yt_no_gw = false;
    for (int hop = 0; hop < 6; hop++) {
        char host[256], path[400]; int port; bool https;
        if (!url_split(url, host, &port, path, &https)) { error_page(b, "Adresse invalide", url, 0); break; }
        snprintf(b->status, sizeof b->status, https ? "Connexion chiffrée à %s..." : "Connexion à %s...", host);
        wm_dirty(); wm_pump();
        via_gw = false;
        if (is_youtube(host)) {
            if (gateway_ok()) {                     /* vrai YouTube (vidéo comprise) via yt-dlp sur le PC */
                if (!stricmp(host, "youtu.be") && path[1]) { char id[64]; strncpy(id, path + 1, sizeof id); id[11] = 0; snprintf(path, sizeof path, "/watch?v=%s", id); }
                strcpy(host, GW_HOST); port = GW_PORT; https = false; via_gw = true;
                { char ap[400]; snprintf(ap, sizeof ap, "/api%s", path[0] == '/' ? path : "/"); strcpy(path, ap); }
                snprintf(b->status, sizeof b->status, "YouTube : le PC prépare la page (yt-dlp)...");
                wm_dirty(); wm_pump();
                if (!wm_alive(w)) return;
            } else yt_no_gw = true;
        }
        uint32_t t0 = ticks;
        http_resp_t r;
        b->secure = false;              /* pas de cadenas avant d'avoir vérifié */
        if (is_youtube(host)) {                     /* refus des cookies facultatifs (bannière de consentement) */
            http_cookie = "SOCS=CAI; CONSENT=PENDING+987";
            http_ua = "Mozilla/5.0 (X11; Linux x86_64) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/131.0.0.0 Safari/537.36 BTOS/0.5";
        }
        if (via_gw) http_wait_ms = 90000;          /* yt-dlp peut mettre plusieurs secondes à répondre */
        bool ok = http_get(host, port, path, https, &r);
        http_cookie = http_ua = 0; http_wait_ms = 0;
        if (!wm_alive(w)) { if (ok) kfree(r.body); return; }
        if (!ok) { error_page(b, "Impossible d'afficher la page", r.error, https ? url : 0); strcpy(b->status, "Erreur"); break; }
        b->secure = https;
        if (r.status >= 300 && r.status < 400 && r.location[0]) {
            char next[512];
            kfree(r.body);
            if (!url_resolve(url, r.location, next, sizeof next)) break;
            strncpy(url, next, sizeof url);
            strncpy(b->url, url, sizeof b->url);
            continue;
        }
        uint32_t ms = (ticks - t0) * 10;
        if (via_gw && r.status == 200 && r.len >= 6 && !memcmp(r.body, "BTYT1\n", 6)) {   /* vue YouTube */
            set_html(b, "", 0);
            yt_parse(b, (char *)r.body, r.len);
            kfree(r.body);
            snprintf(b->status, sizeof b->status, "YouTube via la passerelle du PC (yt-dlp) - %u ms", ms);
            strncpy(b->addr, url, sizeof b->addr); b->addr_len = strlen(b->addr);
            via_gw = false; yt_no_gw = false;
            break;
        }
        if (starts(r.ctype, "text/plain")) {
            char *h = kmalloc(r.len + 32);
            int n = snprintf(h, 32, "<pre>");
            memcpy(h + n, r.body, r.len); n += r.len; memcpy(h + n, "</pre>", 6); n += 6;
            set_html(b, h, n); kfree(h);
        } else if (r.ctype[0] && !starts(r.ctype, "text/html") && !starts(r.ctype, "application/xhtml")) {
            char m[300]; snprintf(m, sizeof m, "Ce fichier (%s, %d Ko) ne peut pas encore être affiché.", r.ctype, r.len / 1024);
            error_page(b, "Type de fichier non pris en charge", m, 0);
        } else if (r.status >= 400) {
            set_html(b, (char *)r.body, r.len);
        } else {
            /* redirection <meta refresh> (souvent dans <noscript>) */
            char mr[512], next[512];
            if (hop < 5 && r.len < 300000 && meta_refresh((char *)r.body, r.len, mr, sizeof mr)
                && url_resolve(url, mr, next, sizeof next) && strcmp(next, url)) {
                kfree(r.body);
                strncpy(url, next, sizeof url);
                strncpy(b->url, url, sizeof b->url);
                continue;
            }
            int text, scripts;
            page_stats((char *)r.body, r.len, &text, &scripts);
            /* exécution du JavaScript de la page */
            b->js_status[0] = 0;
            int jl = 0;
            char *jh = 0;
            if (strstr((char *)r.body, "ytInitialData")) {
                char yerr[200] = "";
                jh = youtube_page(w, b, (char *)r.body, r.len, &jl, yerr, sizeof yerr);
                if (!wm_alive(w)) { if (jh) kfree(jh); kfree(r.body); return; }
                if (!jh) snprintf(b->js_status, sizeof b->js_status, "YouTube : %s", yerr);
                else { set_html(b, jh, jl); kfree(jh); kfree(r.body);
                       snprintf(b->status, sizeof b->status, "%s", b->js_status);
                       strncpy(b->addr, url, sizeof b->addr); b->addr_len = strlen(b->addr);
                       break; }
            }
            if (!jh && scripts && !b->js_status[0]) jh = run_page_scripts(w, b, (char *)r.body, r.len, &jl);
            if (!wm_alive(w)) { if (jh) kfree(jh); kfree(r.body); return; }
            const char *ph = jh ? jh : (char *)r.body; int plen = jh ? jl : r.len;
            int text2, scripts2;
            page_stats(ph, plen, &text2, &scripts2);
            b->montrer_noscript = text2 < 200;
            if (scripts >= 3 && text2 < 80) {
                int nl; char *h = js_banner(host, ph, plen, &nl);
                set_html(b, h, nl); kfree(h);
            } else set_html(b, ph, plen);
            if (jh) kfree(jh);
        }
        kfree(r.body);
        if (https) snprintf(b->status, sizeof b->status, "Terminé (%d) - %d,%d Ko en %u ms - %s - %s",
                            r.status, r.len / 1024, (r.len % 1024) * 10 / 1024, ms, tls_info.cipher,
                            tls_info.cert_checked ? "certificat vérifié" : "certificat non vérifié");
        else snprintf(b->status, sizeof b->status, "Terminé (%d) - %d,%d Ko en %u ms - connexion non chiffrée", r.status, r.len / 1024, (r.len % 1024) * 10 / 1024, ms);
        if (b->js_status[0]) snprintf(b->status, sizeof b->status, "%s", b->js_status);
        if (via_gw) snprintf(b->status, sizeof b->status, "YouTube via la passerelle du PC (yt-dlp) - %d Ko en %u ms", r.len / 1024, ms);
        strncpy(b->addr, url, sizeof b->addr); b->addr_len = strlen(b->addr);
        if (!b->yt && b->html_len) {                     /* mise en page du site (CSS) */
            char keep[160]; strncpy(keep, b->status, sizeof keep);
            load_styles(w, b);
            if (!wm_alive(w)) return;
            strncpy(b->status, keep, sizeof b->status);
        }
        break;
    }
    if (yt_no_gw && !via_gw)
        snprintf(b->status, sizeof b->status, "Pour regarder les vidéos : lancez tools/passerelle-youtube.sh sur le PC");
    b->loading = false;
}

static void load_images(window_t *w) {
    browser_t *b = w->data;
    int gen = b->gen;
    layout(b, wm_client(w).w);            /* la mise en page repère les balises <img> */
    b->img_loading = true;
    int done = 0, good = 0;
    for (int i = 0; i < b->nimgs && b->gen == gen && !b->pending[0]; i++) {
        img_t *im = &b->imgs[i];
        if (im->state != IMG_WAIT) continue;
        char host[256], path[400]; int port; bool https;
        if (!url_split(im->url, host, &port, path, &https)) { im->state = IMG_FAIL; continue; }
        snprintf(b->status, sizeof b->status, "Chargement des images (%d/%d)...", done + 1, b->nimgs);
        wm_dirty(); wm_pump();
        if (!wm_alive(w)) return;
        http_resp_t r;
        bool ok = http_get(host, port, path, https, &r);
        if (!wm_alive(w)) { if (ok) kfree(r.body); return; }
        im->state = IMG_FAIL;
        if (ok && r.status == 200 && r.len > 8) {
            int iw = 0, ih = 0;
            uint32_t *px = 0;
            if (r.body[0] == 0xFF && r.body[1] == 0xD8) px = jpeg_decode(r.body, r.len, &iw, &ih);
            else if (r.body[0] == 0x89 && r.body[1] == 'P' && r.body[2] == 'N' && r.body[3] == 'G') px = png_decode(r.body, r.len, &iw, &ih);
            if (px) { im->px = px; im->nw = iw; im->nh = ih; im->state = IMG_OK; good++; }
        }
        if (ok) kfree(r.body);
        done++;
        b->laid_w = 0;                    /* refait la mise en page avec la vraie taille */
        wm_dirty();
    }
    b->img_loading = false;
    if (b->gen == gen && done) {
        if (good == done) snprintf(b->status, sizeof b->status, "Terminé - %d image%s chargée%s", good, good > 1 ? "s" : "", good > 1 ? "s" : "");
        else snprintf(b->status, sizeof b->status, "Terminé - %d image%s sur %d (les autres sont indisponibles ou dans un format pas encore pris en charge)", good, good > 1 ? "s" : "", done);
    }
    if (b->pending[0]) {
        char u[512]; strncpy(u, b->pending, sizeof u);
        b->pending[0] = 0;
        navigate(w, u, b->pending_push);
    }
}

static void navigate(window_t *w, const char *input, bool push);

/* les résultats de DuckDuckGo passent par « duckduckgo.com/l/?uddg=adresse », une page vide qui redirige en
 * JavaScript : on lit l'adresse visée et on y va directement */
static void sans_detour(char *url, int max) {
    const char *p = url;
    if (starts(p, "https://")) p += 8; else if (starts(p, "http://")) p += 7; else return;
    if (starts(p, "html.")) p += 5; else if (starts(p, "lite.")) p += 5;
    if (!starts(p, "duckduckgo.com/l/?")) return;
    const char *q = strstr(p, "uddg=");
    if (!q) return;
    char but[512]; int n = 0;
    for (q += 5; *q && *q != '&' && n < (int)sizeof but - 1; q++) {
        int c = (uint8_t)*q, h = 0, i = 1;
        if (c == '%') {
            for (; i <= 2; i++) {
                char x = q[i];
                int v = x >= '0' && x <= '9' ? x - '0' : x >= 'a' && x <= 'f' ? x - 'a' + 10 : x >= 'A' && x <= 'F' ? x - 'A' + 10 : -1;
                if (v < 0) break;
                h = h * 16 + v;
            }
            if (i == 3 && h > ' ' && h != 127) { c = h; q += 2; }     /* ni espace ni caractère de contrôle */
        }
        but[n++] = c;
    }
    but[n] = 0;
    if (starts(but, "https://") || starts(but, "http://")) { strncpy(url, but, max - 1); url[max - 1] = 0; }
}

static void navigate(window_t *w, const char *input, bool push) {
    browser_t *b = w->data;
    if (b->loading || b->img_loading) {   /* demandé pendant un chargement : on finit le fichier en cours puis on y va */
        strncpy(b->pending, input, sizeof b->pending);
        b->pending_push = push;
        return;
    }
    char url[512];
    while (*input == ' ') input++;
    if (!*input) return;
    bool has_space = false, has_dot = false;
    for (const char *c = input; *c; c++) { if (*c == ' ') has_space = true; if (*c == '.') has_dot = true; }
    char cur_host[256] = ""; int cur_port; char cur_path[400]; bool cur_https;
    url_split(b->url, cur_host, &cur_port, cur_path, &cur_https);
    bool yt_prefix = !strnicmp(input, "yt ", 3) || !strnicmp(input, "youtube ", 8);
    if (starts(input, "http://") || starts(input, "https://") || starts(input, "btos:")) strncpy(url, input, sizeof url);
    else if (yt_prefix || ((has_space || !has_dot) && is_youtube(cur_host) && stricmp(input, "youtube"))) {   /* recherche YouTube */
        const char *q = input;
        if (yt_prefix) { while (*q && *q != ' ') q++; while (*q == ' ') q++; }
        char enc[400]; url_encode(q, enc, sizeof enc);
        snprintf(url, sizeof url, "https://www.youtube.com/results?search_query=%s", enc);
    }
    else if (!stricmp(input, "youtube")) strcpy(url, "https://www.youtube.com/");
    else if (has_space || !has_dot) {                       /* recherche */
        char enc[400]; url_encode(input, enc, sizeof enc);
        snprintf(url, sizeof url, "https://lite.duckduckgo.com/lite/?q=%s", enc);
    } else snprintf(url, sizeof url, "https://%s", input);
    /* les résultats de Google exigent un JavaScript complet : on fait la même recherche sur DuckDuckGo Lite */
    if (starts(url, "https://www.google.") && strstr(url, "/search?")) {
        const char *q = strstr(url, "?q=");
        if (!q) q = strstr(url, "&q=");
        if (q) {
            char mots[400]; int n = 0;
            for (q += 3; *q && *q != '&' && n < (int)sizeof mots - 1; q++) mots[n++] = *q;
            mots[n] = 0;
            if (n) snprintf(url, sizeof url, "https://lite.duckduckgo.com/lite/?q=%s", mots);
        }
    }
    sans_detour(url, sizeof url);
    if (push) {
        if (b->pos < b->nhist - 1) b->nhist = b->pos + 1;
        if (b->nhist == 32) { memmove(b->hist[0], b->hist[1], 31 * 512); b->nhist--; }
        strncpy(b->hist[b->nhist], url, 512);
        b->pos = b->nhist++;
    }
    b->addr_focus = false;
    b->champ_actif = -1;
    b->gen++;
    b->pending[0] = 0;
    int place = b->pos;                   /* la case d'historique de cette page */
    load(w, url);
    if (wm_alive(w)) snprintf(w->title, sizeof w->title, "%s - BTNav", b->title[0] ? b->title : b->url);
    if (wm_alive(w)) { wm_dirty(); load_images(w); }
    if (wm_alive(w) && push && place >= 0 && place == b->pos) strncpy(b->hist[place], b->url, 512);
    wm_dirty();
}

/* ================================================================ interface */
#define TB_H 48
static rect_t btn_back(void) { return (rect_t){ 8, 8, 32, 32 }; }
static rect_t btn_fwd(void)  { return (rect_t){ 44, 8, 32, 32 }; }
static rect_t btn_reload(void) { return (rect_t){ 80, 8, 32, 32 }; }
static rect_t btn_home(void) { return (rect_t){ 116, 8, 32, 32 }; }
static rect_t addr_rect(rect_t c) { return (rect_t){ 156, 8, c.w - 164, 32 }; }
static rect_t page_rect(rect_t c) { return (rect_t){ 0, TB_H + 6, c.w, c.h - TB_H - 6 - 26 }; }
static bool in_r(rect_t r, int x, int y) { return x >= r.x && y >= r.y && x < r.x + r.w && y < r.y + r.h; }

static void chevron(surface_t *s, int cx, int cy, int dir, uint32_t c) {
    for (int t = 0; t < 2; t++) {
        draw_line(s, cx + dir * 3 + t, cy - 5, cx - dir * 3 + t, cy, c);
        draw_line(s, cx - dir * 3 + t, cy, cx + dir * 3 + t, cy + 5, c);
    }
}

static void tool_btn(surface_t *s, rect_t c, rect_t r, bool enabled) {
    fill_circle(s, c.x + r.x + r.w / 2, c.y + r.y + r.h / 2, 15, enabled ? RGBA(255, 255, 255, 170) : RGBA(255, 255, 255, 70));
}

/* dessine une image mise à l'échelle (plus proche voisin), coins arrondis */
static void draw_img(surface_t *s, img_t *im, int x, int y, int w, int h, bool hover) {
    if (im->state != IMG_OK) {
        fill_round(s, x, y, w, h, 8, RGBA(20, 24, 40, im->state == IMG_WAIT ? 25 : 15));
        return;
    }
    rect_t k = s->clip;
    int r = w > 60 && h > 60 ? 10 : 0;
    for (int j = 0; j < h; j++) {
        int ty = y + j;
        if (ty < k.y || ty >= k.y + k.h) continue;
        const uint32_t *srow = im->px + (j * im->nh / h) * im->nw;
        int inset = 0;
        if (r) {
            int yy = j < r ? r - j : (j >= h - r ? j - (h - r) + 1 : 0);
            if (yy) { int q = 0; while ((q + 1) * (q + 1) <= r * r - yy * yy) q++; inset = r - q; }
        }
        for (int i = inset; i < w - inset; i++) {
            int tx = x + i;
            if (tx < k.x || tx >= k.x + k.w) continue;
            uint32_t c = srow[i * im->nw / w], a = c >> 24;      /* PNG : transparence */
            if (!a) continue;
            uint32_t *dst = &s->px[ty * s->w + tx];
            uint32_t v = a == 255 ? c : blend(*dst, c, a);
            *dst = hover ? blend(v, RGB(255, 255, 255), 30) : v;
        }
    }
}

/* ================================================================ page d'accueil BTNav
 * Dessinée directement (logo, date, recherche, raccourcis, dernières pages), pas en HTML. */
static const struct { const char *nom, *url, *lettre; uint32_t fond, encre; } raccourcis[8] = {
    { "Wikipédia",  "https://fr.wikipedia.org",             "W", RGB(232, 232, 238), RGB(34, 34, 34) },
    { "YouTube",    "https://www.youtube.com/",             "Y", RGB(253, 228, 225), RGB(176, 38, 26) },
    { "GitHub",     "https://github.com",                   "G", RGB(36, 41, 47),    RGB(255, 255, 255) },
    { "DuckDuckGo", "https://lite.duckduckgo.com/lite/",    "D", RGB(252, 232, 216), RGB(168, 73, 15) },
    { "Actualités", "https://www.lemonde.fr",               "A", RGB(225, 240, 228), RGB(31, 107, 52) },
    { "Debian",     "https://www.debian.org",               "D", RGB(227, 236, 251), RGB(29, 78, 158) },
    { "FrogFind",   "http://frogfind.com",                  "F", RGB(239, 230, 248), RGB(94, 45, 143) },
    { "CERN 1991",  "http://info.cern.ch/hypertext/WWW/TheProject.html", "C", RGB(247, 240, 214), RGB(122, 90, 0) },
};
#define NRECENTS 3
static struct { char url[512], titre[96]; } recents[NRECENTS];      /* gardées en mémoire jusqu'à l'extinction */
static int nrecents;

static void noter_recent(const char *url, const char *titre) {
    int i = 0;
    while (i < nrecents && strcmp(recents[i].url, url)) i++;
    if (i == nrecents) { if (nrecents < NRECENTS) nrecents++; else i = NRECENTS - 1; }
    for (; i > 0; i--) recents[i] = recents[i - 1];
    strncpy(recents[0].url, url, sizeof recents[0].url - 1);
    strncpy(recents[0].titre, titre, sizeof recents[0].titre - 1);
}

/* zones de la page d'accueil, comptées depuis le haut de la page (avant défilement) */
enum { Z_RIEN = -1, Z_CASE = 0, Z_CHERCHER = 1, Z_TUILE = 10, Z_RECENT = 20 };
static int acc_largeur(int w, int max) { return w - 40 < max ? w - 40 : max; }
static rect_t acc_case(int w)     { int l = acc_largeur(w, 500); return (rect_t){ (w - l) / 2, 94, l, 42 }; }
static rect_t acc_chercher(int w) { rect_t c = acc_case(w); return (rect_t){ c.x + c.w - 106, c.y + 5, 100, 32 }; }
static rect_t acc_tuile(int w, int i) {
    int l = acc_largeur(w, 540), t = (l - 36) / 4;
    return (rect_t){ (w - l) / 2 + (i % 4) * (t + 12), 148 + (i / 4) * 80, t, 72 };
}
static rect_t acc_recent(int w, int i) { int l = acc_largeur(w, 540); return (rect_t){ (w - l) / 2, 330 + i * 30, l, 30 }; }

static int acc_zone(int w, int x, int y) {
    if (in_r(acc_chercher(w), x, y)) return Z_CHERCHER;
    if (in_r(acc_case(w), x, y)) return Z_CASE;
    for (int i = 0; i < 8; i++) if (in_r(acc_tuile(w, i), x, y)) return Z_TUILE + i;
    for (int i = 0; i < nrecents; i++) if (in_r(acc_recent(w, i), x, y)) return Z_RECENT + i;
    return Z_RIEN;
}
static const char *acc_url(int z) {
    if (z >= Z_TUILE && z < Z_TUILE + 8) return raccourcis[z - Z_TUILE].url;
    if (z >= Z_RECENT && z < Z_RECENT + nrecents) return recents[z - Z_RECENT].url;
    return 0;
}

/* texte coupé (avec « ... ») pour tenir dans la largeur voulue */
static void texte_borne(surface_t *s, const font_t *f, int x, int y, int max, const char *t, uint32_t c) {
    char m[200];
    strncpy(m, t, sizeof m - 4); m[sizeof m - 4] = 0;
    if (text_width(f, m) > max) {
        int n = strlen(m);
        do {
            do n--; while (n > 0 && ((uint8_t)m[n] & 0xC0) == 0x80);
            strcpy(m + n, "...");
        } while (n > 0 && text_width(f, m) > max);
    }
    draw_text(s, f, x, y, m, c);
}

static void acc_dessiner(browser_t *b, surface_t *s, rect_t pr) {
    int w = pr.w, x0 = pr.x, y0 = pr.y - b->scroll;

    /* le logo seul, posé directement sur la page */
    int gx = x0 + (w - BTNAV_LOGO_W) / 2;
    for (int j = 0; j < BTNAV_LOGO_H; j++)
        for (int i = 0; i < BTNAV_LOGO_W; i++) {
            uint32_t px = btnav_logo[j * BTNAV_LOGO_W + i];
            if (px >> 24) fill_rect(s, gx + i, y0 + 4 + j, 1, 1, px);
        }
    char quand[64];
    wm_date_longue(quand, sizeof quand);
    draw_text_center(s, font_ui, (rect_t){ x0, y0 + 68, w, 20 }, quand, RGBA(20, 24, 40, 150));

    /* barre de recherche */
    rect_t c = acc_case(w); c.x += x0; c.y += y0;
    bool actif = !b->addr_focus;
    fill_round(s, c.x, c.y, c.w, c.h, 21, RGB(255, 255, 255));
    stroke_round(s, c.x, c.y, c.w, c.h, 21, actif && b->acc_n ? ACC : RGBA(20, 24, 40, 60));
    uint32_t gris = RGBA(20, 24, 40, 140);
    stroke_round(s, c.x + 18, c.y + 13, 12, 12, 6, gris);                  /* loupe */
    for (int k = 0; k < 6; k++) fill_rect(s, c.x + 28 + k, c.y + 23 + k, 2, 2, gris);
    int ty = c.y + (c.h - font_ui->height) / 2, tx = c.x + 44, place = c.w - 44 - 118;
    if (b->acc_n) {
        const char *aff = b->acc_q;
        while (*aff && text_width(font_ui, aff) > place) { aff++; while (((uint8_t)*aff & 0xC0) == 0x80) aff++; }
        draw_text(s, font_ui, tx, ty, aff, INK);
        if (actif) fill_rect(s, tx + text_width(font_ui, aff) + 1, c.y + 12, 2, 18, ACC);
    } else {
        draw_text(s, font_ui, tx, ty, "Rechercher sur le web", RGBA(20, 24, 40, 110));
    }
    rect_t k = acc_chercher(w); k.x += x0; k.y += y0;
    fill_round(s, k.x, k.y, k.w, k.h, 16, b->acc_survol == Z_CHERCHER ? RGB(62, 80, 172) : RGB(43, 58, 140));
    draw_text_center(s, font_ui, k, "Chercher", RGB(255, 255, 255));

    /* raccourcis */
    for (int i = 0; i < 8; i++) {
        rect_t t = acc_tuile(w, i); t.x += x0; t.y += y0;
        bool sur = b->acc_survol == Z_TUILE + i;
        fill_round(s, t.x, t.y, t.w, t.h, 12, RGB(255, 255, 255));
        if (sur) stroke_round(s, t.x, t.y, t.w, t.h, 12, ACC);
        fill_circle(s, t.x + t.w / 2, t.y + 26, 19, raccourcis[i].fond);
        draw_text_center(s, font_h2, (rect_t){ t.x, t.y + 7, t.w + 1, 38 }, raccourcis[i].lettre, raccourcis[i].encre);
        draw_text_center(s, font_ui, (rect_t){ t.x, t.y + 48, t.w, 20 }, raccourcis[i].nom, INK);
    }

    /* dernières pages ouvertes */
    if (nrecents) {
        rect_t p = acc_recent(w, 0); p.x += x0; p.y += y0;
        draw_text(s, font_ui, p.x, p.y - 22, "Récemment visités", RGBA(20, 24, 40, 150));
        fill_round(s, p.x, p.y, p.w, nrecents * 30, 12, RGB(255, 255, 255));
        for (int i = 0; i < nrecents; i++) {
            rect_t r = acc_recent(w, i); r.x += x0; r.y += y0;
            if (i) fill_rect(s, r.x + 14, r.y, r.w - 28, 1, RGBA(20, 24, 40, 28));
            char hote[256] = ""; int port; char chemin[400]; bool https;
            url_split(recents[i].url, hote, &port, chemin, &https);
            int lh = text_width(font_ui, hote); if (lh > r.w / 3) lh = r.w / 3;
            int ry = r.y + (r.h - font_ui->height) / 2;
            texte_borne(s, font_ui, r.x + 14, ry, r.w - lh - 48, recents[i].titre, b->acc_survol == Z_RECENT + i ? ACC : INK);
            texte_borne(s, font_ui, r.x + r.w - 14 - lh, ry, lh, hote, RGBA(20, 24, 40, 120));
        }
    }
    b->doc_h = nrecents ? 330 + nrecents * 30 + 8 : 308;
}

/* touche tapée sur la page d'accueil ; vrai si traitée */
static bool acc_touche(window_t *w, browser_t *b, int k) {
    if (k == '\n') {
        if (b->acc_n) { char q[256]; strncpy(q, b->acc_q, sizeof q); navigate(w, q, true); }
        return true;
    }
    if (k == 27) { b->acc_n = 0; b->acc_q[0] = 0; return true; }
    if (k == '\b') {
        if (!b->acc_n) return false;
        while (b->acc_n > 0 && ((uint8_t)b->acc_q[b->acc_n - 1] & 0xC0) == 0x80) b->acc_n--;
        if (b->acc_n) b->acc_n--;
        b->acc_q[b->acc_n] = 0;
        return true;
    }
    if (k >= 32 && k < 256) {
        if (b->acc_n < (int)sizeof b->acc_q - 3) {
            if (k < 0x80) b->acc_q[b->acc_n++] = k;
            else { b->acc_q[b->acc_n++] = 0xC0 | (k >> 6); b->acc_q[b->acc_n++] = 0x80 | (k & 0x3F); }
            b->acc_q[b->acc_n] = 0;
        }
        return true;
    }
    return false;
}

static void browser_paint(window_t *w, surface_t *s, rect_t c) {
    browser_t *b = w->data;
    /* barre d'outils en verre */
    fill_round(s, c.x, c.y, c.w, TB_H, 12, RGBA(255, 255, 255, 110));
    uint32_t ic = INK, dim = RGBA(20, 24, 40, 80);
    rect_t r;
    r = btn_back(); tool_btn(s, c, r, b->pos > 0); chevron(s, c.x + r.x + 16, c.y + r.y + 16, 1, b->pos > 0 ? ic : dim);
    r = btn_fwd(); tool_btn(s, c, r, b->pos < b->nhist - 1); chevron(s, c.x + r.x + 15, c.y + r.y + 16, -1, b->pos < b->nhist - 1 ? ic : dim);
    r = btn_reload(); tool_btn(s, c, r, true);
    {   int cx = c.x + r.x + 16, cy = c.y + r.y + 16;
        for (int dy = -8; dy <= 8; dy++)                      /* cercle ouvert en haut à droite */
            for (int dx = -8; dx <= 8; dx++) {
                int d = dx * dx + dy * dy;
                if (d >= 30 && d <= 55 && !(dx > 1 && dy < 0)) fill_rect(s, cx + dx, cy + dy, 1, 1, ic);
            }
        for (int k = 0; k < 5; k++) fill_rect(s, cx + 1 + k, cy - 10 + k, 1, 9 - 2 * k, ic); }  /* pointe de la flèche */
    r = btn_home(); tool_btn(s, c, r, true);
    {   int cx = c.x + r.x + 16, cy = c.y + r.y + 17;
        for (int k = 0; k < 6; k++) fill_rect(s, cx - k, cy - 7 + k, 2 * k + 1, 1, ic);
        fill_rect(s, cx - 5, cy - 1, 11, 7, ic); fill_rect(s, cx - 1, cy + 2, 3, 4, RGBA(255, 255, 255, 230)); }
    /* barre d'adresse */
    rect_t a = addr_rect(c); a.x += c.x; a.y += c.y;
    fill_round(s, a.x, a.y, a.w, a.h, 16, b->addr_focus ? RGBA(255, 255, 255, 245) : RGBA(255, 255, 255, 190));
    if (b->addr_focus) stroke_round(s, a.x, a.y, a.w, a.h, 16, ACC);
    if (starts(b->url, "https://") && b->secure && !b->addr_focus) {
        /* cadenas vert : chiffré et certificat vérifié */
        uint32_t lc = RGB(40, 160, 90);
        stroke_round(s, a.x + 13, a.y + 7, 10, 11, 5, lc); stroke_round(s, a.x + 14, a.y + 8, 8, 10, 4, lc);
        fill_round(s, a.x + 11, a.y + 13, 14, 11, 3, lc);
    } else fill_circle(s, a.x + 18, a.y + 16, 5, starts(b->addr, "btos:") ? ACC : RGBA(20, 24, 40, 90));
    surface_t clip = *s; set_clip(&clip, (rect_t){ a.x + 30, a.y, a.w - 44, a.h });
    if (b->addr_focus && b->addr_fresh) {
        int tw = text_width(font_ui, b->addr);
        fill_rect(&clip, a.x + 32, a.y + 7, tw + 2, 18, RGBA(80, 120, 255, 70));
    }
    draw_text(&clip, font_ui, a.x + 33, a.y + (a.h - font_ui->height) / 2, b->addr, INK);
    if (b->addr_focus) fill_rect(&clip, a.x + 33 + text_width(font_ui, b->addr) + 1, a.y + 8, 2, 16, ACC);
    if (b->loading) {
        int k = (ticks / 4) % 3;
        for (int i = 0; i < 3; i++) fill_circle(s, a.x + a.w - 40 + i * 12, a.y + 16, 3, i == k ? ACC : RGBA(80, 120, 255, 90));
    }

    /* page */
    rect_t pr = page_rect(c); pr.x += c.x; pr.y += c.y;
    if (b->laid_w != pr.w) layout(b, pr.w);
    fill_round(s, pr.x, pr.y, pr.w, pr.h, 12, b->page_bg && !b->yt ? b->page_bg : RGBA(255, 255, 255, 228));
    if (b->yt) yt_render(b, 0, pr);
    if (b->accueil) { surface_t mesure = *s; set_clip(&mesure, (rect_t){ 0, 0, 0, 0 }); acc_dessiner(b, &mesure, pr); }
    int max_scroll = b->doc_h - pr.h; if (max_scroll < 0) max_scroll = 0;
    if (b->scroll > max_scroll) b->scroll = max_scroll;
    if (b->scroll < 0) b->scroll = 0;
    surface_t pc = *s; set_clip(&pc, (rect_t){ pr.x, pr.y + 2, pr.w, pr.h - 4 });
    if (b->yt) yt_render(b, s, pr);
    if (b->accueil) acc_dessiner(b, &pc, pr);
    for (int i = 0; i < (b->yt ? 0 : b->nruns); i++) {
        run_t *rn = &b->runs[i];
        int y = pr.y + rn->y - b->scroll;
        if (y > pr.y + pr.h || y + ((rn->font == F_IMG || rn->font == F_VIDEO || rn->font == F_BOX || rn->font == F_FIELD) ? rn->h : 40) < pr.y) continue;
        if (rn->font == F_BOX) {                                     /* fond d'un bloc (background) */
            if (rn->h > 0) {
                if (rn->radius) fill_round(&pc, pr.x + rn->x, y, rn->w, rn->h, rn->radius, rn->color);
                else fill_rect(&pc, pr.x + rn->x, y, rn->w, rn->h, rn->color);
            }
            continue;
        }
        if (rn->font == F_VIDEO) { video_draw(b->vid, &pc, pr.x + rn->x, y, rn->w, rn->h); continue; }
        if (rn->font == F_FIELD) {                                   /* case de saisie */
            champ_t *ch = &b->champs[rn->off];
            bool actif = b->champ_actif == rn->off && !b->addr_focus;
            int x = pr.x + rn->x;
            fill_round(&pc, x, y, rn->w, rn->h, 8, RGB(255, 255, 255));
            stroke_round(&pc, x, y, rn->w, rn->h, 8, actif ? ACC : RGBA(20, 24, 40, 90));
            char montre[256];
            strncpy(montre, ch->val, sizeof montre);
            if (ch->secret) { int n = 0; for (const char *q = ch->val; *q; q++) if ((*q & 0xC0) != 0x80) montre[n++] = '*'; montre[n] = 0; }
            const char *aff = montre;
            while (*aff && text_width(font_ui, aff) > rn->w - 20) { aff++; while ((*aff & 0xC0) == 0x80) aff++; }  /* on voit la fin */
            surface_t ci = pc;                                       /* rien ne dépasse de la case */
            int y0 = y + (rn->h - font_ui->height) / 2;
            if (ch->val[0]) draw_text(&ci, font_ui, x + 8, y0, aff, INK);
            else if (ch->aide[0] && !actif) draw_text(&ci, font_ui, x + 8, y0, ch->aide, RGBA(20, 24, 40, 110));
            if (actif) fill_rect(&ci, x + 9 + text_width(font_ui, ch->val[0] ? aff : ""), y + 6, 2, rn->h - 12, ACC);
            continue;
        }
        if (rn->font == F_HR) { fill_rect(&pc, pr.x + rn->x, y, rn->len, 1, RGBA(20, 24, 40, 50)); continue; }
        if (rn->font == F_BULLET) { fill_circle(&pc, pr.x + rn->x + 3, y, 3, ACC); continue; }
        if (rn->font == F_IMG) { draw_img(&pc, &b->imgs[rn->off], pr.x + rn->x, y, rn->w, rn->h, rn->link >= 0 && rn->link == b->hover_link); continue; }
        const font_t *f = fnt(rn->font);
        bool hov = rn->link >= 0 && rn->link == b->hover_link;
        uint32_t col = hov && !rn->bg ? RGB(30, 50, 180) : rn->color;
        if ((rn->bg >> 24) >= 16) {                                  /* fond d'un élément en ligne (bouton, étiquette) */
            int tw = text_width(f, b->pool + rn->off);
            int rad = rn->radius < f->height / 2 ? rn->radius : f->height / 2;
            uint32_t bgc = hov ? blend(rn->bg, RGB(255, 255, 255), 40) | (rn->bg & 0xFF000000u) : rn->bg;
            if (rad) fill_round(&pc, pr.x + rn->x - 5, y - 3, tw + 10, f->height + 6, rad, bgc);
            else fill_rect(&pc, pr.x + rn->x - 5, y - 3, tw + 10, f->height + 6, bgc);
        }
        draw_text(&pc, f, pr.x + rn->x, y, b->pool + rn->off, col);
        if (rn->link >= 0 && (!(rn->flags & RF_NOUL) || hov)) {
            int ux = pr.x + rn->x;
            run_t *pv = i ? &b->runs[i - 1] : 0;
            if (pv && pv->link == rn->link && pv->y == rn->y && pv->font < F_BULLET) ux = pr.x + pv->x + text_width(fnt(pv->font), b->pool + pv->off);
            fill_rect(&pc, ux, y + f->ascent + 2, pr.x + rn->x + text_width(f, b->pool + rn->off) - ux, 1, hov ? col : (col & 0xFFFFFFu) | 0x6E000000u);
        }
    }
    /* barre de défilement */
    if (max_scroll > 0) {
        int th = pr.h * pr.h / b->doc_h; if (th < 30) th = 30;
        int ty = pr.y + 4 + (pr.h - 8 - th) * b->scroll / max_scroll;
        fill_round(s, pr.x + pr.w - 10, ty, 6, th, 3, RGBA(20, 24, 40, 70));
    }
    /* barre d'état */
    const char *st = b->status;
    char tmp[200];
    if (b->hover_link >= 0 && b->hover_link < b->nlinks) { char u[512]; if (url_resolve(b->url, b->links[b->hover_link], u, sizeof u)) { snprintf(tmp, sizeof tmp, "%s", starts(u, "btos:envoyer:") ? "Envoyer le formulaire" : u); st = tmp; } }
    if (b->accueil && acc_url(b->acc_survol)) st = acc_url(b->acc_survol);
    draw_text(s, font_ui, c.x + 10, c.y + c.h - 21, st, RGBA(20, 24, 40, 170));

    /* titre de la fenêtre */
    char t[64];
    snprintf(t, sizeof t, "%s - BTNav", b->title[0] ? b->title : (b->url[0] ? b->url : "Nouvel onglet"));
    if (strcmp(t, w->title)) strncpy(w->title, t, sizeof w->title);
    if (!b->loading && !b->erreur && b->title[0] && (starts(b->url, "http://") || starts(b->url, "https://"))) {
        if (!nrecents || strcmp(recents[0].url, b->url) || strncmp(recents[0].titre, b->title, sizeof recents[0].titre - 1))
            noter_recent(b->url, b->title);
    }
}

static int link_at(browser_t *b, rect_t pr, int x, int y) {
    for (int i = 0; i < b->nruns; i++) {
        run_t *rn = &b->runs[i];
        if (rn->font == F_IMG) {
            int ry = pr.y + rn->y - b->scroll;
            if (rn->link >= 0 && x >= pr.x + rn->x && x < pr.x + rn->x + rn->w && y >= ry && y < ry + rn->h) return rn->link;
            continue;
        }
        if (rn->link < 0 || rn->font >= F_BULLET) continue;
        const font_t *f = fnt(rn->font);
        int ry = pr.y + rn->y - b->scroll;
        if (x >= pr.x + rn->x && x < pr.x + rn->x + text_width(f, b->pool + rn->off) && y >= ry && y < ry + f->height) return rn->link;
    }
    return -1;
}

static void go_history(window_t *w, int delta) {
    browser_t *b = w->data;
    int np = b->pos + delta;
    if (np < 0 || np >= b->nhist) return;
    b->pos = np;
    char u[512]; strncpy(u, b->hist[np], sizeof u);
    navigate(w, u, false);
}

/* envoie un formulaire (méthode GET : les valeurs vont dans l'adresse) */
static void envoyer(window_t *w, int form) {
    browser_t *b = w->data;
    if (form < 0 || form >= MAX_FORMS) {                 /* case sans formulaire : on cherche ce qui est tapé */
        if (b->champ_actif >= 0 && b->champs[b->champ_actif].val[0]) {
            char q[256]; strncpy(q, b->champs[b->champ_actif].val, sizeof q);
            navigate(w, q, true);
        }
        return;
    }
    formulaire_t *fo = &b->forms[form];
    /* la recherche de DuckDuckGo Lite envoie en « POST » mais accepte la même requête dans l'adresse */
    if (fo->post && !strstr(b->url, "duckduckgo.com/")) {   /* connexions, commentaires : pas encore */
        snprintf(b->status, sizeof b->status, "Ce formulaire (envoi « POST ») n'est pas encore pris en charge.");
        wm_dirty();
        return;
    }
    char url[512];
    if (!fo->action[0] || !url_resolve(b->url, fo->action, url, sizeof url)) strncpy(url, b->url, sizeof url);
    for (char *c = url; *c; c++) if (*c == '?' || *c == '#') { *c = 0; break; }
    int n = strlen(url);
    char sep = '?';
    for (int i = 0; i < b->nchamps && n < (int)sizeof url - 8; i++) {
        champ_t *c = &b->champs[i];
        if (c->form != form || !c->nom[0]) continue;
        char nom[200], val[400];
        url_encode(c->nom, nom, sizeof nom);
        url_encode(c->val, val, sizeof val);
        if ((int)(strlen(nom) + strlen(val)) + n + 3 >= (int)sizeof url) continue;
        n += snprintf(url + n, sizeof url - n, "%c%s=%s", sep, nom, val);
        sep = '&';
    }
    navigate(w, url, true);
}

static void browser_mouse(window_t *w, int ev, int x, int y) {
    browser_t *b = w->data;
    if (ev != EV_DOWN && ev != EV_DBLCLICK) return;
    rect_t c = wm_client(w); c.x = c.y = 0;
    if (in_r(btn_back(), x, y)) { go_history(w, -1); return; }
    if (in_r(btn_fwd(), x, y)) { go_history(w, 1); return; }
    if (in_r(btn_reload(), x, y)) { char u[512]; strncpy(u, b->url, sizeof u); navigate(w, u, false); return; }
    if (in_r(btn_home(), x, y)) { navigate(w, HOME, true); return; }
    if (in_r(addr_rect(c), x, y)) { b->addr_focus = true; b->addr_fresh = true; b->champ_actif = -1; return; }
    b->addr_focus = false;
    rect_t pr = page_rect(c);
    if (b->yt && yt_click(w, b, pr, x, y)) return;
    if (b->accueil) {
        if (!in_r(pr, x, y)) return;
        int z = acc_zone(pr.w, x - pr.x, y - pr.y + b->scroll);
        if (z == Z_CHERCHER) acc_touche(w, b, '\n');
        else if (acc_url(z)) { char u[512]; strncpy(u, acc_url(z), sizeof u); navigate(w, u, true); }
        return;
    }
    b->champ_actif = -1;
    for (int i = 0; i < b->nruns; i++) {               /* clic dans une case de saisie */
        run_t *rn = &b->runs[i];
        if (rn->font != F_FIELD) continue;
        int rx = pr.x + rn->x, ry = pr.y + rn->y - b->scroll;
        if (x >= rx && x < rx + rn->w && y >= ry && y < ry + rn->h && y >= pr.y) { b->champ_actif = rn->off; wm_dirty(); return; }
    }
    for (int i = 0; i < b->nruns; i++) {               /* clic sur le lecteur vidéo */
        run_t *rn = &b->runs[i];
        if (rn->font != F_VIDEO) continue;
        int rx = pr.x + rn->x, ry = pr.y + rn->y - b->scroll;
        if (x >= rx && x < rx + rn->w && y >= ry && y < ry + rn->h && y >= pr.y) { video_click(b->vid, x - rx, y - ry, rn->w, rn->h); return; }
    }
    int l = link_at(b, pr, x, y);
    if (l >= 0 && l < b->nlinks) {
        if (starts(b->links[l], "btos:envoyer:")) {
            int n = 0;
            for (const char *p = b->links[l] + 13; *p >= '0' && *p <= '9'; p++) n = n * 10 + *p - '0';
            envoyer(w, n);
            return;
        }
        char u[512];
        if (url_resolve(b->url, b->links[l], u, sizeof u)) navigate(w, u, true);
    }
}

static bool browser_hover(window_t *w, int x, int y) {
    browser_t *b = w->data;
    rect_t c = wm_client(w); c.x = c.y = 0;
    if (b->accueil) {
        rect_t pr = page_rect(c);
        int z = in_r(pr, x, y) ? acc_zone(pr.w, x - pr.x, y - pr.y + b->scroll) : Z_RIEN;
        if (z == b->acc_survol) return false;
        b->acc_survol = z;
        return true;
    }
    int l = link_at(b, page_rect(c), x, y);
    if (l == b->hover_link) return false;
    b->hover_link = l;
    return true;
}

static void browser_scroll(window_t *w, int dz) {
    browser_t *b = w->data;
    b->scroll += dz * 80;
}

static void browser_key(window_t *w, int k) {
    browser_t *b = w->data;
    if (b->addr_focus) {
        if (k == '\n') { char u[512]; strncpy(u, b->addr, sizeof u); navigate(w, u, true); return; }
        if (k == 27) { b->addr_focus = false; strncpy(b->addr, b->url, sizeof b->addr); b->addr_len = strlen(b->addr); return; }
        if (b->addr_fresh && (k == '\b' || (k >= 32 && k < 256))) { b->addr_len = 0; b->addr[0] = 0; }
        b->addr_fresh = false;
        if (k == '\b') { while (b->addr_len > 0 && ((uint8_t)b->addr[b->addr_len - 1] & 0xC0) == 0x80) b->addr_len--; if (b->addr_len) b->addr_len--; b->addr[b->addr_len] = 0; return; }
        if (k >= 32 && k < 256 && b->addr_len < 500) {
            if (k < 0x80) b->addr[b->addr_len++] = k;
            else { b->addr[b->addr_len++] = 0xC0 | (k >> 6); b->addr[b->addr_len++] = 0x80 | (k & 0x3F); }
            b->addr[b->addr_len] = 0;
        }
        return;
    }
    if (b->champ_actif >= 0 && b->champ_actif < b->nchamps) {     /* on tape dans une case de la page */
        champ_t *c = &b->champs[b->champ_actif];
        int n = strlen(c->val);
        if (k == '\n') { envoyer(w, c->form); return; }
        if (k == 27) { b->champ_actif = -1; return; }
        if (k == '\b') { while (n > 0 && ((uint8_t)c->val[n - 1] & 0xC0) == 0x80) n--; if (n) n--; c->val[n] = 0; return; }
        if (k >= 32 && k < 256) {
            if (n < (int)sizeof c->val - 3) {
                if (k < 0x80) c->val[n++] = k;
                else { c->val[n++] = 0xC0 | (k >> 6); c->val[n++] = 0x80 | (k & 0x3F); }
                c->val[n] = 0;
            }
            return;
        }
    }
    if (b->accueil && acc_touche(w, b, k)) return;
    if (b->yt && yt_key(w, b, k)) return;             /* recherche YouTube tapée directement */
    if (k == KEY_DOWN) b->scroll += 40;
    else if (k == KEY_UP) b->scroll -= 40;
    else if (k == ' ') b->scroll += 300;
    else if (k == KEY_HOME) b->scroll = 0;
    else if (k == KEY_END) b->scroll = 1 << 30;
    else if (k == '\b') go_history(w, -1);
    else if (k > 32 && k < 256) {                       /* taper ailleurs commence une nouvelle adresse */
        b->addr_focus = true; b->addr_fresh = true;
        browser_key(w, k);
    }
}

static void browser_close(window_t *w) {
    browser_t *b = w->data;
    if (b && b->vid) { video_close(b->vid); b->vid = 0; }
    if (b) { yt_free(b); css_free(b->css); b->css = 0; }
}

window_t *app_youtube(void) {
    window_t *w = app_browser("https://www.youtube.com/");
    if (wm_alive(w)) w->icon = ICON_YOUTUBE;
    return w;
}

window_t *app_browser(const char *url) {
    window_t *w = wm_open("BTNav", ICON_BROWSER, 820, 560);
    browser_t *b = kcalloc(sizeof *b);
    b->hover_link = -1; b->pos = -1;
    w->data = b;
    w->paint = browser_paint; w->mouse = browser_mouse; w->key = browser_key;
    w->scroll = browser_scroll; w->hover = browser_hover; w->on_close = browser_close;
    navigate(w, url ? url : HOME, true);
    return w;
}
