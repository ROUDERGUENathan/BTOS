/* BTOS — Moteur CSS écrit de zéro (voir css.h).
 * Principe : chaque déclaration est analysée une seule fois, à la lecture de la feuille, en une valeur typée
 * (couleur, longueur, mot-clé). Les raccourcis (margin, padding, font, background…) sont éclatés en propriétés
 * simples. Les variables var(--x) sont remplacées à la lecture (définies sur :root, html, body ou *).
 * Les sélecteurs sont rangés dans une table selon leur partie la plus à droite (#id, .classe ou balise) :
 * pour un élément, on ne teste que les sélecteurs qui peuvent lui correspondre. */
#include "css.h"

#ifdef CSS_TEST
#include <string.h>
#include <stdlib.h>
#define kmalloc malloc
#define kfree free
#else
#include "kernel.h"
#endif

/* ================================================================ propriétés */
enum {
    P_COLOR, P_BG, P_DISPLAY, P_FSIZE, P_FWEIGHT, P_MONO, P_ALIGN,
    P_MT, P_MR, P_MB, P_ML, P_PT, P_PR, P_PB, P_PL,
    P_WIDTH, P_MAXW, P_HEIGHT, P_LIST, P_DECO, P_VIS, P_WS, P_TT, P_POS, P_CLIP, P_LEFT, P_TOP,
    P_FLEXDIR, P_RADIUS, P_OVERFLOW, P_GRIDCOLS, P_FLEXWRAP, P_GAP, P_GROW, P_BASIS, P_SPAN, P_COUNT
};
enum { U_NONE, U_PX, U_EM, U_REM, U_PCT, U_VW, U_VH, U_AUTO, U_INHERIT };

typedef struct { uint8_t prop, imp, unit, pad; int32_t v; } decl_t;     /* longueurs : v en centièmes */
typedef struct { int first, n; int16_t minw, maxw; uint8_t origin; } rule_t;
typedef struct { uint32_t tag, id; uint32_t cls[4]; uint8_t ncls; char comb; uint8_t ncond; int cond0; } comp_t;
/* condition supplémentaire d'un sélecteur : [attribut], ou le contenu d'un :not() */
enum { C_ATTR, C_CLS, C_ID, C_TAG };
typedef struct { uint8_t type, neg; char op; uint32_t h; int nom, val; } cond_t;
typedef struct { int rule, comp, next; uint32_t key; uint32_t spec; uint8_t ncomp; } sel_t;
typedef struct { uint32_t h; int off; } var_t;

#define NB 2048
struct css_sheet {
    rule_t *rules; int nrules, crules;
    decl_t *decls; int ndecls, cdecls;
    sel_t *sels; int nsels, csels;
    comp_t *comps; int ncomps, ccomps;
    cond_t *conds; int nconds, cconds;
    var_t *vars; int nvars, cvars;
    char *pool; int npool, cpool;
    int bucket[NB];
    int universal;
};

#define GROW(arr, n, cap, T) do { if ((n) >= (cap)) { int nc_ = (cap) ? (cap) * 2 : 256; \
    T *na_ = kmalloc((size_t)nc_ * sizeof(T)); if (arr) { memcpy(na_, (arr), (size_t)(n) * sizeof(T)); kfree(arr); } \
    (arr) = na_; (cap) = nc_; } } while (0)

/* ================================================================ petits outils */
static bool is_ws(char c) { return c == ' ' || c == '\n' || c == '\t' || c == '\r' || c == '\f'; }
static char lc(char c) { return (c >= 'A' && c <= 'Z') ? c + 32 : c; }
static bool is_ident(char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '_' || (uint8_t)c >= 0x80; }

/* compare a[0..n) (sans tenir compte de la casse) au mot-clé kw */
static bool kw_eq(const char *a, int n, const char *kw) {
    int i = 0;
    for (; i < n && kw[i]; i++) if (lc(a[i]) != kw[i]) return false;
    return i == n && !kw[i];
}
static bool kw_has(const char *a, int n, const char *kw) {           /* contient (sans casse) */
    int k = strlen(kw);
    for (int i = 0; i + k <= n; i++) {
        int j = 0;
        while (j < k && lc(a[i + j]) == kw[j]) j++;
        if (j == k) return true;
    }
    return false;
}

static uint32_t hname(const char *s, int n, uint32_t kind, bool fold) {
    uint32_t h = 2166136261u ^ (kind * 0x9E3779B9u);
    for (int i = 0; i < n; i++) { h ^= (uint8_t)(fold ? lc(s[i]) : s[i]); h *= 16777619u; }
    return h ? h : 1;
}
enum { K_TAG = 1, K_ID, K_CLS, K_ATT };

static const char *skip_ws(const char *p, const char *e) {
    for (;;) {
        while (p < e && is_ws(*p)) p++;
        if (p + 1 < e && p[0] == '/' && p[1] == '*') {
            p += 2;
            while (p + 1 < e && !(p[0] == '*' && p[1] == '/')) p++;
            p = p + 2 < e ? p + 2 : e;
            continue;
        }
        return p;
    }
}

/* fin d'une chaîne entre guillemets commençant en p */
static const char *skip_str(const char *p, const char *e) {
    char q = *p++;
    while (p < e && *p != q) { if (*p == '\\') p++; p++; }
    return p < e ? p + 1 : e;
}

/* p pointe juste après une accolade ouvrante : renvoie l'accolade fermante correspondante */
static const char *match_brace(const char *p, const char *e) {
    int d = 1;
    while (p < e) {
        if (*p == '"' || *p == '\'') { p = skip_str(p, e); continue; }
        if (p + 1 < e && p[0] == '/' && p[1] == '*') { p = skip_ws(p, e); continue; }
        if (*p == '{') d++;
        else if (*p == '}' && --d == 0) return p;
        p++;
    }
    return e;
}

/* lit un identifiant CSS (avec échappements « \: » ou « \31 ») dans buf ; renvoie la longueur */
static int read_ident(const char **pp, const char *e, char *buf, int max) {
    const char *p = *pp; int n = 0;
    while (p < e) {
        if (*p == '\\' && p + 1 < e) {
            p++;
            int v = 0, k = 0;
            while (k < 6 && p < e && ((*p >= '0' && *p <= '9') || (lc(*p) >= 'a' && lc(*p) <= 'f'))) {
                v = v * 16 + (*p <= '9' ? *p - '0' : lc(*p) - 'a' + 10); p++; k++;
            }
            if (k) { if (p < e && *p == ' ') p++; if (n < max - 1) buf[n++] = v < 128 ? v : '?'; }
            else if (n < max - 1) buf[n++] = *p++;
            else p++;
            continue;
        }
        if (!is_ident(*p)) break;
        if (n < max - 1) buf[n++] = *p;
        p++;
    }
    buf[n] = 0;
    *pp = p;
    return n;
}

/* ================================================================ valeurs */
/* nombre décimal -> centièmes */
static bool read_num(const char **pp, const char *e, int32_t *out) {
    const char *p = *pp;
    bool neg = false;
    if (p < e && (*p == '-' || *p == '+')) { neg = *p == '-'; p++; }
    if (p >= e || !((*p >= '0' && *p <= '9') || (*p == '.' && p + 1 < e && p[1] >= '0' && p[1] <= '9'))) return false;
    int64_t v = 0;
    while (p < e && *p >= '0' && *p <= '9') { if (v < 100000000) v = v * 10 + (*p - '0'); p++; }
    v *= 100;
    if (p < e && *p == '.') {
        p++;
        int f = 10;
        while (p < e && *p >= '0' && *p <= '9') { v += (*p - '0') * f; f /= 10; p++; }
    }
    if (p < e && (*p == 'e' || *p == 'E') && p + 1 < e && (p[1] == '-' || (p[1] >= '0' && p[1] <= '9'))) {
        p++; bool en = false; if (*p == '-') { en = true; p++; }
        int x = 0; while (p < e && *p >= '0' && *p <= '9') x = x * 10 + *p++ - '0';
        while (x-- > 0 && v) v = en ? v / 10 : (v < 100000000 ? v * 10 : v);
    }
    *out = (int32_t)(neg ? -v : v);
    *pp = p;
    return true;
}

static bool parse_len(const char *v, int n, int32_t *out, uint8_t *unit);

/* min(), max(), clamp(), calc() : on garde le premier terme qui est une longueur simple */
static bool parse_len_func(const char *v, int n, int32_t *out, uint8_t *unit) {
    const char *p = v, *e = v + n;
    while (p < e && *p != '(') p++;
    if (p >= e) return false;
    p++;
    bool calc = kw_eq(v, (int)(p - v - 1), "calc");
    int depth = 0; const char *s = p;
    for (; p < e; p++) {
        if (*p == '(') depth++;
        else if (*p == ')') { if (!depth) break; depth--; }
        else if (*p == ',' && !depth) break;
        else if (calc && !depth && (*p == '*' || *p == '/' || ((*p == '+' || *p == '-') && p > s && is_ws(p[-1])))) return false;
    }
    while (s < p && is_ws(*s)) s++;
    const char *t = p; while (t > s && is_ws(t[-1])) t--;
    return t > s && parse_len(s, (int)(t - s), out, unit);
}

