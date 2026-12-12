/* Tests du moteur CSS de BTOS sur PC : sh tests/css/lancer.sh */
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include "css.h"

static int fails = 0, total = 0;
#define CHECK(c, ...) do { total++; if (!(c)) { fails++; printf("ÉCHEC ligne %d : ", __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

/* calcule le style du dernier élément d'une chaîne « html body div.a#b p » */
static css_style_t style_of(css_sheet_t *s, const char *path, const char *inl, int vw) {
    css_node_t st[16]; css_style_t sty[16]; int n = 0;
    css_style_t root; css_root_style(&root, 0xFF141828);
    char buf[256]; strncpy(buf, path, sizeof buf - 1); buf[255] = 0;
    char *toks[16]; int nt = 0;
    for (char *tok = strtok(buf, " "); tok && nt < 16; tok = strtok(0, " ")) toks[nt++] = tok;
    for (; n < nt; n++) {
        char tag[32] = "", id[32] = "", cls[128] = "";
        char *p = toks[n]; int k = 0;
        while (*p && *p != '.' && *p != '#') tag[k++] = *p++;
        tag[k] = 0;
        while (*p) {
            char t = *p++; char nm[64]; int m = 0;
            while (*p && (t == '.' ? *p != '.' : 1) && *p != '#') nm[m++] = *p++;
            nm[m] = 0;
            if (t == '#') strcpy(id, nm); else { if (cls[0]) strcat(cls, " "); strcat(cls, nm); }
        }
        css_node(&st[n], tag, id, cls);
        css_compute(s, st, n, n == nt - 1 ? inl : 0, n ? &sty[n - 1] : &root, 800, vw, &sty[n]);
    }
    return sty[n - 1];
}

/* sélecteurs d'attribut, :not(), :is(), <details> replié */
static void essais_attributs(void) {
    css_sheet_t *s = css_new();
    const char *f = "[slot=dropdown]{display:none} a[href^=\"https\"]{color:#ff0000} p:not(.vu){display:none}"
                    "x-menu:not([ouvert],:focus-within) li{display:none} :is(h2,h3).rouge{color:#00ff00}"
                    "b[data-t~=gras]{color:#0000ff} :root[data-theme=dark]{--fond:#000000} i:not(:hover){color:#123456}";
    css_parse(s, f, strlen(f));
    css_node_t st[4]; css_style_t root, o[4];
    css_root_style(&root, 0xFF111111);
    #define NOEUD(i, tag, cls, attrs) do { css_node(&st[i], tag, "", cls); css_node_attrs(&st[i], attrs, strlen(attrs)); \
        css_compute(s, st, i, 0, (i) ? &o[(i) - 1] : &root, 800, 1000, &o[i]); } while (0)
    NOEUD(0, "div", "", " slot=\"dropdown\""); CHECK(o[0].hide, "[slot=dropdown] masque");
    NOEUD(0, "div", "", " slot=\"autre\"");    CHECK(!o[0].hide, "autre valeur non masquée");
    NOEUD(0, "a", "", " href=\"https://x\"");  CHECK(o[0].color == 0xFFFF0000, "[href^=https]");
    NOEUD(0, "a", "", " href=\"http://x\"");   CHECK(o[0].color != 0xFFFF0000, "[href^=https] ne prend pas http");
    NOEUD(0, "p", "", "");                        CHECK(o[0].hide, "p:not(.vu)");
    NOEUD(0, "p", "vu", " class=\"vu\"");      CHECK(!o[0].hide, "p.vu reste visible");
    NOEUD(0, "x-menu", "", ""); NOEUD(1, "li", "", "");        CHECK(o[1].hide, "menu fermé");
    NOEUD(0, "x-menu", "", " ouvert"); NOEUD(1, "li", "", ""); CHECK(!o[1].hide, "menu ouvert");
    NOEUD(0, "h3", "rouge", "");                  CHECK(o[0].color == 0xFF00FF00, ":is(h2,h3)");
    NOEUD(0, "b", "", " data-t=\"un gras\"");  CHECK(o[0].color == 0xFF0000FF, "~= mot");
    NOEUD(0, "b", "", " data-t=\"grasse\"");   CHECK(o[0].color != 0xFF0000FF, "~= pas un morceau");
    NOEUD(0, "i", "", "");                        CHECK(o[0].color == 0xFF123456, ":not(:hover)");
    NOEUD(0, "details", "", ""); NOEUD(1, "ul", "", "");       CHECK(o[1].hide, "details fermé");
    NOEUD(0, "details", "", ""); NOEUD(1, "summary", "", "");  CHECK(!o[1].hide, "summary visible");
    NOEUD(0, "details", "", " open"); NOEUD(1, "ul", "", "");  CHECK(!o[1].hide, "details ouvert");
    NOEUD(0, "div", "", " popover");              CHECK(o[0].hide, "popover replié");
    css_free(s);
}