static bool parse_len(const char *v, int n, int32_t *out, uint8_t *unit) {
    while (n && is_ws(*v)) { v++; n--; }
    while (n && is_ws(v[n - 1])) n--;
    if (!n) return false;
    if (kw_eq(v, n, "auto")) { *out = 0; *unit = U_AUTO; return true; }
    if (kw_eq(v, n, "inherit")) { *out = 0; *unit = U_INHERIT; return true; }
    if ((n > 4 && (kw_eq(v, 4, "min(") || kw_eq(v, 4, "max("))) || (n > 5 && kw_eq(v, 5, "calc(")) || (n > 6 && kw_eq(v, 6, "clamp(")))
        return parse_len_func(v, n, out, unit);
    const char *p = v, *e = v + n;
    if (!read_num(&p, e, out)) return false;
    int ul = (int)(e - p);
    if (!ul) { if (*out != 0) return false; *unit = U_PX; return true; }
    if (kw_eq(p, ul, "px")) *unit = U_PX;
    else if (kw_eq(p, ul, "em")) *unit = U_EM;
    else if (kw_eq(p, ul, "rem")) *unit = U_REM;
    else if (kw_eq(p, ul, "%")) *unit = U_PCT;
    else if (kw_eq(p, ul, "vw") || kw_eq(p, ul, "dvw") || kw_eq(p, ul, "svw")) *unit = U_VW;
    else if (kw_eq(p, ul, "vh") || kw_eq(p, ul, "dvh") || kw_eq(p, ul, "svh")) *unit = U_VH;
    else if (kw_eq(p, ul, "pt")) { *out = *out * 4 / 3; *unit = U_PX; }
    else if (kw_eq(p, ul, "ch") || kw_eq(p, ul, "ex")) { *out /= 2; *unit = U_EM; }
    else return false;
    return true;
}

static const struct { const char *n; uint32_t c; } named_colors[] = {
    {"black",0x000000},{"white",0xFFFFFF},{"red",0xFF0000},{"green",0x008000},{"blue",0x0000FF},{"gray",0x808080},
    {"grey",0x808080},{"silver",0xC0C0C0},{"maroon",0x800000},{"purple",0x800080},{"fuchsia",0xFF00FF},{"magenta",0xFF00FF},
    {"lime",0x00FF00},{"olive",0x808000},{"yellow",0xFFFF00},{"navy",0x000080},{"teal",0x008080},{"aqua",0x00FFFF},
    {"cyan",0x00FFFF},{"orange",0xFFA500},{"darkgray",0xA9A9A9},{"darkgrey",0xA9A9A9},{"lightgray",0xD3D3D3},
    {"lightgrey",0xD3D3D3},{"whitesmoke",0xF5F5F5},{"gainsboro",0xDCDCDC},{"darkblue",0x00008B},{"darkred",0x8B0000},
    {"darkgreen",0x006400},{"crimson",0xDC143C},{"gold",0xFFD700},{"pink",0xFFC0CB},{"brown",0xA52A2A},{"coral",0xFF7F50},
    {"tomato",0xFF6347},{"steelblue",0x4682B4},{"royalblue",0x4169E1},{"dodgerblue",0x1E90FF},{"slategray",0x708090},
    {"slategrey",0x708090},{"dimgray",0x696969},{"dimgrey",0x696969},{"lightblue",0xADD8E6},{"beige",0xF5F5DC},
    {"ivory",0xFFFFF0},{"indigo",0x4B0082},{"violet",0xEE82EE},{"salmon",0xFA8072},{"khaki",0xF0E68C},{"tan",0xD2B48C},
    {"chocolate",0xD2691E},{"firebrick",0xB22222},{"forestgreen",0x228B22},{"seagreen",0x2E8B57},{"skyblue",0x87CEEB},
    {"darkorange",0xFF8C00},{"orangered",0xFF4500},{"midnightblue",0x191970},{"darkslategray",0x2F4F4F},
    {"darkslategrey",0x2F4F4F},{"lightgreen",0x90EE90},{"aliceblue",0xF0F8FF},{"ghostwhite",0xF8F8FF},{"snow",0xFFFAFA},
    {"linen",0xFAF0E6},{"lavender",0xE6E6FA},{"honeydew",0xF0FFF0},{"mintcream",0xF5FFFA},{"azure",0xF0FFFF},
    {"cornflowerblue",0x6495ED},{"deepskyblue",0x00BFFF},{"darkviolet",0x9400D3},{"goldenrod",0xDAA520},
    {"lightyellow",0xFFFFE0},{"wheat",0xF5DEB3},{"seashell",0xFFF5EE},{"lightslategray",0x778899},{"rebeccapurple",0x663399},
};

/* lit jusqu'à 4 nombres (avec % éventuel) dans « (a, b, c / d) » */
static int read_args(const char *p, const char *e, int32_t v[4], bool pct[4]) {
    int k = 0;
    while (p < e && *p != '(') p++;
    if (p < e) p++;
    while (p < e && *p != ')' && k < 4) {
        while (p < e && (is_ws(*p) || *p == ',' || *p == '/')) p++;
        if (p >= e || *p == ')') break;
        if (!read_num(&p, e, &v[k])) return -1;
        pct[k] = p < e && *p == '%';
        while (p < e && is_ident(*p)) p++;            /* deg, turn… ignorés */
        if (p < e && *p == '%') p++;
        k++;
    }
    return k;
}

static int clamp255(int64_t x) { return x < 0 ? 0 : x > 255 ? 255 : (int)x; }

static uint32_t hsl_rgb(int h, int s, int l) {            /* h en degrés, s et l en centièmes de % (0..10000) */
    h = ((h % 360) + 360) % 360;
    int64_t c = (int64_t)(10000 - (2 * l - 10000 < 0 ? -(2 * l - 10000) : 2 * l - 10000)) * s / 10000;  /* 0..10000 */
    int hp = h % 120; int64_t x = c * (60 - (hp > 60 ? hp - 60 : 60 - hp)) / 60;
    int64_t m = l - c / 2, r = 0, g = 0, b = 0;
    if (h < 60) { r = c; g = x; } else if (h < 120) { r = x; g = c; } else if (h < 180) { g = c; b = x; }
    else if (h < 240) { g = x; b = c; } else if (h < 300) { r = x; b = c; } else { r = c; b = x; }
    return (uint32_t)clamp255((r + m) * 255 / 10000) << 16 | (uint32_t)clamp255((g + m) * 255 / 10000) << 8 | (uint32_t)clamp255((b + m) * 255 / 10000);
}

static int hexv(char c) { c = lc(c); return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1; }

/* couleur CSS -> ARGB (alpha 0 = transparent) */
static bool parse_color(const char *v, int n, uint32_t *out) {
    while (n && is_ws(*v)) { v++; n--; }
    while (n && is_ws(v[n - 1])) n--;
    if (!n) return false;
    if (*v == '#') {
        int d[8] = { 0 }, k = n - 1;
        if (k != 3 && k != 4 && k != 6 && k != 8) return false;
        for (int i = 0; i < k; i++) if ((d[i] = hexv(v[1 + i])) < 0) return false;
        uint32_t r, g, b, a = 255;
        if (k <= 4) { r = d[0] * 17; g = d[1] * 17; b = d[2] * 17; if (k == 4) a = d[3] * 17; }
        else { r = d[0] * 16 + d[1]; g = d[2] * 16 + d[3]; b = d[4] * 16 + d[5]; if (k == 8) a = d[6] * 16 + d[7]; }
        *out = a << 24 | r << 16 | g << 8 | b;
        return true;
    }
    if (kw_eq(v, n, "transparent")) { *out = 0; return true; }
    if (n > 11 && kw_eq(v, 11, "light-dark(")) {                /* BTOS est en thème clair : premier choix */
        const char *p = v + 11, *e = v + n; int d = 0;
        while (p < e && (d || *p != ',')) { if (*p == '(') d++; else if (*p == ')') d--; p++; }
        return parse_color(v + 11, (int)(p - v - 11), out);
    }
    bool rgb = n > 4 && (kw_eq(v, 4, "rgb(") || kw_eq(v, 5, "rgba("));
    bool hsl = n > 4 && (kw_eq(v, 4, "hsl(") || kw_eq(v, 5, "hsla("));
    if (rgb || hsl) {
        int32_t a[4]; bool pc[4];
        int k = read_args(v, v + n, a, pc);
        if (k < 3) return false;
        uint32_t alpha = 255;
        if (k == 4) alpha = clamp255(pc[3] ? (int64_t)a[3] * 255 / 10000 : (int64_t)a[3] * 255 / 100);
        uint32_t c;
        if (rgb) {
            int ch[3];
            for (int i = 0; i < 3; i++) ch[i] = clamp255(pc[i] ? (int64_t)a[i] * 255 / 10000 : a[i] / 100);
            c = (uint32_t)ch[0] << 16 | (uint32_t)ch[1] << 8 | (uint32_t)ch[2];
        } else c = hsl_rgb(a[0] / 100, a[1] > 10000 ? 10000 : a[1], a[2] > 10000 ? 10000 : a[2]);
        *out = alpha << 24 | c;
        return true;
    }
    for (unsigned i = 0; i < sizeof named_colors / sizeof *named_colors; i++)
        if (kw_eq(v, n, named_colors[i].n)) { *out = 0xFF000000u | named_colors[i].c; return true; }
    return false;
}

/* découpe une valeur en mots (en respectant les parenthèses) ; renvoie le nombre de mots */
static int split_words(const char *v, int n, const char *w[], int wl[], int max) {
    int k = 0; const char *p = v, *e = v + n;
    while (p < e && k < max) {
        while (p < e && (is_ws(*p) || *p == ',')) p++;
        if (p >= e) break;
        const char *s = p; int d = 0;
        while (p < e && (d || (!is_ws(*p) && *p != ','))) {
            if (*p == '(') d++; else if (*p == ')') d--;
            else if (*p == '"' || *p == '\'') { p = skip_str(p, e); continue; }
            p++;
        }
        w[k] = s; wl[k] = (int)(p - s); k++;
    }
    return k;
}

/* ================================================================ variables */
static int pool_add(css_sheet_t *s, const char *v, int n) {
    if (s->npool + n + 1 > s->cpool) {
        int nc = s->cpool ? s->cpool * 2 : 16384;
        while (nc < s->npool + n + 1) nc *= 2;
        char *np = kmalloc(nc);
        if (s->pool) { memcpy(np, s->pool, s->npool); kfree(s->pool); }
        s->pool = np; s->cpool = nc;
    }
    int off = s->npool;
    memcpy(s->pool + off, v, n); s->pool[off + n] = 0;
    s->npool += n + 1;
    return off;
}

static const char *var_get(const css_sheet_t *s, const char *name, int n) {
    uint32_t h = hname(name, n, 7, false);
    for (int i = s->nvars - 1; i >= 0; i--) if (s->vars[i].h == h) return s->pool + s->vars[i].off;
    return 0;
}

/* remplace les var(--x, défaut) ; renvoie la longueur écrite ou -1 si une variable manque */
static int subst(const css_sheet_t *s, const char *v, int n, char *out, int max, int depth) {
    int o = 0;
    const char *p = v, *e = v + n;
    while (p < e) {
        if (e - p > 4 && kw_eq(p, 4, "var(")) {
            const char *q = p + 4;
            while (q < e && is_ws(*q)) q++;
            const char *ns = q;
            while (q < e && *q != ',' && *q != ')' && !is_ws(*q)) q++;
            int nl = (int)(q - ns);
            const char *fs = 0, *fe = 0; int d = 0;
            while (q < e && is_ws(*q)) q++;
            if (q < e && *q == ',') {
                fs = ++q;
                for (; q < e; q++) { if (*q == '(') d++; else if (*q == ')') { if (!d) break; d--; } }
                fe = q;
            } else while (q < e && *q != ')') q++;
            const char *val = var_get(s, ns, nl);
            int r = -1;
            if (val && depth < 6) r = subst(s, val, strlen(val), out + o, max - o, depth + 1);
            if (r < 0 && fs) r = subst(s, fs, (int)(fe - fs), out + o, max - o, depth + 1);
            if (r < 0) return -1;
            o += r;
            p = q < e ? q + 1 : e;
            continue;
        }
        if (o < max - 1) out[o++] = *p;
        p++;
    }
    out[o] = 0;
    return o;
}

/* ================================================================ déclarations */
typedef struct { decl_t *d; int n, cap; } dbuf_t;

static void push(dbuf_t *b, int prop, bool imp, int unit, int32_t v) {
    GROW(b->d, b->n, b->cap, decl_t);
    decl_t *d = &b->d[b->n++];
    d->prop = prop; d->imp = imp; d->unit = unit; d->pad = 0; d->v = v;
}

static void push_len(dbuf_t *b, int prop, bool imp, const char *v, int n) {
    int32_t x; uint8_t u;
    if (parse_len(v, n, &x, &u)) push(b, prop, imp, u, x);
}

/* margin / padding : 1 à 4 valeurs */
static void push_box(dbuf_t *b, int first, bool imp, const char *v, int n) {
    const char *w[4]; int wl[4];
    int k = split_words(v, n, w, wl, 4);
    if (k < 1) return;
    int idx[4][4] = { {0,0,0,0}, {0,1,0,1}, {0,1,2,1}, {0,1,2,3} };
    for (int i = 0; i < 4; i++) push_len(b, first + i, imp, w[idx[k - 1][i]], wl[idx[k - 1][i]]);
}

static int font_size_kw(const char *v, int n) {     /* taille en centièmes de px (unité PX) ou -1 */
    static const struct { const char *k; int px; } t[] = {
        {"xx-small",9},{"x-small",10},{"small",13},{"medium",16},{"large",18},{"x-large",24},{"xx-large",32},{"xxx-large",48} };
    for (unsigned i = 0; i < sizeof t / sizeof *t; i++) if (kw_eq(v, n, t[i].k)) return t[i].px * 100;
    return -1;
}

static bool push_fsize(dbuf_t *b, bool imp, const char *v, int n) {
    int k = font_size_kw(v, n);
    if (k > 0) { push(b, P_FSIZE, imp, U_PX, k); return true; }
    if (kw_eq(v, n, "smaller")) { push(b, P_FSIZE, imp, U_EM, 83); return true; }
    if (kw_eq(v, n, "larger")) { push(b, P_FSIZE, imp, U_EM, 120); return true; }
    int32_t x; uint8_t u;
    if (parse_len(v, n, &x, &u) && u != U_AUTO && x >= 0) { push(b, P_FSIZE, imp, u, x); return true; }
    return false;
}

static bool push_fweight(dbuf_t *b, bool imp, const char *v, int n) {
    int wgt = -1;
    if (kw_eq(v, n, "normal")) wgt = 400;
    else if (kw_eq(v, n, "bold") || kw_eq(v, n, "bolder")) wgt = 700;
    else if (kw_eq(v, n, "lighter")) wgt = 300;
    else if (n == 3 && v[0] >= '1' && v[0] <= '9' && v[1] == '0' && v[2] == '0') wgt = (v[0] - '0') * 100;
    if (wgt < 0) return false;
    push(b, P_FWEIGHT, imp, U_NONE, wgt);
    return true;
}

static bool is_mono_family(const char *v, int n) {
    return kw_has(v, n, "monospace") || kw_has(v, n, "courier") || kw_has(v, n, "consolas") || kw_has(v, n, "menlo")
        || kw_has(v, n, " mono") || kw_has(v, n, "mono,") || kw_has(v, n, "monaco");
}