int main(void) {
    css_sheet_t *s = css_new();
    const char *css =
        ":root{--accent:#3366cc;--pad:12px}"
        "/* commentaire */ body{color:#222;background:#fff;font-family:Arial,sans-serif}"
        ".nav{display:flex;list-style:none;padding:0}"
        ".nav li{display:inline-block}"
        "a{color:var(--accent);text-decoration:none}"
        "#main{max-width:960px;margin:0 auto;padding:var(--pad) 20px}"
        ".hidden,[hidden]{display:none}"
        ".sr-only{position:absolute;width:1px;height:1px;overflow:hidden;clip:rect(0,0,0,0)}"
        "p.note>b{color:rgb(200, 0, 0)}"
        ".btn{background:linear-gradient(#ff8800,#cc6600);border-radius:6px;color:white}"
        "h1{font-size:2.5rem}"
        "@media (max-width:600px){.desk{display:none}}"
        "@media print{body{color:red}}"
        "@media (prefers-color-scheme:dark){body{background:#000}}"
        ".a{color:blue!important}.a{color:green}"
        ".md\\:flex{display:flex}"
        "div:hover{color:red}"
        "@font-face{font-family:x;src:url(a.woff)}"
        ".hsl{color:hsl(120, 100%, 25%)}"
        ".big{font:bold 24px/1.2 \"Courier New\",monospace}";
    css_parse(s, css, strlen(css));

    css_style_t t;
    t = style_of(s, "html body", 0, 1000);
    CHECK(t.color == 0xFF222222, "couleur body %08x", t.color);
    CHECK(t.bg == 0xFFFFFFFF, "fond body %08x", t.bg);
    t = style_of(s, "html body ul.nav", 0, 1000);
    CHECK(t.display == CSS_D_FLEX && t.list_none && t.p[3] == 0, "nav %d %d %d", t.display, t.list_none, t.p[3]);
    t = style_of(s, "html body ul.nav li", 0, 1000);
    CHECK(t.display == CSS_D_INLINE_BLOCK && t.list_none, "li %d", t.display);
    t = style_of(s, "html body a", 0, 1000);
    CHECK(t.color == 0xFF3366CC && t.color_set && t.no_underline, "lien %08x", t.color);
    t = style_of(s, "html body div#main", 0, 1000);
    CHECK(t.max_width == 960 && t.m_auto[1] && t.m_auto[3] && t.p[0] == 12 && t.p[1] == 20, "main %d %d %d", t.max_width, t.p[0], t.p[1]);
    t = style_of(s, "html body div.hidden", 0, 1000);
    CHECK(t.hide, "display:none");
    t = style_of(s, "html body span.sr-only", 0, 1000);
    CHECK(t.hide, "sr-only");
    t = style_of(s, "html body p.note b", 0, 1000);
    CHECK(t.color == 0xFFC80000 && t.weight == 700, "enfant direct %08x %d", t.color, t.weight);
    t = style_of(s, "html body p.note span b", 0, 1000);
    CHECK(t.color == 0xFF222222, "pas enfant direct %08x", t.color);
    t = style_of(s, "html body a.btn", 0, 1000);
    CHECK(t.bg == 0xFFFF8800 && t.radius == 6 && t.color == 0xFFFFFFFF, "bouton %08x %d", t.bg, t.radius);
    t = style_of(s, "html body h1", 0, 1000);
    CHECK(t.font_px == 40 && t.weight == 700, "h1 %d", t.font_px);
    t = style_of(s, "html body h2", 0, 1000);
    CHECK(t.font_px == 24 && t.display == CSS_D_BLOCK, "h2 %d", t.font_px);
    t = style_of(s, "html body div.desk", 0, 1000);
    CHECK(!t.hide, "media large");
    t = style_of(s, "html body div.desk", 0, 500);
    CHECK(t.hide, "media étroit");
    t = style_of(s, "html body", 0, 1000);
    CHECK(t.color == 0xFF222222 && t.bg == 0xFFFFFFFF, "print / sombre ignorés");
    t = style_of(s, "html body div.a", 0, 1000);
    CHECK(t.color == 0xFF0000FF, "!important %08x", t.color);
    t = style_of(s, "html body div.md:flex", 0, 1000);
    CHECK(t.display == CSS_D_FLEX, "échappement \\: %d", t.display);
    t = style_of(s, "html body div", 0, 1000);
    CHECK(t.color == 0xFF222222, ":hover ignoré %08x", t.color);
    t = style_of(s, "html body span.hsl", 0, 1000);
    CHECK(t.color == 0xFF007F00 || t.color == 0xFF008000, "hsl %08x", t.color);
    t = style_of(s, "html body div.big", 0, 1000);
    CHECK(t.font_px == 24 && t.weight == 700 && t.mono, "font raccourci %d %d %d", t.font_px, t.weight, t.mono);
    t = style_of(s, "html body div", "color: #0a0; display:none; margin-left: 2em", 1000);
    CHECK(t.color == 0xFF00AA00 && t.hide && t.m[3] == 32, "style= %08x %d", t.color, t.m[3]);
    t = style_of(s, "html body div", "color: var(--accent)", 1000);
    CHECK(t.color == 0xFF3366CC, "style= avec var() %08x", t.color);
    t = style_of(s, "html body ul li", 0, 1000);
    CHECK(t.display == CSS_D_LIST_ITEM && !t.list_none, "li par défaut");
    t = style_of(s, "html body pre code", 0, 1000);
    CHECK(t.mono && t.pre, "pre");

    essais_attributs();
    printf("%d/%d tests réussis (%d règles)\n", total - fails, total, css_rule_count(s));
    css_free(s);
    return fails != 0;
}