#define NAME(s) kw_eq(name, nl, s)
static void parse_decl(const css_sheet_t *s, dbuf_t *b, const char *name, int nl, const char *raw, int rl, bool imp) {
    char vb[1024];
    int n = subst(s, raw, rl, vb, sizeof vb, 0);
    if (n < 0) return;
    const char *v = vb;
    while (n && is_ws(*v)) { v++; n--; }
    while (n && is_ws(v[n - 1])) n--;
    if (!n) return;
    if (kw_eq(v, n, "initial") || kw_eq(v, n, "unset") || kw_eq(v, n, "revert") || kw_eq(v, n, "revert-layer")) return;
    uint32_t c;

    if (NAME("color")) {
        if (kw_eq(v, n, "inherit") || kw_eq(v, n, "currentcolor")) push(b, P_COLOR, imp, U_INHERIT, 0);
        else if (parse_color(v, n, &c)) push(b, P_COLOR, imp, U_NONE, (int32_t)c);
    } else if (NAME("background-color")) {
        if (kw_eq(v, n, "currentcolor")) push(b, P_BG, imp, U_INHERIT, 0);
        else if (parse_color(v, n, &c)) push(b, P_BG, imp, U_NONE, (int32_t)c);
    } else if (NAME("background")) {
        const char *w[12]; int wl[12];
        int k = split_words(v, n, w, wl, 12);
        uint32_t col = 0; bool found = false;
        for (int i = 0; i < k && !found; i++) {
            if (parse_color(w[i], wl[i], &col)) found = true;
            else if (kw_has(w[i], wl[i], "gradient(")) {            /* dégradé : on garde sa première couleur */
                const char *g[12]; int gl[12];
                const char *in = w[i]; while (*in != '(') in++;
                int m = split_words(in + 1, wl[i] - (int)(in + 1 - w[i]) - 1, g, gl, 12);
                for (int j = 0; j < m && !found; j++) if (parse_color(g[j], gl[j], &col)) found = true;
            }
        }
        push(b, P_BG, imp, U_NONE, found ? (int32_t)col : 0);
    } else if (NAME("display")) {
        static const struct { const char *k; int d; } t[] = {
            {"none",CSS_D_NONE},{"block",CSS_D_BLOCK},{"inline",CSS_D_INLINE},{"inline-block",CSS_D_INLINE_BLOCK},
            {"flex",CSS_D_FLEX},{"inline-flex",CSS_D_INLINE_BLOCK},{"grid",CSS_D_GRID},{"inline-grid",CSS_D_INLINE_BLOCK},
            {"list-item",CSS_D_LIST_ITEM},{"table",CSS_D_TABLE},{"inline-table",CSS_D_INLINE_BLOCK},
            {"table-row",CSS_D_TABLE_ROW},{"table-cell",CSS_D_TABLE_CELL},{"table-row-group",CSS_D_BLOCK},
            {"table-header-group",CSS_D_BLOCK},{"table-footer-group",CSS_D_BLOCK},{"table-caption",CSS_D_BLOCK},
            {"flow-root",CSS_D_BLOCK},{"contents",CSS_D_CONTENTS},{"-webkit-box",CSS_D_BLOCK},{"-ms-flexbox",CSS_D_FLEX},
            {"-webkit-flex",CSS_D_FLEX},{"block flex",CSS_D_FLEX},{"block flow",CSS_D_BLOCK},{"inline flow-root",CSS_D_INLINE_BLOCK} };
        for (unsigned i = 0; i < sizeof t / sizeof *t; i++) if (kw_eq(v, n, t[i].k)) { push(b, P_DISPLAY, imp, U_NONE, t[i].d); break; }
    } else if (NAME("font-size")) push_fsize(b, imp, v, n);
    else if (NAME("font-weight")) push_fweight(b, imp, v, n);
    else if (NAME("font-family")) push(b, P_MONO, imp, U_NONE, is_mono_family(v, n));
    else if (NAME("font")) {
        if (kw_eq(v, n, "inherit")) return;
        const char *w[16]; int wl[16];
        int k = split_words(v, n, w, wl, 16);
        for (int i = 0; i < k; i++) {
            if (push_fweight(b, imp, w[i], wl[i])) continue;
            int sl = 0; while (sl < wl[i] && w[i][sl] != '/') sl++;
            if (push_fsize(b, imp, w[i], sl)) {
                const char *fam = w[i] + wl[i];
                push(b, P_MONO, imp, U_NONE, is_mono_family(fam, (int)(v + n - fam)));
                break;
            }
        }
    } else if (NAME("text-align")) {
        int a = -1;
        if (kw_eq(v, n, "left") || kw_eq(v, n, "start") || kw_eq(v, n, "justify")) a = 0;
        else if (kw_eq(v, n, "center") || kw_eq(v, n, "-webkit-center") || kw_eq(v, n, "-moz-center")) a = 1;
        else if (kw_eq(v, n, "right") || kw_eq(v, n, "end")) a = 2;
        else if (kw_eq(v, n, "inherit")) { push(b, P_ALIGN, imp, U_INHERIT, 0); return; }
        if (a >= 0) push(b, P_ALIGN, imp, U_NONE, a);
    }
    else if (NAME("margin")) push_box(b, P_MT, imp, v, n);
    else if (NAME("padding")) push_box(b, P_PT, imp, v, n);
    else if (NAME("margin-top") || NAME("margin-block-start")) push_len(b, P_MT, imp, v, n);
    else if (NAME("margin-right") || NAME("margin-inline-end")) push_len(b, P_MR, imp, v, n);
    else if (NAME("margin-bottom") || NAME("margin-block-end")) push_len(b, P_MB, imp, v, n);
    else if (NAME("margin-left") || NAME("margin-inline-start")) push_len(b, P_ML, imp, v, n);
    else if (NAME("padding-top") || NAME("padding-block-start")) push_len(b, P_PT, imp, v, n);
    else if (NAME("padding-right") || NAME("padding-inline-end")) push_len(b, P_PR, imp, v, n);
    else if (NAME("padding-bottom") || NAME("padding-block-end")) push_len(b, P_PB, imp, v, n);
    else if (NAME("padding-left") || NAME("padding-inline-start")) push_len(b, P_PL, imp, v, n);
    else if (NAME("margin-inline") || NAME("padding-inline") || NAME("margin-block") || NAME("padding-block")) {
        const char *w[2]; int wl[2];
        int k = split_words(v, n, w, wl, 2);
        if (k < 1) return;
        bool pad = name[0] == 'p' || name[0] == 'P';
        bool inl = kw_has(name, nl, "inline");
        int a = pad ? (inl ? P_PL : P_PT) : (inl ? P_ML : P_MT);
        int z = pad ? (inl ? P_PR : P_PB) : (inl ? P_MR : P_MB);
        push_len(b, a, imp, w[0], wl[0]);
        push_len(b, z, imp, w[k - 1], wl[k - 1]);
    }
    else if (NAME("width")) push_len(b, P_WIDTH, imp, v, n);
    else if (NAME("max-width")) { if (kw_eq(v, n, "none")) push(b, P_MAXW, imp, U_AUTO, 0); else push_len(b, P_MAXW, imp, v, n); }
    else if (NAME("height")) push_len(b, P_HEIGHT, imp, v, n);
    else if (NAME("list-style") || NAME("list-style-type")) push(b, P_LIST, imp, U_NONE, kw_has(v, n, "none"));
    else if (NAME("text-decoration") || NAME("text-decoration-line")) {
        if (kw_has(v, n, "none")) push(b, P_DECO, imp, U_NONE, 1);
        else if (kw_has(v, n, "underline")) push(b, P_DECO, imp, U_NONE, 0);
    }
    else if (NAME("visibility")) push(b, P_VIS, imp, U_NONE, kw_eq(v, n, "hidden") || kw_eq(v, n, "collapse"));
    else if (NAME("white-space")) push(b, P_WS, imp, U_NONE, kw_eq(v, n, "pre"));
    else if (NAME("text-transform")) push(b, P_TT, imp, U_NONE, kw_eq(v, n, "uppercase"));
    else if (NAME("position")) push(b, P_POS, imp, U_NONE, kw_eq(v, n, "absolute") ? 1 : kw_eq(v, n, "fixed") ? 2 : 0);
    else if (NAME("clip")) {
        if (kw_has(v, n, "rect(")) push(b, P_CLIP, imp, U_NONE, 1);
        else if (kw_eq(v, n, "auto")) push(b, P_CLIP, imp, U_NONE, 0);
    } else if (NAME("clip-path")) {
        if (kw_has(v, n, "inset(50%") || kw_has(v, n, "circle(0") || kw_has(v, n, "inset(100%")) push(b, P_CLIP, imp, U_NONE, 1);
    }
    else if (NAME("left") || NAME("inset-inline-start")) push_len(b, P_LEFT, imp, v, n);
    else if (NAME("top") || NAME("inset-block-start")) push_len(b, P_TOP, imp, v, n);
    else if (NAME("flex-direction") || NAME("flex-flow")) {
        push(b, P_FLEXDIR, imp, U_NONE, kw_has(v, n, "column"));
        if (kw_has(v, n, "wrap")) push(b, P_FLEXWRAP, imp, U_NONE, !kw_has(v, n, "nowrap"));
    }
    else if (NAME("flex-wrap")) push(b, P_FLEXWRAP, imp, U_NONE, !kw_has(v, n, "nowrap"));
    else if (NAME("gap") || NAME("grid-gap") || NAME("column-gap") || NAME("grid-column-gap")) {
        const char *w[2]; int wl[2];
        int k = split_words(v, n, w, wl, 2);
        if (k > 0) push_len(b, P_GAP, imp, w[k - 1], wl[k - 1]);          /* « rangée colonne » */
    }
    else if (NAME("grid-template-columns")) push(b, P_GRIDCOLS, imp, U_NONE, pool_add((css_sheet_t *)s, v, n));   /* la réserve de texte grandit, les règles non */
    else if (NAME("grid-column")) push(b, P_SPAN, imp, U_NONE, kw_has(v, n, "-1") || kw_has(v, n, "span 1") );
    else if (NAME("flex-grow")) push(b, P_GROW, imp, U_NONE, v[0] >= '1' && v[0] <= '9' ? v[0] - '0' : 0);
    else if (NAME("flex-basis")) push_len(b, P_BASIS, imp, v, n);
    else if (NAME("flex")) {                                      /* « grandir rétrécir base » */
        const char *w[3]; int wl[3];
        int k = split_words(v, n, w, wl, 3);
        if (k > 0) {
            if (w[0][0] >= '0' && w[0][0] <= '9') push(b, P_GROW, imp, U_NONE, w[0][0] - '0');
            else if (kw_eq(w[0], wl[0], "auto")) push(b, P_GROW, imp, U_NONE, 1);
            int32_t x; uint8_t u;
            if (k > 2 && parse_len(w[2], wl[2], &x, &u)) push(b, P_BASIS, imp, u, x);
        }
    }
    else if (NAME("border-radius")) { const char *w[1]; int wl[1]; if (split_words(v, n, w, wl, 1)) push_len(b, P_RADIUS, imp, w[0], wl[0]); }
    else if (NAME("overflow") || NAME("overflow-y")) push(b, P_OVERFLOW, imp, U_NONE, kw_has(v, n, "hidden") || kw_has(v, n, "clip"));
}

/* lit les déclarations « nom: valeur; » d'un bloc (les blocs imbriqués sont ignorés) */
static void parse_decls(css_sheet_t *s, dbuf_t *b, const char *p, const char *e, bool rootlike) {
    while (p < e) {
        p = skip_ws(p, e);
        if (p >= e) break;
        const char *st = p; const char *colon = 0; int d = 0;
        while (p < e) {
            if (*p == '"' || *p == '\'') { p = skip_str(p, e); continue; }
            if (*p == '(') d++;
            else if (*p == ')') d--;
            else if (!d && *p == ':' && !colon) colon = p;
            else if (!d && (*p == ';' || *p == '{')) break;
            p++;
        }
        if (p < e && *p == '{') { p = match_brace(p + 1, e); if (p < e) p++; continue; }   /* CSS imbriqué */
        const char *de = p;
        if (p < e) p++;
        if (!colon) continue;
        const char *ne = colon; while (ne > st && is_ws(ne[-1])) ne--;
        const char *vs = colon + 1; const char *ve = de;
        while (vs < ve && is_ws(*vs)) vs++;
        while (ve > vs && is_ws(ve[-1])) ve--;
        bool imp = false;
        if (ve - vs >= 10) {                                  /* « !important » */
            const char *q = ve; while (q > vs && q[-1] != '!') q--;
            if (q > vs && kw_eq(q, (int)(ve - q), "important")) { imp = true; ve = q - 1; while (ve > vs && is_ws(ve[-1])) ve--; }
        }
        int nl = (int)(ne - st);
        if (nl > 2 && st[0] == '-' && st[1] == '-') {          /* variable */
            if (rootlike) {
                char vb[1024];
                int vn = subst(s, vs, (int)(ve - vs), vb, sizeof vb, 0);
                if (vn >= 0) {
                    GROW(s->vars, s->nvars, s->cvars, var_t);
                    s->vars[s->nvars].h = hname(st, nl, 7, false);
                    s->vars[s->nvars].off = pool_add(s, vb, vn);
                    s->nvars++;
                }
            }
            continue;
        }
        parse_decl(s, b, st, nl, vs, (int)(ve - vs), imp);
    }
}

/* ================================================================ sélecteurs */
/* lit un sélecteur simple (« ul.menu > li a ») ; faux si une partie n'est pas prise en charge */
/* « [nom] », « [nom=valeur] », « [nom^="valeur" i] »… : p est juste après le crochet */
static bool lire_attribut(css_sheet_t *s, const char **pp, const char *e, cond_t *k) {
    const char *p = skip_ws(*pp, e);
    char nom[64], val[128];
    int nl = read_ident(&p, e, nom, sizeof nom), vl = 0;
    if (!nl) return false;
    p = skip_ws(p, e);
    char op = 0;
    if (p < e && *p != ']') {
        if (*p == '=') op = '=';
        else if ((*p == '~' || *p == '|' || *p == '^' || *p == '$' || *p == '*') && p + 1 < e && p[1] == '=') { op = *p; p++; }
        else return false;
        p = skip_ws(p + 1, e);
        if (p < e && (*p == '"' || *p == '\'')) {
            char q = *p++;
            while (p < e && *p != q && vl < (int)sizeof val - 1) val[vl++] = *p++;
            if (p >= e || *p != q) return false;
            p++;
        } else {
            vl = read_ident(&p, e, val, sizeof val);
            if (!vl) return false;
        }
        p = skip_ws(p, e);
        if (p < e && (*p == 'i' || *p == 's' || *p == 'I')) p = skip_ws(p + 1, e);
    }
    if (p >= e || *p != ']') return false;
    k->type = C_ATTR; k->op = op; k->neg = 0; k->h = 0;
    k->nom = pool_add(s, nom, nl);
    k->val = pool_add(s, val, vl);
    *pp = p + 1;
    return true;
}

/* pseudo-classes qui ne sont jamais vraies ici (ni survol, ni focus, ni état de formulaire) */
static bool jamais_vraie(const char *n, int l) {
    static const char *const liste[] = { "hover", "focus", "focus-within", "focus-visible", "active", "target",
        "checked", "disabled", "indeterminate", "invalid", "user-invalid", "placeholder-shown", "autofill",
        "popover-open", "modal", "fullscreen", "visited" };
    for (unsigned i = 0; i < sizeof liste / sizeof *liste; i++)
        if (kw_eq(n, l, liste[i])) return true;
    return false;
}

static bool cond_ajouter(css_sheet_t *s, comp_t *k, const cond_t *c) {
    if (k->ncond >= 6) return false;
    GROW(s->conds, s->nconds, s->cconds, cond_t);
    if (!k->ncond) k->cond0 = s->nconds;
    s->conds[s->nconds++] = *c;
    k->ncond++;
    return true;
}

/* contenu d'un « :not(a, b, [c]) » : chaque partie doit être simple ; p..e est l'intérieur des parenthèses */
static bool lire_not(css_sheet_t *s, const char *p, const char *e, comp_t *k) {
    char buf[128];
    while (p < e) {
        p = skip_ws(p, e);
        if (p >= e) break;
        cond_t c = { 0 };
        bool garder = true;
        if (*p == '[') { p++; if (!lire_attribut(s, &p, e, &c)) return false; }
        else if (*p == '.' || *p == '#') {
            c.type = *p == '.' ? C_CLS : C_ID; p++;
            int l = read_ident(&p, e, buf, sizeof buf);
            if (!l) return false;
            c.h = hname(buf, l, c.type == C_CLS ? K_CLS : K_ID, false);
        } else if (*p == ':') {
            p++;
            int l = read_ident(&p, e, buf, sizeof buf);
            if (!jamais_vraie(buf, l) || (p < e && *p == '(')) return false;
            garder = false;                                     /* « pas jamais vrai » : toujours vrai */
        } else {
            int l = read_ident(&p, e, buf, sizeof buf);
            if (!l) return false;
            c.type = C_TAG; c.h = hname(buf, l, K_TAG, true);
        }
        p = skip_ws(p, e);
        if (p < e && *p != ',') return false;                   /* sélecteur composé : non géré */
        if (p < e) p++;
        c.neg = 1;
        if (garder && !cond_ajouter(s, k, &c)) return false;
    }
    return true;
}

static bool parse_selector(css_sheet_t *s, const char *p, const char *e, comp_t *c, int *nc, uint32_t *spec, bool *rootlike) {
    int n = 0, ids = 0, cls = 0, tags = 0;
    char comb = 0;
    char buf[128];
    *rootlike = false;
    bool root_tag = false;
    while (p < e) {
        const char *q = skip_ws(p, e);
        bool ws = q > p;
        p = q;
        if (p >= e) break;
        if (*p == '>') { comb = '>'; p++; continue; }
        if (*p == '+' || *p == '~' || *p == '&' || *p == '|') return false;
        if (ws && n && !comb) comb = ' ';
        if (n == 8) return false;
        comp_t *k = &c[n];
        memset(k, 0, sizeof *k);
        k->comb = n ? (comb ? comb : ' ') : 0;
        comb = 0;
        bool any = false;
        while (p < e && !is_ws(*p) && *p != '>' && *p != '+' && *p != '~') {
            if (*p == '*') { p++; any = true; continue; }
            if (*p == '[') {
                cond_t a = { 0 };
                p++;
                if (!lire_attribut(s, &p, e, &a) || !cond_ajouter(s, k, &a)) return false;
                cls++; any = true; continue;
            }
            if (*p == '#') {
                p++; int l = read_ident(&p, e, buf, sizeof buf);
                if (!l) return false;
                k->id = hname(buf, l, K_ID, false); ids++; any = true; continue;
            }
            if (*p == '.') {
                p++; int l = read_ident(&p, e, buf, sizeof buf);
                if (!l || k->ncls == 4) return false;
                k->cls[k->ncls++] = hname(buf, l, K_CLS, false); cls++; any = true; continue;
            }
            if (*p == ':') {
                p++;
                if (p < e && *p == ':') return false;            /* pseudo-élément */
                int l = read_ident(&p, e, buf, sizeof buf);
                if (p < e && *p == '(') {
                    const char *fs = ++p; int d = 0;
                    while (p < e && (d || *p != ')')) { if (*p == '(') d++; else if (*p == ')') d--; p++; }
                    if (p >= e || !kw_eq(buf, l, "not") || !lire_not(s, fs, p, k)) return false;
                    p++; cls++; any = true; continue;
                }
                if (kw_eq(buf, l, "root")) { k->tag = hname("html", 4, K_TAG, true); cls++; root_tag = true; any = true; continue; }
                if (kw_eq(buf, l, "link") || kw_eq(buf, l, "any-link") || kw_eq(buf, l, "-webkit-any-link")) { cls++; any = true; continue; }
                return false;                                     /* :hover, :first-child… */
            }
            if (is_ident(*p) || *p == '\\') {
                int l = read_ident(&p, e, buf, sizeof buf);
                if (!l) return false;
                k->tag = hname(buf, l, K_TAG, true); tags++; any = true;
                if (kw_eq(buf, l, "html") || kw_eq(buf, l, "body")) root_tag = true;
                continue;
            }
            return false;
        }
        if (!any) return false;
        n++;
    }
    if (!n || comb) return false;
    *nc = n;
    if (ids > 15) ids = 15;
    if (cls > 255) cls = 255;
    if (tags > 255) tags = 255;
    *spec = (uint32_t)ids << 16 | (uint32_t)cls << 8 | (uint32_t)tags;
    /* les variables comptent si elles sont définies sur :root, html, body ou * (sans classe) */
    if (n == 1 && !c[0].id && !c[0].ncls && !c[0].ncond && (root_tag || !c[0].tag)) *rootlike = true;
    return true;
}

static uint32_t sel_key(const css_sheet_t *s, const comp_t *k) {
    if (!k->id && !k->ncls && !k->tag)
        for (int i = 0; i < k->ncond; i++) {
            const cond_t *a = &s->conds[k->cond0 + i];
            if (a->type == C_ATTR && !a->neg) {
                const char *nom = s->pool + a->nom;
                return hname(nom, strlen(nom), K_ATT, true);
            }
        }
    if (k->id) return k->id;
    if (k->ncls) return k->cls[0];
    return k->tag;              /* 0 = sélecteur universel */
}

/* ================================================================ @media */
static int media_px(const char *v, int n) {
    int32_t x; uint8_t u;
    if (!parse_len(v, n, &x, &u)) return -1;
    if (u == U_EM || u == U_REM) return x * 16 / 100;
    return x / 100;
}

/* une condition « (min-width: 768px) » ; renvoie faux si elle ne peut pas être vraie sur BTOS */
static bool media_feature(const char *f, int n, int *mn, int *mx) {
    const char *colon = 0;
    for (int i = 0; i < n; i++) if (f[i] == ':') { colon = f + i; break; }
    if (colon) {
        const char *nm = f; int nl = (int)(colon - f);
        while (nl && is_ws(nm[nl - 1])) nl--;
        const char *v = colon + 1; int vl = n - (int)(v - f);
        while (vl && is_ws(*v)) { v++; vl--; }
        while (vl && is_ws(v[vl - 1])) vl--;
        if (kw_eq(nm, nl, "min-width")) { int px = media_px(v, vl); if (px < 0) return false; if (px > *mn) *mn = px; return true; }
        if (kw_eq(nm, nl, "max-width")) { int px = media_px(v, vl); if (px < 0) return false; if (px < *mx) *mx = px; return true; }
        if (kw_eq(nm, nl, "prefers-color-scheme")) return kw_eq(v, vl, "light");
        if (kw_eq(nm, nl, "prefers-reduced-motion")) return kw_eq(v, vl, "no-preference");
        if (kw_eq(nm, nl, "hover") || kw_eq(nm, nl, "any-hover")) return kw_eq(v, vl, "hover");
        if (kw_eq(nm, nl, "pointer") || kw_eq(nm, nl, "any-pointer")) return kw_eq(v, vl, "fine");
        if (kw_eq(nm, nl, "orientation")) return kw_eq(v, vl, "landscape");
        if (kw_eq(nm, nl, "min-height")) return media_px(v, vl) <= 600;
        if (kw_eq(nm, nl, "max-height")) return media_px(v, vl) >= 600;
        return false;
    }
    /* syntaxe par intervalles : (width >= 768px), (400px <= width < 900px) */
    const char *w = 0;
    for (int i = 0; i + 5 <= n; i++) if (kw_eq(f + i, 5, "width")) { w = f + i; break; }
    if (!w) return kw_eq(f, n, "color") || kw_eq(f, n, "hover");
    const char *p = f, *e = f + n;
    /* partie gauche « 400px <= » */
    if (w > f) {
        const char *op = w; while (op > f && is_ws(op[-1])) op--;
        const char *oe = op; while (op > f && (op[-1] == '<' || op[-1] == '=' || op[-1] == '>')) op--;
        int px = media_px(p, (int)(op - p));
        if (px >= 0) { if (oe > op && *op == '<') { if (px > *mn) *mn = px; } else if (px < *mx) *mx = px; }
    }
    const char *q = w + 5; while (q < e && is_ws(*q)) q++;
    const char *os = q; while (q < e && (*q == '<' || *q == '=' || *q == '>')) q++;
    if (q > os) {
        int px = media_px(q, (int)(e - q));
        if (px < 0) return false;
        if (*os == '>') { if (px > *mn) *mn = px; } else if (px < *mx) *mx = px;
    }
    return true;
}

static bool media_eval(const char *p, const char *e, int *rmn, int *rmx) {
    while (p < e) {
        const char *s = p; int d = 0;
        while (p < e && (d || *p != ',')) { if (*p == '(') d++; else if (*p == ')') d--; p++; }
        const char *pe = p;
        if (p < e) p++;
        int mn = 0, mx = 32000;
        bool ok = true, neg = false;
        const char *q = skip_ws(s, pe);
        char word[32];
        while (q < pe && ok) {
            q = skip_ws(q, pe);
            if (q >= pe) break;
            if (*q == '(') {
                const char *fs = ++q; int dd = 0;
                while (q < pe && (dd || *q != ')')) { if (*q == '(') dd++; else if (*q == ')') dd--; q++; }
                const char *fe = q; if (q < pe) q++;
                while (fs < fe && is_ws(*fs)) fs++;
                ok = media_feature(fs, (int)(fe - fs), &mn, &mx);
                continue;
            }
            int l = read_ident(&q, pe, word, sizeof word);
            if (!l) { q++; continue; }
            if (kw_eq(word, l, "not")) neg = true;
            else if (kw_eq(word, l, "only") || kw_eq(word, l, "and") || kw_eq(word, l, "screen") || kw_eq(word, l, "all")) {}
            else ok = false;                                     /* print, speech… */
        }
        if (neg) { if (mn == 0 && mx == 32000) ok = !ok; else ok = false; mn = 0; mx = 32000; }
        if (ok) { *rmn = mn; *rmx = mx; return true; }
    }
    return false;
}

/* ================================================================ règles */
/* développe le premier « :is(a, b) » ou « :where(a, b) » en autant de sélecteurs (16 au plus) */
static void developper(const char *st, const char *fin, char out[16][256], int *n, int profondeur) {
    const char *is = 0; int saut = 0;
    for (const char *p = st; p < fin && !is; p++) {
        if (fin - p > 4 && !memcmp(p, ":is(", 4)) { is = p; saut = 4; }
        else if (fin - p > 7 && !memcmp(p, ":where(", 7)) { is = p; saut = 7; }
    }
    if (!is) {
        int l = (int)(fin - st);
        if (*n < 16 && l < 255) { memcpy(out[*n], st, l); out[*n][l] = 0; (*n)++; }
        return;
    }
    const char *a = is + saut, *q = a; int d = 0;
    while (q < fin && (d || *q != ')')) { if (*q == '(') d++; else if (*q == ')') d--; q++; }
    if (q >= fin || profondeur > 2) return;
    while (a < q) {
        const char *b = a; int dd = 0;
        while (b < q && (dd || *b != ',')) { if (*b == '(') dd++; else if (*b == ')') dd--; b++; }
        const char *x = a, *y = b;
        while (x < y && is_ws(*x)) x++;
        while (y > x && is_ws(y[-1])) y--;
        char t[256];
        int n1 = (int)(is - st), n2 = (int)(y - x), n3 = (int)(fin - q - 1);
        if (n1 + n2 + n3 < 255) {
            memcpy(t, st, n1); memcpy(t + n1, x, n2); memcpy(t + n1 + n2, q + 1, n3);
            developper(t, t + n1 + n2 + n3, out, n, profondeur + 1);
        }
        a = b + 1;
    }
}

static void add_rule(css_sheet_t *s, const char *sp, const char *se, const char *bp, const char *be, int origin, int mn, int mx) {
    comp_t c[8];
    struct { int comp; int nc; uint32_t spec, key; } tmp[32];
    int ntmp = 0; bool rootlike = false;
    const int comp0 = s->ncomps;
    const char *p = sp;
    while (p < se) {
        const char *st = p; int d = 0;
        while (p < se && (d || *p != ',')) { if (*p == '(') d++; else if (*p == ')') d--; else if (*p == '"' || *p == '\'') { p = skip_str(p, se); continue; } p++; }
        static char alt[16][256];
        int na = 0;
        bool a_is = false;
        for (const char *q = st; q + 4 < p; q++) if (!memcmp(q, ":is(", 4) || (q + 7 < p && !memcmp(q, ":where(", 7))) a_is = true;
        if (a_is) developper(st, p, alt, &na, 0);
        for (int k = 0; k < (a_is ? na : 1); k++) {
            const char *a = a_is ? alt[k] : st, *z = a_is ? alt[k] + strlen(alt[k]) : p;
            int nc; uint32_t spec; bool rl;
            if (ntmp < 32 && parse_selector(s, a, z, c, &nc, &spec, &rl)) {
                for (int i = 0; i < nc; i++) { GROW(s->comps, s->ncomps, s->ccomps, comp_t); s->comps[s->ncomps++] = c[i]; }
                tmp[ntmp].comp = s->ncomps - nc; tmp[ntmp].nc = nc; tmp[ntmp].spec = spec; tmp[ntmp].key = sel_key(s, &c[nc - 1]);
                ntmp++;
                if (rl) rootlike = true;
            }
        }
        if (p < se) p++;
    }
    if (!ntmp) { s->ncomps = comp0; return; }
    dbuf_t b = { s->decls, s->ndecls, s->cdecls };
    int first = b.n;
    parse_decls(s, &b, bp, be, rootlike);
    s->decls = b.d; s->ndecls = b.n; s->cdecls = b.cap;
    if (b.n == first) { s->ncomps = comp0; return; }
    GROW(s->rules, s->nrules, s->crules, rule_t);
    rule_t *r = &s->rules[s->nrules];
    r->first = first; r->n = b.n - first; r->origin = origin;
    r->minw = mn > 32000 ? 32000 : mn; r->maxw = mx > 32000 ? 32000 : mx;
    for (int i = 0; i < ntmp; i++) {
        GROW(s->sels, s->nsels, s->csels, sel_t);
        sel_t *sl = &s->sels[s->nsels];
        sl->rule = s->nrules; sl->comp = tmp[i].comp; sl->ncomp = tmp[i].nc; sl->spec = tmp[i].spec; sl->key = tmp[i].key;
        if (sl->key) { sl->next = s->bucket[sl->key & (NB - 1)]; s->bucket[sl->key & (NB - 1)] = s->nsels; }
        else { sl->next = s->universal; s->universal = s->nsels; }
        s->nsels++;
    }
    s->nrules++;
}

static void parse_rules(css_sheet_t *s, const char *p, const char *e, int origin, int mn, int mx) {
    while (p < e) {
        p = skip_ws(p, e);
        if (p >= e) break;
        if (*p == '}' || *p == ';') { p++; continue; }
        if (e - p >= 4 && !memcmp(p, "<!--", 4)) { p += 4; continue; }
        if (e - p >= 3 && !memcmp(p, "-->", 3)) { p += 3; continue; }
        const char *st = p;
        while (p < e && *p != '{' && *p != ';') { if (*p == '"' || *p == '\'') { p = skip_str(p, e); continue; } p++; }
        if (p >= e) break;
        if (*p == ';') { p++; continue; }                          /* @import, @charset… */
        const char *pe = p;
        const char *body = p + 1;
        const char *be = match_brace(body, e);
        p = be < e ? be + 1 : e;
        if (*st == '@') {
            const char *q = st + 1; char kw[32];
            int l = read_ident(&q, pe, kw, sizeof kw);
            if (kw_eq(kw, l, "media")) {
                int a, z;
                if (media_eval(q, pe, &a, &z)) parse_rules(s, body, be, origin, a > mn ? a : mn, z < mx ? z : mx);
            } else if (kw_eq(kw, l, "supports") || kw_eq(kw, l, "layer") || kw_eq(kw, l, "document") || kw_eq(kw, l, "scope")) {
                if (!kw_has(q, (int)(pe - q), "not ")) parse_rules(s, body, be, origin, mn, mx);
            }
            continue;                                              /* @font-face, @keyframes… ignorés */
        }
        add_rule(s, st, pe, body, be, origin, mn, mx);
    }
}

/* ================================================================ feuille par défaut */
static const char ua_css[] =
    "details:not([open])>:not(summary){display:none}[popover]:not([open]){display:none}"
    "html,body,div,p,h1,h2,h3,h4,h5,h6,ul,ol,dl,dt,dd,pre,blockquote,section,article,header,footer,nav,main,aside,"
    "form,fieldset,figure,figcaption,address,center,hr,details,summary,legend,menu,hgroup,search,noscript,caption,"
    "thead,tbody,tfoot,optgroup,picture{display:block}"
    "li{display:list-item}"
    "table{display:table}"
    "tr{display:table-row}"
    "td,th{display:table-cell}"
    "button,input,select,textarea,img,video{display:inline-block}"
    "head,script,style,template,title,meta,link,base,datalist,noembed,noframes,param,rp,option,dialog,iframe,"
    "object,embed,canvas,map,area,source,track{display:none}"
    "h1{font-size:2em;font-weight:bold}"
    "h2{font-size:1.5em;font-weight:bold}"
    "h3{font-size:1.17em;font-weight:bold}"
    "h4{font-weight:bold}"
    "h5{font-size:.83em;font-weight:bold}"
    "h6{font-size:.67em;font-weight:bold}"
    "b,strong,th,dt,summary{font-weight:bold}"
    "small,sub,sup{font-size:.83em}"
    "code,kbd,samp,tt,pre{font-family:monospace}"
    "pre{white-space:pre}"
    "center{text-align:center}"
    "table{text-align:left}"
    "ul,ol,menu{padding-left:26px}"
    "blockquote,figure{margin-left:26px;margin-right:26px}"
    "dd{margin-left:24px}";

css_sheet_t *css_new(void) {
    css_sheet_t *s = kmalloc(sizeof *s);
    memset(s, 0, sizeof *s);
    for (int i = 0; i < NB; i++) s->bucket[i] = -1;
    s->universal = -1;
    parse_rules(s, ua_css, ua_css + sizeof ua_css - 1, 0, 0, 32000);
    return s;
}

void css_free(css_sheet_t *s) {
    if (!s) return;
    if (s->rules) kfree(s->rules);
    if (s->decls) kfree(s->decls);
    if (s->sels) kfree(s->sels);
    if (s->comps) kfree(s->comps);
    if (s->conds) kfree(s->conds);
    if (s->vars) kfree(s->vars);
    if (s->pool) kfree(s->pool);
    kfree(s);
}

void css_parse(css_sheet_t *s, const char *src, int len) {
    if (s && src && len > 0) parse_rules(s, src, src + len, 1, 0, 32000);
}

int css_rule_count(const css_sheet_t *s) { return s ? s->nrules : 0; }

/* ================================================================ calcul du style */
void css_node(css_node_t *n, const char *tag, const char *id, const char *classes) {
    memset(n, 0, sizeof *n);
    n->tag = hname(tag, strlen(tag), K_TAG, true);
    if (id && *id) n->id = hname(id, strlen(id), K_ID, false);
    if (classes) {
        const char *p = classes;
        while (*p && n->ncls < CSS_MAX_CLASSES) {
            while (*p && is_ws(*p)) p++;
            const char *s = p;
            while (*p && !is_ws(*p)) p++;
            if (p > s) n->cls[n->ncls++] = hname(s, (int)(p - s), K_CLS, false);
        }
    }
}

void css_node_attrs(css_node_t *n, const char *attrs, int len) { n->attrs = attrs; n->attrs_len = len; }

void css_root_style(css_style_t *st, uint32_t color) {
    memset(st, 0, sizeof *st);
    st->color = color; st->font_px = 16; st->weight = 400;
    st->display = CSS_D_BLOCK; st->width = st->max_width = -1;
}

/* cherche l'attribut « nom » ; renvoie sa valeur (longueur dans *vl), ou 0 s'il est absent */
static const char *attribut(const css_node_t *n, const char *nom, int *vl) {
    const char *p = n->attrs, *e = p + n->attrs_len;
    int nl = strlen(nom);
    while (p && p < e) {
        while (p < e && (is_ws(*p) || *p == '/')) p++;
        const char *a = p;
        while (p < e && *p != '=' && !is_ws(*p) && *p != '/' && *p != '>') p++;
        int l = (int)(p - a);
        const char *v = p; int lv = 0;
        while (p < e && is_ws(*p)) p++;
        if (p < e && *p == '=') {
            p++;
            while (p < e && is_ws(*p)) p++;
            if (p < e && (*p == '"' || *p == '\'')) {
                char q = *p++; v = p;
                while (p < e && *p != q) p++;
                lv = (int)(p - v);
                if (p < e) p++;
            } else {
                v = p;
                while (p < e && !is_ws(*p) && *p != '>') p++;
                lv = (int)(p - v);
            }
        }
        if (l == nl && kw_eq(a, l, nom)) { *vl = lv; return v; }
        if (p == a) p++;
    }
    return 0;
}

static bool cond_match(const css_sheet_t *s, const cond_t *c, const css_node_t *n) {
    if (c->type == C_TAG) return n->tag == c->h;
    if (c->type == C_ID) return n->id == c->h;
    if (c->type == C_CLS) {
        for (int i = 0; i < n->ncls; i++) if (n->cls[i] == c->h) return true;
        return false;
    }
    int vl = 0;
    const char *v = attribut(n, s->pool + c->nom, &vl);
    if (!v) return false;
    if (!c->op) return true;
    const char *x = s->pool + c->val;
    int xl = strlen(x);
    if (c->op == '=') return vl == xl && !memcmp(v, x, xl);
    if (!xl || xl > vl) return false;
    if (c->op == '^') return !memcmp(v, x, xl);
    if (c->op == '$') return !memcmp(v + vl - xl, x, xl);
    if (c->op == '|') return !memcmp(v, x, xl) && (vl == xl || v[xl] == '-');
    for (int i = 0; i + xl <= vl; i++) {
        if (memcmp(v + i, x, xl)) continue;
        if (c->op == '*') return true;
        if ((!i || is_ws(v[i - 1])) && (i + xl == vl || is_ws(v[i + xl]))) return true;   /* ~= : un mot entier */
    }
    return false;
}

static bool comp_match(const css_sheet_t *s, const comp_t *c, const css_node_t *n) {
    if (c->tag && c->tag != n->tag) return false;
    if (c->id && c->id != n->id) return false;
    for (int i = 0; i < c->ncls; i++) {
        int j = 0;
        while (j < n->ncls && n->cls[j] != c->cls[i]) j++;
        if (j == n->ncls) return false;
    }
    for (int i = 0; i < c->ncond; i++) {
        const cond_t *k = &s->conds[c->cond0 + i];
        if (cond_match(s, k, n) == (bool)k->neg) return false;
    }
    return true;
}

/* Le sélecteur c[0..dernier] correspond-il au nœud k et à ses ancêtres ? On va de droite à gauche en prenant
 * à chaque « descendant » l'ancêtre le plus proche ; si un « enfant direct » échoue ensuite, il suffit de
 * reprendre la dernière recherche de descendant plus haut. Essayer toutes les combinaisons, comme une
 * récursion naïve, fige la machine sur les grands sites (des milliers de règles, des pages très imbriquées). */
static bool sel_match(const css_sheet_t *s, const comp_t *c, int dernier, const css_node_t *stack, int k) {
    if (!comp_match(s, &c[dernier], &stack[k])) return false;
    int i = dernier, repr_i = -1, repr_k = 0;
    while (i > 0) {
        if (c[i].comb == '>') {
            if (k > 0 && comp_match(s, &c[i - 1], &stack[k - 1])) { i--; k--; continue; }
            if (repr_i < 0) return false;
            i = repr_i; k = repr_k;                       /* on cherchera un ancêtre plus éloigné */
        }
        int j = k - 1;
        while (j >= 0 && !comp_match(s, &c[i - 1], &stack[j])) j--;
        if (j < 0) return false;
        repr_i = i; repr_k = j;
        i--; k = j;
    }
    return true;
}

typedef struct { uint64_t pr; const decl_t *d; } best_t;

static void consider(best_t *best, const decl_t *d, int n, uint64_t base) {
    for (int i = 0; i < n; i++) {
        uint64_t pr = base | (uint64_t)d[i].imp << 62;
        if (pr >= best[d[i].prop].pr || !best[d[i].prop].d) { best[d[i].prop].pr = pr; best[d[i].prop].d = &d[i]; }
    }
}

static void consider_list(const css_sheet_t *s, int head, uint32_t key, const css_node_t *stack, int depth, int vw, best_t *best) {
    for (int i = head; i >= 0; i = s->sels[i].next) {
        const sel_t *sl = &s->sels[i];
        if (sl->key != key) continue;
        const rule_t *r = &s->rules[sl->rule];
        if (vw < r->minw || vw > r->maxw) continue;
        if (!sel_match(s, s->comps + sl->comp, sl->ncomp - 1, stack, depth)) continue;
        consider(best, s->decls + r->first, r->n, (uint64_t)r->origin << 61 | (uint64_t)sl->spec << 32 | (uint32_t)sl->rule);
    }
}

static int to_px(const decl_t *d, int font_px, int container_w, int vw);

/* une piste de grille : longueur en pixels, ou part « fr » (auto, min-content… valent 1 part) */
static void piste(const char *p, int n, int font_px, int W, int vw, int *px, int *fr) {
    *px = 0; *fr = 0;
    while (n && is_ws(*p)) { p++; n--; }
    if (n > 7 && kw_eq(p, 7, "minmax(")) {                        /* minmax(min, max) : le max décide */
        const char *q = p + 7, *e = p + n - 1;
        const char *v = q; int d = 0;
        while (v < e && (d || *v != ',')) { if (*v == '(') d++; else if (*v == ')') d--; v++; }
        if (v < e) { piste(v + 1, (int)(e - v - 1), font_px, W, vw, px, fr); if (!*px && !*fr) *fr = 100; return; }
    }
    if (n > 2 && kw_eq(p + n - 2, 2, "fr")) {
        int v = 0, dec = 0, point = 0;
        for (int i = 0; i < n - 2; i++) {
            if (p[i] == '.') point = 1;
            else if (p[i] >= '0' && p[i] <= '9' && dec < 2) { v = v * 10 + p[i] - '0'; if (point) dec++; }
        }
        while (dec++ < 2) v *= 10;
        *fr = v ? v : 100;
        return;
    }
    int32_t x; uint8_t u;
    if (parse_len(p, n, &x, &u) && u != U_AUTO) {
        decl_t d = { 0, 0, u, 0, x };
        *px = to_px(&d, font_px, W, vw);
        if (*px > 0) return;
    }
    *fr = 100;
}

/* « 200px 1fr », « repeat(3, 1fr) », « repeat(auto-fill, minmax(220px, 1fr)) » */
static void pistes(const char *v, css_style_t *st, int W, int vw) {
    const char *w[8]; int wl[8];
    int n = strlen(v), k = split_words(v, n, w, wl, 8);
    st->grid_n = 0;
    for (int i = 0; i < k && st->grid_n < CSS_MAX_COLS; i++) {
        if (w[i][0] == '[') continue;                             /* nom de ligne */
        if (wl[i] > 8 && kw_eq(w[i], 7, "repeat(")) {
            const char *a = w[i] + 7, *e = w[i] + wl[i] - 1, *c = a;
            while (c < e && *c != ',') c++;
            if (c >= e) continue;
            const char *r = c + 1; while (r < e && is_ws(*r)) r++;
            int fois = 0;
            if (kw_has(a, (int)(c - a), "auto-fi")) {             /* autant que la place le permet */
                const char *m = r; int min = 0;
                if (e - r > 7 && kw_eq(r, 7, "minmax(")) m = r + 7;
                const char *me = m; while (me < e && *me != ',' && *me != ')') me++;
                int fr;
                piste(m, (int)(me - m), st->font_px, W, vw, &min, &fr);
                if (min < 60) min = 200;
                fois = (W + st->gap) / (min + st->gap);
                if (fois < 1) fois = 1;
                for (int j = 0; j < fois && st->grid_n < CSS_MAX_COLS; j++) {
                    st->grid_px[st->grid_n] = 0; st->grid_fr[st->grid_n] = 100; st->grid_n++;
                }
                continue;
            }
            for (const char *q = a; q < c; q++) if (*q >= '0' && *q <= '9') fois = fois * 10 + *q - '0';
            const char *w2[6]; int wl2[6];
            int k2 = split_words(r, (int)(e - r), w2, wl2, 6);
            for (int j = 0; j < fois && j < CSS_MAX_COLS; j++)
                for (int m = 0; m < k2 && st->grid_n < CSS_MAX_COLS; m++) {
                    piste(w2[m], wl2[m], st->font_px, W, vw, &st->grid_px[st->grid_n], &st->grid_fr[st->grid_n]);
                    st->grid_n++;
                }
            continue;
        }
        piste(w[i], wl[i], st->font_px, W, vw, &st->grid_px[st->grid_n], &st->grid_fr[st->grid_n]);
        st->grid_n++;
    }
}

static int to_px(const decl_t *d, int font_px, int container_w, int vw) {
    switch (d->unit) {
    case U_PX: return d->v / 100;
    case U_EM: return d->v * font_px / 100;
    case U_REM: return d->v * 16 / 100;
    case U_PCT: return (int)((int64_t)d->v * container_w / 10000);
    case U_VW: return (int)((int64_t)d->v * vw / 10000);
    case U_VH: return d->v * 6;                     /* hauteur de fenêtre supposée : 600 px */
    }
    return 0;
}

void css_compute(const css_sheet_t *s, const css_node_t *stack, int depth, const char *inline_style,
                 const css_style_t *parent, int container_w, int viewport_w, css_style_t *out) {
    const css_node_t *n = &stack[depth];
    /* héritage */
    memset(out, 0, sizeof *out);
    out->color = parent->color; out->font_px = parent->font_px; out->weight = parent->weight; out->align = parent->align;
    out->mono = parent->mono; out->list_none = parent->list_none; out->pre = parent->pre; out->upper = parent->upper;
    out->invisible = parent->invisible;
    out->display = CSS_D_INLINE; out->width = out->max_width = -1;

    best_t best[P_COUNT];
    memset(best, 0, sizeof best);
    if (n->tag) consider_list(s, s->bucket[n->tag & (NB - 1)], n->tag, stack, depth, viewport_w, best);
    if (n->id) consider_list(s, s->bucket[n->id & (NB - 1)], n->id, stack, depth, viewport_w, best);
    for (int i = 0; i < n->ncls; i++) {
        bool dup = false;
        for (int j = 0; j < i; j++) if (n->cls[j] == n->cls[i]) dup = true;
        if (!dup) consider_list(s, s->bucket[n->cls[i] & (NB - 1)], n->cls[i], stack, depth, viewport_w, best);
    }
    /* règles « [attribut] » : seulement celles des attributs présents */
    for (const char *p = n->attrs, *e = p + n->attrs_len; p && p < e;) {
        while (p < e && (is_ws(*p) || *p == '/')) p++;
        const char *a = p;
        while (p < e && *p != '=' && !is_ws(*p) && *p != '/' && *p != '>') p++;
        if (p > a) {
            uint32_t h = hname(a, (int)(p - a), K_ATT, true);
            consider_list(s, s->bucket[h & (NB - 1)], h, stack, depth, viewport_w, best);
        }
        while (p < e && is_ws(*p)) p++;
        if (p < e && *p == '=') {
            p++;
            while (p < e && is_ws(*p)) p++;
            if (p < e && (*p == '"' || *p == '\'')) { char q = *p++; while (p < e && *p != q) p++; if (p < e) p++; }
            else while (p < e && !is_ws(*p) && *p != '>') p++;
        }
        if (p == a && p < e) p++;
    }
    consider_list(s, s->universal, 0, stack, depth, viewport_w, best);
    dbuf_t ib = { 0, 0, 0 };
    if (inline_style && *inline_style) {
        /* les var() de style="" utilisent les variables de la feuille (rien n'y est ajouté : rootlike = faux) */
        parse_decls((css_sheet_t *)s, &ib, inline_style, inline_style + strlen(inline_style), false);
        consider(best, ib.d, ib.n, (uint64_t)1 << 61 | (uint64_t)0xFFFFF << 32 | 0xFFFFFFFFu);
    }

    const decl_t *d;
    #define GET(p) ((d = best[p].d) != 0)
    if (GET(P_FSIZE)) {
        int px = d->unit == U_EM ? d->v * parent->font_px / 100 : d->unit == U_PCT ? d->v * parent->font_px / 10000
               : d->unit == U_INHERIT ? parent->font_px : to_px(d, parent->font_px, container_w, viewport_w);
        if (px > 0) out->font_px = px > 96 ? 96 : px;
    }
    int fp = out->font_px;
    if (GET(P_COLOR)) { out->color = d->unit == U_INHERIT ? parent->color : (uint32_t)d->v; out->color_set = best[P_COLOR].pr >> 61 & 1; }
    if (GET(P_BG)) out->bg = d->unit == U_INHERIT ? out->color : (uint32_t)d->v;
    if (GET(P_DISPLAY)) out->display = d->v;
    if (GET(P_FWEIGHT)) out->weight = d->v;
    if (GET(P_MONO)) out->mono = d->v;
    if (GET(P_ALIGN)) out->align = d->unit == U_INHERIT ? parent->align : d->v;
    for (int i = 0; i < 4; i++) {
        if (GET(P_MT + i)) {
            out->m_set[i] = true;
            if (d->unit == U_AUTO) out->m_auto[i] = true;
            else out->m[i] = to_px(d, fp, container_w, viewport_w);
        }
        if (GET(P_PT + i) && d->unit != U_AUTO) out->p[i] = to_px(d, fp, container_w, viewport_w);
        if (out->p[i] < 0) out->p[i] = 0;
    }
    if (GET(P_WIDTH) && d->unit != U_AUTO && d->unit != U_INHERIT) out->width = to_px(d, fp, container_w, viewport_w);
    if (GET(P_MAXW) && d->unit != U_AUTO && d->unit != U_INHERIT) out->max_width = to_px(d, fp, container_w, viewport_w);
    if (GET(P_LIST)) out->list_none = d->v;
    if (GET(P_DECO)) out->no_underline = d->v;
    if (GET(P_VIS)) out->invisible = d->v;
    if (GET(P_WS)) out->pre = d->v;
    if (GET(P_TT)) out->upper = d->v;
    if (GET(P_FLEXDIR)) out->flex_col = d->v;
    if (GET(P_FLEXWRAP)) out->flex_wrap = d->v;
    if (GET(P_GAP) && d->unit != U_AUTO) { int g = to_px(d, fp, container_w, viewport_w); out->gap = g < 0 ? 0 : g > 64 ? 64 : g; }
    if (GET(P_GROW)) out->grow = d->v;
    out->basis = -1;
    if (GET(P_BASIS) && d->unit != U_AUTO && d->unit != U_INHERIT) out->basis = to_px(d, fp, container_w, viewport_w);
    if (GET(P_SPAN)) out->toute_la_largeur = d->v;
    if (GET(P_POS)) out->hors_flux = d->v != 0;
    if (out->display == CSS_D_GRID && GET(P_GRIDCOLS)) pistes(s->pool + d->v, out, out->width > 0 ? out->width : container_w, viewport_w);
    if (GET(P_RADIUS)) out->radius = to_px(d, fp, container_w, viewport_w);
    if (out->display == CSS_D_NONE) out->hide = true;
    /* texte réservé aux lecteurs d'écran (« sr-only », « visually-hidden »…) */
    int pos = GET(P_POS) ? d->v : 0;
    if (pos == 1 || pos == 2) {
        bool clip = GET(P_CLIP) && d->v;
        int w = GET(P_WIDTH) ? to_px(d, fp, container_w, viewport_w) : 100;
        int h = GET(P_HEIGHT) ? to_px(d, fp, container_w, viewport_w) : 100;
        int l = GET(P_LEFT) ? to_px(d, fp, container_w, viewport_w) : 0;
        int t = GET(P_TOP) ? to_px(d, fp, container_w, viewport_w) : 0;
        if (clip || (w <= 1 && h <= 1) || l <= -500 || t <= -500) out->hide = true;
    }
    if (GET(P_HEIGHT) && d->unit != U_AUTO && to_px(d, fp, container_w, viewport_w) == 0 && GET(P_OVERFLOW) && d->v) out->hide = true;
    if (ib.d) kfree(ib.d);
}
