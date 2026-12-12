/* BTNav : la fenêtre du navigateur de BTOS.
 * Barre latérale à onglets, barre d'outils, accueil, favoris, historique, paramètres, mode sombre,
 * mode lecture, deux pages côte à côte et palette de commandes (Ctrl+K). Tout est dessiné ici ;
 * le contenu des sites est fait par le moteur de page (browser.c). */
#include "wm.h"
#include "vfs.h"
#include "btnav.h"
#include "btnav_logo.h"

#define HOME "btos:accueil"
#define MAX_ONGLETS 10
#define MAX_ZONES 160
#define MAX_FAVS 16
#define MAX_HIST 40
#define CONFIG "/Reglages/btnav.txt"

/* ================================================================ réglages, favoris, historique */
typedef struct { char url[256], titre[96]; } lien_t;
static struct { bool sombre, compact, anime; int accent, fond; } R = { false, false, true, 0, 0 };
static lien_t favs[MAX_FAVS]; static int nfavs;
static lien_t hist[MAX_HIST]; static int nhist;          /* perdu à l'extinction */

static const uint32_t ACCENTS[] = { RGB(92, 108, 245), RGB(150, 84, 220), RGB(14, 148, 130), RGB(216, 76, 116), RGB(214, 112, 20) };
#define NACCENTS 5
static const char *FONDS[] = { "Aurore", "Couchant", "Océan", "Uni" };

static const struct { const char *nom, *url, *lettre; uint32_t fond; } SITES[] = {
    { "Wikipédia",  "https://fr.wikipedia.org",          "W", RGB(61, 63, 74) },
    { "YouTube",    "https://www.youtube.com/",          "Y", RGB(224, 57, 43) },
    { "GitHub",     "https://github.com",                "G", RGB(36, 41, 47) },
    { "Actualités", "https://www.lemonde.fr",            "A", RGB(31, 157, 99) },
    { "Debian",     "https://www.debian.org",            "D", RGB(194, 24, 91) },
    { "DuckDuckGo", "https://lite.duckduckgo.com/lite/", "D", RGB(226, 100, 31) },
    { "FrogFind",   "http://frogfind.com",               "F", RGB(123, 79, 208) },
    { "CERN 1991",  "http://info.cern.ch/hypertext/WWW/TheProject.html", "C", RGB(178, 135, 4) },
};
#define NSITES 8

static void ajouter_lien(lien_t *l, const char *url, const char *titre) {
    memset(l, 0, sizeof *l);
    strncpy(l->url, url, sizeof l->url - 1);
    strncpy(l->titre, titre, sizeof l->titre - 1);
}

static void enregistrer(void) {
    static char t[MAX_FAVS * 360 + 200];
    int n = snprintf(t, sizeof t, "sombre %d\ncompact %d\nanime %d\naccent %d\nfond %d\n", R.sombre, R.compact, R.anime, R.accent, R.fond);
    for (int i = 0; i < nfavs && n < (int)sizeof t - 360; i++) n += snprintf(t + n, sizeof t - n, "favori %s\t%s\n", favs[i].url, favs[i].titre);
    vfs_write(CONFIG, t, n);
}

static void lire_config(void) {
    static bool fait;
    if (fait) return;
    fait = true;
    vfs_file_t *f = vfs_find(CONFIG);
    if (!f) {
        ajouter_lien(&favs[nfavs++], "https://fr.wikipedia.org", "Wikipédia");
        ajouter_lien(&favs[nfavs++], "https://github.com", "GitHub");
        return;
    }
    const char *p = (const char *)f->data, *end = p + f->size;
    while (p < end) {
        const char *e = p; while (e < end && *e != '\n') e++;
        char l[400]; int n = e - p < (int)sizeof l - 1 ? e - p : (int)sizeof l - 1;
        memcpy(l, p, n); l[n] = 0;
        int v = l[0] ? l[strlen(l) - 1] - '0' : 0;
        if (!strncmp(l, "sombre ", 7)) R.sombre = v == 1;
        else if (!strncmp(l, "compact ", 8)) R.compact = v == 1;
        else if (!strncmp(l, "anime ", 6)) R.anime = v == 1;
        else if (!strncmp(l, "accent ", 7) && v >= 0 && v < NACCENTS) R.accent = v;
        else if (!strncmp(l, "fond ", 5) && v >= 0 && v < 4) R.fond = v;
        else if (!strncmp(l, "favori ", 7) && nfavs < MAX_FAVS) {
            char *tab = l + 7; while (*tab && *tab != '\t') tab++;
            if (*tab) { *tab++ = 0; ajouter_lien(&favs[nfavs++], l + 7, tab); }
        }
        p = e + 1;
    }
}

static void noter_visite(const char *url, const char *titre) {
    if (nhist && !strncmp(hist[0].url, url, sizeof hist[0].url - 1)) { ajouter_lien(&hist[0], url, titre); return; }
    int i = 0;
    while (i < nhist && strncmp(hist[i].url, url, sizeof hist[i].url - 1)) i++;
    if (i == nhist) { if (nhist < MAX_HIST) nhist++; else i = MAX_HIST - 1; }
    for (; i > 0; i--) hist[i] = hist[i - 1];
    ajouter_lien(&hist[0], url, titre);
}

static int favori_de(const char *url) {
    for (int i = 0; i < nfavs; i++) if (!strncmp(favs[i].url, url, sizeof favs[i].url - 1)) return i;
    return -1;
}

/* ================================================================ la fenêtre */
enum { A_RIEN, A_NOUVEL, A_ONGLET, A_FERMER, A_VUE, A_BARRE, A_PREC, A_SUIV, A_RECHARGER, A_ACCUEIL, A_ADRESSE, A_ETOILE,
       A_LECTURE, A_DEUX, A_CONCENTRE, A_THEME, A_PANNEAU, A_LIEN_SITE, A_LIEN_HIST, A_LIEN_FAV, A_OTER_FAV, A_CHERCHER,
       A_CASE, A_SOMBRE, A_COMPACT, A_ACCENT, A_FOND, A_ANIME, A_VIDER, A_PALETTE, A_VOILE };
typedef struct { rect_t r; int action, arg, cote; } zone_t;

typedef struct coque {
    window_t *w;
    browser_t *onglet[MAX_ONGLETS]; int n;
    int vu[2], actif;                  /* onglet montré à gauche et à droite ; côté qui a la main */
    bool deux, concentre;
    char addr[512]; int addr_n; bool addr_saisie, addr_neuve;
    char quete[200]; int quete_n;      /* recherche tapée sur l'accueil */
    zone_t zone[MAX_ZONES]; int nzones;
    zone_t survol;
    rect_t page[2];                    /* zone des pages, pour la souris */
    bool palette; char q[120]; int qn, choix;
    bool accueil_visible;
    struct coque *suivant;
} coque_t;
static coque_t *coques;

typedef struct { uint32_t fond, panneau, carte, solide, texte, doux, ligne; } theme_t;
static const theme_t CLAIR = { RGB(232, 234, 248), RGB(244, 245, 253), RGB(255, 255, 255), RGB(255, 255, 255),
                               RGB(22, 25, 48), RGB(100, 106, 140), RGBA(90, 100, 160, 40) };
static const theme_t NUIT  = { RGB(13, 15, 28), RGB(24, 27, 48), RGB(34, 38, 66), RGB(27, 30, 53),
                               RGB(238, 240, 255), RGB(154, 161, 200), RGBA(160, 170, 255, 40) };
#define TH (R.sombre ? &NUIT : &CLAIR)
#define ACC (ACCENTS[R.accent])
#define BLANC RGB(255, 255, 255)

static bool dans(rect_t r, int x, int y) { return x >= r.x && y >= r.y && x < r.x + r.w && y < r.y + r.h; }
static browser_t *courant(coque_t *c) { return c->onglet[c->vu[c->actif]]; }

static void zone(coque_t *c, rect_t r, int action, int arg, int cote) {
    if (c->nzones < MAX_ZONES) c->zone[c->nzones++] = (zone_t){ r, action, arg, cote };
}
static bool survole(coque_t *c, int action, int arg) { return c->survol.action == action && c->survol.arg == arg; }

/* texte coupé (avec « ... ») pour tenir dans la largeur voulue */
static void texte_borne(surface_t *s, const font_t *f, int x, int y, int max, const char *t, uint32_t col) {
    if (max < 12) return;
    char m[200];
    strncpy(m, t, sizeof m - 4); m[sizeof m - 4] = 0;
    if (text_width(f, m) > max) {
        int n = strlen(m);
        do {
            do n--; while (n > 0 && ((uint8_t)m[n] & 0xC0) == 0x80);
            strcpy(m + n, "...");
        } while (n > 0 && text_width(f, m) > max);
    }
    draw_text(s, f, x, y, m, col);
}

static int milieu(rect_t r, const font_t *f) { return r.y + (r.h - f->height) / 2; }

/* première lettre (UTF-8) en majuscule */
static void initiale(const char *t, char *out) {
    int n = 1;
    out[0] = *t ? *t : '?';
    if ((uint8_t)*t >= 0xC0) while (((uint8_t)t[n] & 0xC0) == 0x80 && n < 3) { out[n] = t[n]; n++; }
    else if (out[0] >= 'a' && out[0] <= 'z') out[0] -= 32;
    out[n] = 0;
}

/* ---------- dessins ---------- */
static float racine(float v) { float r; __asm__("fsqrt" : "=t"(r) : "0"(v)); return r; }
static float sinus(float v)  { float r; __asm__("fsin" : "=t"(r) : "0"(v)); return r; }
#define RAD(d) ((d) * 3.14159265f / 180.0f)

/* grands chiffres de l'horloge : des traits lissés, sur une grille de 10 x 18 */
typedef struct { float x, y; } pt_t;
static pt_t trait[96][2]; static int ntraits;
static void ligne(float x0, float y0, float x1, float y1) {
    if (ntraits < 96) { trait[ntraits][0] = (pt_t){ x0, y0 }; trait[ntraits][1] = (pt_t){ x1, y1 }; ntraits++; }
}
static void arc(float cx, float cy, float rx, float ry, int a0, int a1) {
    float px = cx + rx * sinus(RAD(a0) + 1.5707963f), py = cy + ry * sinus(RAD(a0));
    for (int a = a0 + 15; ; a += 15) {
        int d = a < a1 ? a : a1;
        float x = cx + rx * sinus(RAD(d) + 1.5707963f), y = cy + ry * sinus(RAD(d));
        ligne(px, py, x, y);
        px = x; py = y;
        if (d == a1) break;
    }
}
static void formes(int ch) {
    ntraits = 0;
    switch (ch) {
    case '0': arc(5, 9, 4.5f, 8.5f, 0, 360); break;
    case '1': ligne(2.2f, 4.2f, 6.2f, .5f); ligne(6.2f, .5f, 6.2f, 17.5f); break;
    case '2': arc(5, 5, 4.5f, 4.5f, 180, 390); ligne(8.9f, 7.25f, .6f, 17.5f); ligne(.6f, 17.5f, 9.6f, 17.5f); break;
    case '3': arc(5, 4.7f, 4, 4.2f, 200, 450); arc(5, 13.2f, 4.5f, 4.3f, 270, 520); break;
    case '4': ligne(7, 17.5f, 7, .5f); ligne(7, .5f, .5f, 12); ligne(.5f, 12, 9.8f, 12); break;
    case '5': ligne(8.6f, .5f, 1.9f, .5f); ligne(1.9f, .5f, 1.5f, 8.1f); arc(4.8f, 12, 4.7f, 5.5f, 225, 510); break;
    case '6': arc(5, 12.3f, 4.5f, 5.2f, 0, 360); arc(8.5f, 12.3f, 8, 11.8f, 180, 270); break;
    case '7': ligne(.5f, .5f, 9.5f, .5f); ligne(9.5f, .5f, 3.5f, 17.5f); break;
    case '8': arc(5, 4.7f, 3.8f, 4.2f, 0, 360); arc(5, 13.2f, 4.5f, 4.3f, 0, 360); break;
    case '9': arc(5, 5.7f, 4.5f, 5.2f, 0, 360); arc(1.5f, 5.7f, 8, 11.8f, 0, 90); break;
    case ':': arc(5, 6, .2f, .2f, 0, 360); arc(5, 13, .2f, .2f, 0, 360); break;
    }
}
static void chiffre(surface_t *s, int x, int y, int h, int ch, uint32_t col) {
    formes(ch);
    float u = h / 18.0f, ep = h / 13.0f;
    for (int j = -3; j < h + 3; j++)
        for (int i = -3; i < (int)(10 * u) + 3; i++) {
            float px = (i + .5f) / u, py = (j + .5f) / u, mieux = 1e9f;
            for (int k = 0; k < ntraits; k++) {
                float ax = trait[k][0].x, ay = trait[k][0].y, bx = trait[k][1].x - ax, by = trait[k][1].y - ay;
                float l = bx * bx + by * by, t = l > 0 ? ((px - ax) * bx + (py - ay) * by) / l : 0;
                t = t < 0 ? 0 : t > 1 ? 1 : t;
                float dx = px - ax - t * bx, dy = py - ay - t * by, d = dx * dx + dy * dy;
                if (d < mieux) mieux = d;
            }
            float cov = ep / 2 - racine(mieux) * u + .5f;
            if (cov <= 0) continue;
            if (cov > 1) cov = 1;
            fill_rect(s, x + i, y + j, 1, 1, (col & 0xFFFFFF) | ((uint32_t)(cov * 255) << 24));
        }
}
static void horloge(surface_t *s, int cx, int y, int h, const char *t, uint32_t col) {
    int larg = h * 10 / 18, pas = larg + h / 5, deux = h / 4 + h / 8, total = 4 * pas + deux - h / 5;
    int x = cx - total / 2;
    for (int i = 0; t[i] && i < 5; i++) {
        if (t[i] == ':') { chiffre(s, x + deux / 2 - larg / 2 - h / 10, y, h, ':', col); x += deux; }
        else { chiffre(s, x, y, h, t[i], col); x += pas; }
    }
}

/* le logo, réduit à la largeur voulue (moyenne des pixels) */
static void logo(surface_t *s, int x, int y, int w) {
    int h = w * BTNAV_LOGO_H / BTNAV_LOGO_W;
    for (int j = 0; j < h; j++)
        for (int i = 0; i < w; i++) {
            int x0 = i * BTNAV_LOGO_W / w, x1 = (i + 1) * BTNAV_LOGO_W / w, y0 = j * BTNAV_LOGO_H / h, y1 = (j + 1) * BTNAV_LOGO_H / h;
            if (x1 <= x0) x1 = x0 + 1;
            if (y1 <= y0) y1 = y0 + 1;
            unsigned a = 0, r = 0, g = 0, b = 0, n = 0;
            for (int v = y0; v < y1; v++)
                for (int u = x0; u < x1; u++) {
                    uint32_t p = btnav_logo[v * BTNAV_LOGO_W + u];
                    unsigned pa = p >> 24;
                    a += pa; r += ((p >> 16) & 255) * pa; g += ((p >> 8) & 255) * pa; b += (p & 255) * pa; n++;
                }
            if (!a) continue;
            unsigned cr = r / a, cg = g / a, cb = b / a;
            if (!R.sombre) { cr = cr * 3 / 5; cg = cg * 7 / 10; cb = cb * 9 / 10; }   /* plus soutenu sur fond clair */
            fill_rect(s, x + i, y + j, 1, 1, RGBA(cr, cg, cb, a / n));
        }
}

enum { I_PLUS, I_ETOILE, I_ETOILE_PLEINE, I_HORLOGE, I_ROUE, I_MENU, I_PREC, I_SUIV, I_RECHARGER, I_ACCUEIL, I_LECTURE,
       I_DEUX, I_PLEIN, I_THEME, I_CROIX, I_LOUPE, I_FLECHE, I_CADENAS };
static void trace(surface_t *s, int x0, int y0, int x1, int y1, uint32_t c) {
    draw_line(s, x0, y0, x1, y1, c);
    if ((x1 - x0) * (x1 - x0) > (y1 - y0) * (y1 - y0)) draw_line(s, x0, y0 + 1, x1, y1 + 1, c);
    else draw_line(s, x0 + 1, y0, x1 + 1, y1, c);
}
static void icone(surface_t *s, int cx, int cy, int quoi, uint32_t c) {
    switch (quoi) {
    case I_PLUS: fill_rect(s, cx - 6, cy - 1, 13, 2, c); fill_rect(s, cx - 1, cy - 6, 2, 13, c); break;
    case I_CROIX: trace(s, cx - 4, cy - 4, cx + 3, cy + 3, c); trace(s, cx + 3, cy - 4, cx - 4, cy + 3, c); break;
    case I_MENU: for (int k = -5; k <= 5; k += 5) fill_rect(s, cx - 7, cy + k, 14, 2, c); break;
    case I_PREC: trace(s, cx + 2, cy - 6, cx - 4, cy, c); trace(s, cx - 4, cy, cx + 2, cy + 6, c); break;
    case I_SUIV: trace(s, cx - 3, cy - 6, cx + 3, cy, c); trace(s, cx + 3, cy, cx - 3, cy + 6, c); break;
    case I_FLECHE: fill_rect(s, cx - 6, cy - 1, 12, 2, c); trace(s, cx + 1, cy - 5, cx + 6, cy, c); trace(s, cx + 6, cy, cx + 1, cy + 5, c); break;
    case I_RECHARGER:
        for (int dy = -8; dy <= 8; dy++)
            for (int dx = -8; dx <= 8; dx++) {
                int d = dx * dx + dy * dy;
                if (d >= 30 && d <= 55 && !(dx > 1 && dy < 0)) fill_rect(s, cx + dx, cy + dy, 1, 1, c);
            }
        for (int k = 0; k < 5; k++) fill_rect(s, cx + 1 + k, cy - 10 + k, 1, 9 - 2 * k, c);
        break;
    case I_ACCUEIL:
        for (int k = 0; k < 7; k++) fill_rect(s, cx - k, cy - 7 + k, 2 * k + 1, 1, c);
        fill_rect(s, cx - 5, cy, 4, 7, c); fill_rect(s, cx + 2, cy, 4, 7, c); fill_rect(s, cx - 1, cy, 3, 2, c);
        break;
    case I_ETOILE: case I_ETOILE_PLEINE: {
        static const int px[10] = { 0, 2, 8, 3, 5, 0, -5, -3, -8, -2 }, py[10] = { -8, -3, -2, 2, 7, 4, 7, 2, -2, -3 };
        if (quoi == I_ETOILE_PLEINE)
            for (int y = -8; y <= 7; y++)
                for (int x = -8; x <= 8; x++) {
                    int dedans = 0;
                    for (int i = 0, j = 9; i < 10; j = i++)
                        if ((py[i] > y) != (py[j] > y) && x < (px[j] - px[i]) * (y - py[i]) / (py[j] - py[i]) + px[i]) dedans ^= 1;
                    if (dedans) fill_rect(s, cx + x, cy + y, 1, 1, c);
                }
        for (int i = 0; i < 10; i++) draw_line(s, cx + px[i], cy + py[i], cx + px[(i + 1) % 10], cy + py[(i + 1) % 10], c);
        break;
    }
    case I_HORLOGE:
        stroke_round(s, cx - 7, cy - 7, 15, 15, 7, c); stroke_round(s, cx - 6, cy - 6, 13, 13, 6, c);
        fill_rect(s, cx, cy - 4, 2, 5, c); fill_rect(s, cx, cy, 5, 2, c);
        break;
    case I_ROUE:
        stroke_round(s, cx - 5, cy - 5, 11, 11, 5, c); stroke_round(s, cx - 4, cy - 4, 9, 9, 4, c);
        for (int k = 0; k < 8; k++) {
            int x = cx + (int)(7.0f * sinus(k * 0.7853982f)), y = cy + (int)(7.0f * sinus(k * 0.7853982f + 1.5707963f));
            fill_rect(s, x - 1, y - 1, 3, 3, c);
        }
        break;
    case I_LECTURE: for (int k = 0; k < 4; k++) fill_rect(s, cx - 7, cy - 7 + k * 4, k == 3 ? 9 : 15, 2, c); break;
    case I_DEUX: stroke_round(s, cx - 8, cy - 7, 8, 14, 2, c); stroke_round(s, cx + 1, cy - 7, 8, 14, 2, c); break;
    case I_PLEIN:
        for (int k = 0; k < 4; k++) {
            int sx = k & 1 ? 1 : -1, sy = k & 2 ? 1 : -1;
            fill_rect(s, sx < 0 ? cx - 7 : cx + 3, cy + sy * 6, 5, 2, c);
            fill_rect(s, cx + sx * 7 - (sx > 0), sy < 0 ? cy - 6 : cy + 3, 2, 5, c);
        }
        break;
    case I_THEME:
        stroke_round(s, cx - 7, cy - 7, 15, 15, 7, c);
        for (int y = -7; y <= 7; y++) for (int x = 0; x <= 7; x++) if (x * x + y * y <= 49) fill_rect(s, cx + x, cy + y, 1, 1, c);
        break;
    case I_LOUPE: stroke_round(s, cx - 6, cy - 6, 10, 10, 5, c); trace(s, cx + 2, cy + 2, cx + 6, cy + 6, c); break;
    case I_CADENAS: stroke_round(s, cx - 3, cy - 6, 8, 10, 4, c); fill_round(s, cx - 5, cy - 1, 12, 8, 2, c); break;
    }
}

/* bouton rond de la barre d'outils */
static void bouton(coque_t *c, surface_t *s, rect_t r, int quoi, int action, bool allume, bool permis) {
    if (allume) fill_round(s, r.x, r.y, r.w, r.h, 10, ACC);
    else if (permis && survole(c, action, 0)) fill_round(s, r.x, r.y, r.w, r.h, 10, TH->carte);
    uint32_t col = allume ? BLANC : permis ? TH->texte : (TH->doux & 0xFFFFFF) | 0x60000000u;
    icone(s, r.x + r.w / 2, r.y + r.h / 2, quoi, col);
    if (permis) zone(c, r, action, 0, c->actif);
}

/* ---------- barre latérale ---------- */
static void rangee(coque_t *c, surface_t *s, rect_t r, int action, int arg, bool active, const char *signe, int ico,
                   const char *nom, bool large) {
    if (active) fill_round(s, r.x, r.y, r.w, r.h, 10, TH->solide);
    else if (survole(c, action, arg)) fill_round(s, r.x, r.y, r.w, r.h, 10, TH->carte);
    rect_t p = { large ? r.x + 7 : r.x + (r.w - 20) / 2, r.y + (r.h - 20) / 2, 20, 20 };
    fill_round(s, p.x, p.y, 20, 20, 6, ACC);
    if (signe) draw_text_center(s, font_ui, p, signe, BLANC);
    else {
        surface_t t = *s; set_clip(&t, p);
        icone(&t, p.x + 10, p.y + 10, ico, BLANC);
    }
    zone(c, r, action, arg, c->actif);
    if (large) texte_borne(s, font_ui, r.x + 36, milieu(r, font_ui), r.w - 36 - (action == A_ONGLET ? 24 : 6), nom, TH->texte);
}

static void barre_laterale(coque_t *c, surface_t *s, rect_t r, bool large) {
    fill_round(s, r.x, r.y, r.w, r.h, 16, TH->panneau);
    int y = r.y + 8;
    if (large) { logo(s, r.x + (r.w - 150) / 2, y, 150); y += 42; }
    rect_t l = { r.x + 6, y, r.w - 12, 30 };
    rangee(c, s, l, A_NOUVEL, 0, false, "+", 0, "Nouvel onglet", large);
    y += 38;
    fill_rect(s, r.x + 14, y - 5, r.w - 28, 1, TH->ligne);
    for (int i = 0; i < c->n && y + 30 < r.y + r.h - 100; i++, y += 32) {
        browser_t *b = c->onglet[i];
        l = (rect_t){ r.x + 6, y, r.w - 12, 30 };
        const char *t = page_titre(b)[0] ? page_titre(b) : "Chargement...";
        char lettre[5]; initiale(t, lettre);
        bool vu = i == c->vu[c->actif] || (c->deux && i == c->vu[!c->actif]);
        rangee(c, s, l, A_ONGLET, i, vu, lettre, 0, t, large);
        if (large && (vu || survole(c, A_ONGLET, i) || survole(c, A_FERMER, i))) {
            rect_t x = { l.x + l.w - 24, l.y + 5, 20, 20 };
            if (survole(c, A_FERMER, i)) fill_round(s, x.x, x.y, x.w, x.h, 6, TH->ligne);
            icone(s, x.x + 10, x.y + 10, I_CROIX, TH->doux);
            zone(c, x, A_FERMER, i, c->actif);
        }
    }
    static const struct { const char *nom; int ico; } bas[3] = { { "Favoris", I_ETOILE_PLEINE }, { "Historique", I_HORLOGE }, { "Paramètres", I_ROUE } };
    for (int i = 0; i < 3; i++) {
        l = (rect_t){ r.x + 6, r.y + r.h - 98 + i * 31, r.w - 12, 29 };
        rangee(c, s, l, A_VUE, i, false, 0, bas[i].ico, bas[i].nom, large);
    }
}

/* ---------- barre d'outils ---------- */
static void barre_outils(coque_t *c, surface_t *s, rect_t r) {
    browser_t *b = courant(c);
    fill_round(s, r.x, r.y, r.w, r.h, 14, TH->panneau);
    bool etroit = r.w < 520;
    int x = r.x + 5, y = r.y + 5;
    bouton(c, s, (rect_t){ x, y, 32, 32 }, I_MENU, A_BARRE, false, true); x += 34;
    bouton(c, s, (rect_t){ x, y, 32, 32 }, I_PREC, A_PREC, false, page_peut(b, -1)); x += 34;
    bouton(c, s, (rect_t){ x, y, 32, 32 }, I_SUIV, A_SUIV, false, page_peut(b, 1)); x += 34;
    bouton(c, s, (rect_t){ x, y, 32, 32 }, I_RECHARGER, A_RECHARGER, false, true); x += 34;
    bouton(c, s, (rect_t){ x, y, 32, 32 }, I_ACCUEIL, A_ACCUEIL, false, true); x += 36;

    int droite = r.x + r.w - 5 - (etroit ? 2 : 5) * 34;
    bool web = strncmp(page_url(b), "btos:", 5) != 0;
    bool fav = web && favori_de(page_url(b)) >= 0;
    int xd = droite + 2;
    bouton(c, s, (rect_t){ xd, y, 32, 32 }, fav ? I_ETOILE_PLEINE : I_ETOILE, A_ETOILE, false, web); xd += 34;
    if (!etroit) {
        bouton(c, s, (rect_t){ xd, y, 32, 32 }, I_LECTURE, A_LECTURE, web && page_en_lecture(b), web); xd += 34;
        bouton(c, s, (rect_t){ xd, y, 32, 32 }, I_DEUX, A_DEUX, c->deux, true); xd += 34;
        bouton(c, s, (rect_t){ xd, y, 32, 32 }, I_PLEIN, A_CONCENTRE, c->concentre, true); xd += 34;
    }
    bouton(c, s, (rect_t){ xd, y, 32, 32 }, I_THEME, A_THEME, false, true);

    rect_t a = { x, y, droite - x, 32 };
    if (a.w < 40) return;
    fill_round(s, a.x, a.y, a.w, a.h, 12, TH->solide);
    if (c->addr_saisie) stroke_round(s, a.x, a.y, a.w, a.h, 12, ACC);
    zone(c, a, A_ADRESSE, 0, c->actif);
    bool interne = !web;
    if (page_sure(b) && !c->addr_saisie) icone(s, a.x + 17, a.y + 16, I_CADENAS, RGB(40, 165, 100));
    else icone(s, a.x + 17, a.y + 16, I_LOUPE, TH->doux);
    surface_t t = *s; set_clip(&t, (rect_t){ a.x + 30, a.y, a.w - 44, a.h });
    int ty = milieu(a, font_ui);
    if (c->addr_saisie) {
        if (c->addr_neuve) fill_rect(&t, a.x + 32, a.y + 7, text_width(font_ui, c->addr) + 2, 18, (ACC & 0xFFFFFF) | 0x50000000u);
        const char *v = c->addr;
        while (*v && text_width(font_ui, v) > a.w - 52) { v++; while (((uint8_t)*v & 0xC0) == 0x80) v++; }
        draw_text(&t, font_ui, a.x + 33, ty, v, TH->texte);
        fill_rect(&t, a.x + 34 + text_width(font_ui, v), a.y + 8, 2, 16, ACC);
    } else if (interne) draw_text(&t, font_ui, a.x + 33, ty, "Adresse, recherche ou action  (Ctrl+K)", TH->doux);
    else draw_text(&t, font_ui, a.x + 33, ty, page_url(b), TH->texte);
    if (page_occupee(b)) {
        int k = (ticks / 4) % 3;
        for (int i = 0; i < 3; i++) fill_circle(s, a.x + a.w - 38 + i * 11, a.y + 16, 3, i == k ? ACC : TH->ligne);
    }
}

/* ---------- pages internes ---------- */
/* fond de l'accueil : trois halos de couleur qui dérivent lentement */
static void halos(surface_t *s, rect_t r) {
    static const uint32_t tons[2][3][3] = {
        { { RGB(143, 162, 255), RGB(197, 155, 255), RGB(142, 230, 224) },
          { RGB(255, 179, 138), RGB(255, 143, 177), RGB(255, 217, 125) },
          { RGB(126, 214, 255), RGB(111, 178, 255), RGB(143, 240, 200) } },
        { { RGB(58, 66, 176), RGB(112, 56, 160), RGB(20, 122, 134) },
          { RGB(160, 56, 74), RGB(100, 46, 134), RGB(160, 104, 28) },
          { RGB(16, 100, 150), RGB(28, 58, 140), RGB(18, 128, 100) } } };
    uint32_t base = TH->fond;
    int rond = 14;
    if (R.fond == 3) { fill_round(s, r.x, r.y, r.w, r.h, rond, base); return; }
    float t = R.anime ? (ticks % 628000) / 1000.0f : 1.0f;
    int cx[3], cy[3], rr = (r.w > r.h ? r.w : r.h) * 2 / 3;
    for (int i = 0; i < 3; i++) {
        cx[i] = r.w / 2 + (int)(sinus(t * 1.1f + i * 2.1f) * r.w * .36f);
        cy[i] = r.h / 2 + (int)(sinus(t * 1.4f + i * 2.9f + 1.5f) * r.h * .36f);
    }
    int r2 = rr * rr / 256 + 1;
    for (int y = 0; y < r.h; y += 4) {
        int hh = y + 4 > r.h ? r.h - y : 4;
        int bord = 0;                                   /* coins arrondis */
        int d = y < rond ? rond - y : y + 4 > r.h - rond ? y + 4 - (r.h - rond) : 0;
        if (d) { if (d > rond) d = rond; bord = rond - (int)racine((float)(rond * rond - d * d)); }
        for (int x = bord; x < r.w - bord; x += 4) {
            uint32_t col = base;
            for (int i = 0; i < 3; i++) {
                int dx = x - cx[i], dy = y - cy[i];
                int k = 256 - (dx * dx + dy * dy) / r2;
                if (k > 0) col = blend(col, tons[R.sombre][R.fond][i], k * k / 300);
            }
            int ww = x + 4 > r.w - bord ? r.w - bord - x : 4;
            fill_rect(s, r.x + x, r.y + y, ww, hh, col);
        }
    }
}

/* petit interrupteur */
static void interrupteur(surface_t *s, int x, int y, bool oui) {
    fill_round(s, x, y, 44, 24, 12, oui ? ACC : RGB(169, 173, 198));
    fill_circle(s, x + (oui ? 32 : 12), y + 12, 9, BLANC);
}

/* accueil : grande horloge, recherche, raccourcis, pages à reprendre. Renvoie la hauteur dessinée. */
static int vue_accueil(coque_t *c, surface_t *s, rect_t r, int y0, int cote) {
    bool court = r.h < 470;
    int haut = court ? 48 : 66, y = y0 + (court ? 10 : 20);
    char quand[64];
    wm_date_longue(quand, sizeof quand);                /* « samedi 12 décembre · 18:05 » */
    char *heure = quand + strlen(quand) - 5;
    horloge(s, r.x + r.w / 2, y, haut, heure, TH->texte);
    y += haut + 10;
    char date[80];
    int h = (heure[0] - '0') * 10 + heure[1] - '0';
    heure[-4] = 0;                                      /* coupe « · » (espace, point sur 2 octets, espace) */
    snprintf(date, sizeof date, "%s · %s", h >= 18 || h < 5 ? "Bonsoir" : "Bonjour", quand);
    draw_text_center(s, font_ui, (rect_t){ r.x, y, r.w, 20 }, date, TH->doux);
    y += court ? 30 : 40;

    int l = r.w - 40 < 540 ? r.w - 40 : 540;
    rect_t q = { r.x + (r.w - l) / 2, y, l, 46 };
    fill_round(s, q.x, q.y, q.w, q.h, 23, TH->solide);
    bool actif = cote == c->actif && !c->addr_saisie && !c->palette;
    if (actif && c->quete_n) stroke_round(s, q.x, q.y, q.w, q.h, 23, ACC);
    icone(s, q.x + 26, q.y + 23, I_LOUPE, TH->doux);
    zone(c, q, A_CASE, 0, cote);
    if (c->quete_n) {
        const char *v = c->quete;
        while (*v && text_width(font_ui, v) > q.w - 110) { v++; while (((uint8_t)*v & 0xC0) == 0x80) v++; }
        draw_text(s, font_ui, q.x + 46, milieu(q, font_ui), v, TH->texte);
        if (actif) fill_rect(s, q.x + 47 + text_width(font_ui, v), q.y + 14, 2, 18, ACC);
    } else draw_text(s, font_ui, q.x + 46, milieu(q, font_ui), "Rechercher sur le web", TH->doux);
    rect_t go = { q.x + q.w - 42, q.y + 4, 38, 38 };
    fill_round(s, go.x, go.y, go.w, go.h, 19, ACC);
    icone(s, go.x + 19, go.y + 19, I_FLECHE, BLANC);
    zone(c, go, A_CHERCHER, 0, cote);
    y += court ? 58 : 68;

    int col = r.w >= 424 ? 4 : r.w >= 312 ? 3 : 2;
    int x0 = r.x + (r.w - col * 96 - (col - 1) * 10) / 2;
    for (int i = 0; i < NSITES; i++) {
        rect_t t = { x0 + (i % col) * 106, y + (i / col) * 82, 96, 78 };
        bool sur = survole(c, A_LIEN_SITE, i);
        if (sur) fill_round(s, t.x, t.y, t.w, t.h, 16, TH->carte);
        rect_t ic = { t.x + 25, t.y + (sur ? 3 : 6), 46, 46 };
        fill_round(s, ic.x, ic.y, ic.w, ic.h, 15, SITES[i].fond);
        draw_text_center(s, font_h2, ic, SITES[i].lettre, BLANC);
        draw_text_center(s, font_ui, (rect_t){ t.x, t.y + 55, t.w, 20 }, SITES[i].nom, TH->texte);
        zone(c, t, A_LIEN_SITE, i, cote);
    }
    y += ((NSITES + col - 1) / col) * 82 + 12;

    if (nhist) {
        static const uint32_t haut_c[3] = { RGB(108, 123, 255), RGB(176, 108, 255), RGB(20, 184, 154) };
        static const uint32_t bas_c[3]  = { RGB(155, 231, 255), RGB(255, 179, 209), RGB(198, 246, 141) };
        int n = nhist < 3 ? nhist : 3, nc = r.w >= 460 ? 3 : 2;
        if (n > nc) n = nc;
        int lc = (l - (n - 1) * 10) / n;
        if (n == 1) lc = l / 2;
        int xc = r.x + (r.w - (n * lc + (n - 1) * 10)) / 2;
        for (int i = 0; i < n; i++) {
            rect_t k = { xc + i * (lc + 10), y, lc, 84 };
            fill_round(s, k.x, k.y, k.w, k.h, 14, TH->carte);
            fill_round_grad(s, k.x + 5, k.y + 5, k.w - 10, 30, 10, haut_c[i], bas_c[i]);
            if (survole(c, A_LIEN_HIST, i)) stroke_round(s, k.x, k.y, k.w, k.h, 14, ACC);
            char hote[128]; page_hote(hist[i].url, hote, sizeof hote);
            texte_borne(s, font_ui, k.x + 10, k.y + 41, k.w - 20, hist[i].titre, TH->texte);
            texte_borne(s, font_ui, k.x + 10, k.y + 61, k.w - 20, hote, TH->doux);
            zone(c, k, A_LIEN_HIST, i, cote);
        }
        y += 94;
    }
    return y - y0;
}

static int vue_liste(coque_t *c, surface_t *s, rect_t r, int y0, int cote, bool favoris) {
    int l = r.w - 40 < 600 ? r.w - 40 : 600, x = r.x + (r.w - l) / 2, y = y0 + 20;
    draw_text(s, font_big, x, y, favoris ? "Favoris" : "Historique", TH->texte);
    lien_t *t = favoris ? favs : hist;
    int n = favoris ? nfavs : nhist;
    if (!favoris && n) {
        rect_t v = { x + l - 90, y + 4, 90, 30 };
        fill_round(s, v.x, v.y, v.w, v.h, 10, survole(c, A_VIDER, 0) ? ACC : TH->carte);
        draw_text_center(s, font_ui, v, "Vider", survole(c, A_VIDER, 0) ? BLANC : TH->texte);
        zone(c, v, A_VIDER, 0, cote);
    }
    y += 52;
    if (!n) draw_text(s, font_ui, x, y, favoris ? "Aucun favori : l'étoile de la barre d'outils en ajoute un." : "Aucune page visitée.", TH->doux);
    for (int i = 0; i < n; i++, y += 46) {
        rect_t k = { x, y, l, 40 };
        int a = favoris ? A_LIEN_FAV : A_LIEN_HIST;
        fill_round(s, k.x, k.y, k.w, k.h, 12, TH->carte);
        if (survole(c, a, i)) stroke_round(s, k.x, k.y, k.w, k.h, 12, ACC);
        char hote[128]; page_hote(t[i].url, hote, sizeof hote);
        int lh = text_width(font_ui, hote); if (lh > l / 3) lh = l / 3;
        int fin = favoris ? 46 : 14;
        texte_borne(s, font_ui, k.x + 14, milieu(k, font_ui), l - lh - fin - 34, t[i].titre, TH->texte);
        texte_borne(s, font_ui, k.x + l - fin - lh, milieu(k, font_ui), lh, hote, TH->doux);
        zone(c, k, a, i, cote);
        if (favoris) {
            rect_t o = { k.x + l - 34, k.y + 8, 24, 24 };
            if (survole(c, A_OTER_FAV, i)) fill_round(s, o.x, o.y, o.w, o.h, 8, TH->ligne);
            icone(s, o.x + 12, o.y + 12, I_CROIX, TH->doux);
            zone(c, o, A_OTER_FAV, i, cote);
        }
    }
    return y - y0 + 10;
}

static int vue_parametres(coque_t *c, surface_t *s, rect_t r, int y0, int cote) {
    int l = r.w - 40 < 600 ? r.w - 40 : 600, x = r.x + (r.w - l) / 2, y = y0 + 20;
    draw_text(s, font_big, x, y, "Paramètres", TH->texte);
    y += 52;
    static const struct { const char *nom; int action; } oui_non[] = {
        { "Mode sombre", A_SOMBRE }, { "Barre latérale réduite", A_COMPACT }, { "Fond animé", A_ANIME } };
    bool etat[3] = { R.sombre, R.compact, R.anime };
    for (int i = 0; i < 3; i++, y += 52) {
        rect_t k = { x, y, l, 46 };
        fill_round(s, k.x, k.y, k.w, k.h, 14, TH->carte);
        draw_text(s, font_ui, k.x + 16, milieu(k, font_ui), oui_non[i].nom, TH->texte);
        interrupteur(s, k.x + l - 58, k.y + 11, etat[i]);
        zone(c, k, oui_non[i].action, 0, cote);
    }
    rect_t k = { x, y, l, 78 };
    fill_round(s, k.x, k.y, k.w, k.h, 14, TH->carte);
    draw_text(s, font_ui, k.x + 16, k.y + 12, "Couleur principale", TH->texte);
    for (int i = 0; i < NACCENTS; i++) {
        rect_t p = { k.x + 16 + i * 44, k.y + 38, 30, 30 };
        fill_round(s, p.x, p.y, 30, 30, 15, ACCENTS[i]);
        if (i == R.accent) stroke_round(s, p.x - 4, p.y - 4, 38, 38, 19, TH->texte);
        zone(c, p, A_ACCENT, i, cote);
    }
    y += 84;
    k = (rect_t){ x, y, l, 78 };
    fill_round(s, k.x, k.y, k.w, k.h, 14, TH->carte);
    draw_text(s, font_ui, k.x + 16, k.y + 12, "Fond de l'accueil", TH->texte);
    int bx = k.x + 16, lb = (l - 32 - 18) / 4; if (lb > 100) lb = 100;
    for (int i = 0; i < 4; i++, bx += lb + 6) {
        rect_t p = { bx, k.y + 38, lb, 30 };
        fill_round(s, p.x, p.y, p.w, p.h, 10, i == R.fond ? ACC : TH->solide);
        draw_text_center(s, font_ui, p, FONDS[i], i == R.fond ? BLANC : TH->texte);
        zone(c, p, A_FOND, i, cote);
    }
    return y + 92 - y0;
}

/* une moitié (ou la totalité) de la zone des pages */
static void panneau(coque_t *c, surface_t *s, rect_t r, int cote) {
    browser_t *b = c->onglet[c->vu[cote]];
    c->page[cote] = r;
    zone(c, r, A_PANNEAU, 0, cote);
    const char *u = page_url(b);
    if (!strncmp(u, "btos:", 5) && !page_en_erreur(b)) {
        int *d = page_defilement(b);
        bool accueil = !stricmp(u, HOME);
        if (accueil) { halos(s, r); c->accueil_visible = true; }
        else fill_round(s, r.x, r.y, r.w, r.h, 14, TH->solide);
        if (*d < 0) *d = 0;
        surface_t t = *s; set_clip(&t, (rect_t){ r.x, r.y + 2, r.w, r.h - 4 });
        int avant = c->nzones, haut;
        if (accueil) haut = vue_accueil(c, &t, r, r.y - *d, cote);
        else if (!stricmp(u, "btos:parametres")) haut = vue_parametres(c, &t, r, r.y - *d, cote);
        else haut = vue_liste(c, &t, r, r.y - *d, cote, !stricmp(u, "btos:favoris"));
        for (int i = avant; i < c->nzones; i++)           /* ce qui a défilé hors du cadre n'est pas cliquable */
            if (c->zone[i].r.y + c->zone[i].r.h / 2 < r.y || c->zone[i].r.y + c->zone[i].r.h / 2 > r.y + r.h) c->zone[i].action = A_RIEN;
        int max = haut - r.h; if (max < 0) max = 0;
        if (*d > max) { *d = max; wm_dirty(); }
    } else {
        page_peindre(b, s, r, R.sombre);
        if (!page_occupee(b) && !page_en_erreur(b) && page_titre(b)[0] && (!strncmp(u, "http://", 7) || !strncmp(u, "https://", 8)))
            noter_visite(u, page_titre(b));
    }
    if (c->deux && cote == c->actif) stroke_round(s, r.x, r.y, r.w, r.h, 14, ACC);
}

/* ---------- palette de commandes ---------- */
enum { C_NOUVEL, C_SOMBRE, C_LECTURE, C_DEUX, C_CONCENTRE, C_BARRE, C_FAVORIS, C_HISTORIQUE, C_PARAMETRES, C_FERMER, C_NB };
static const char *COMMANDES[C_NB] = { "Nouvel onglet", "Mode sombre", "Mode lecture", "Deux pages côte à côte", "Mode concentration",
                                       "Réduire la barre latérale", "Favoris", "Historique", "Paramètres", "Fermer l'onglet" };
typedef struct { char nom[140]; int type, arg; } choix_t;      /* type : 0 commande, 1 site, 2 onglet, 3 recherche */

static bool contient(const char *t, const char *q) {
    for (; *t; t++) {
        int i = 0;
        while (q[i] && t[i] && ((t[i] >= 'A' && t[i] <= 'Z' ? t[i] + 32 : t[i]) == (q[i] >= 'A' && q[i] <= 'Z' ? q[i] + 32 : q[i]))) i++;
        if (!q[i]) return true;
    }
    return !*q;
}
static int palette_choix(coque_t *c, choix_t *out, int max) {
    int n = 0;
    for (int i = 0; i < C_NB && n < max - 1; i++)
        if (contient(COMMANDES[i], c->q)) { strncpy(out[n].nom, COMMANDES[i], sizeof out[n].nom - 1); out[n].nom[sizeof out[n].nom - 1] = 0; out[n].type = 0; out[n++].arg = i; }
    for (int i = 0; i < NSITES && n < max - 1; i++) {
        char t[140]; snprintf(t, sizeof t, "Ouvrir %s", SITES[i].nom);
        if (contient(t, c->q)) { memcpy(out[n].nom, t, sizeof t); out[n].type = 1; out[n++].arg = i; }
    }
    for (int i = 0; i < c->n && n < max - 1; i++) {
        char t[140]; snprintf(t, sizeof t, "Onglet : %s", page_titre(c->onglet[i]));
        if (contient(t, c->q)) { memcpy(out[n].nom, t, sizeof t); out[n].type = 2; out[n++].arg = i; }
    }
    if (c->qn) { snprintf(out[n].nom, sizeof out[n].nom, "Rechercher « %s »", c->q); out[n].type = 3; out[n++].arg = 0; }
    return n;
}

#define PAL_MAX 32
#define PAL_VUS 9
static void palette(coque_t *c, surface_t *s, rect_t tout) {
    static choix_t ch[PAL_MAX];
    int n = palette_choix(c, ch, PAL_MAX);
    if (c->choix >= n) c->choix = n - 1;
    if (c->choix < 0) c->choix = 0;
    c->nzones = 0;                                     /* tout le reste est derrière le voile */
    fill_round(s, tout.x, tout.y, tout.w, tout.h, 12, RGBA(10, 12, 35, 120));
    zone(c, tout, A_VOILE, 0, c->actif);
    int l = tout.w - 40 < 500 ? tout.w - 40 : 500, vus = n < PAL_VUS ? n : PAL_VUS;
    if ((vus * 34 + 66) > tout.h - 60) vus = (tout.h - 126) / 34;
    int premier = c->choix >= vus ? c->choix - vus + 1 : 0;
    rect_t r = { tout.x + (tout.w - l) / 2, tout.y + 50, l, 58 + vus * 34 + 8 };
    shadow(s, r.x, r.y, r.w, r.h, 18, 18, 110);
    fill_round(s, r.x, r.y, r.w, r.h, 18, TH->solide);
    zone(c, r, A_RIEN, 0, c->actif);
    icone(s, r.x + 26, r.y + 28, I_LOUPE, TH->doux);
    if (c->qn) {
        draw_text(s, font_ui, r.x + 46, r.y + 19, c->q, TH->texte);
        fill_rect(s, r.x + 47 + text_width(font_ui, c->q), r.y + 19, 2, 18, ACC);
    } else draw_text(s, font_ui, r.x + 46, r.y + 19, "Une action, un site, un onglet ou une recherche", TH->doux);
    fill_rect(s, r.x, r.y + 56, r.w, 1, TH->ligne);
    for (int i = 0; i < vus; i++) {
        rect_t k = { r.x + 8, r.y + 62 + i * 34, r.w - 16, 32 };
        int v = premier + i;
        if (v == c->choix) fill_round(s, k.x, k.y, k.w, k.h, 10, ACC);
        texte_borne(s, font_ui, k.x + 12, milieu(k, font_ui), k.w - 24, ch[v].nom, v == c->choix ? BLANC : TH->texte);
        zone(c, k, A_PALETTE, v, c->actif);
    }
}

/* ---------- dessin de la fenêtre ---------- */
static void peindre(window_t *w, surface_t *s, rect_t cl) {
    coque_t *c = w->data;
    c->nzones = 0;
    c->accueil_visible = false;
    fill_round(s, cl.x, cl.y, cl.w, cl.h, 12, TH->fond);
    bool large = !R.compact && cl.w >= 720;
    int lb = c->concentre ? 0 : large ? 184 : 48;
    if (lb) barre_laterale(c, s, (rect_t){ cl.x + 6, cl.y + 6, lb, cl.h - 12 }, large);
    int x = cl.x + 6 + (lb ? lb + 6 : 0), lw = cl.x + cl.w - 6 - x;
    barre_outils(c, s, (rect_t){ x, cl.y + 6, lw, 42 });
    rect_t p = { x, cl.y + 54, lw, cl.h - 54 - 26 };
    if (c->deux && lw >= 520) {
        int m = (lw - 8) / 2;
        panneau(c, s, (rect_t){ p.x, p.y, m, p.h }, 0);
        panneau(c, s, (rect_t){ p.x + m + 8, p.y, lw - m - 8, p.h }, 1);
    } else {
        panneau(c, s, p, c->actif);
        c->page[!c->actif] = (rect_t){ 0, 0, 0, 0 };
    }
    browser_t *b = courant(c);
    char st[200];
    zone_t z = c->survol;
    if (z.action == A_LIEN_SITE && z.arg < NSITES) strncpy(st, SITES[z.arg].url, sizeof st - 1);
    else if (z.action == A_LIEN_HIST && z.arg < nhist) strncpy(st, hist[z.arg].url, sizeof st - 1);
    else if (z.action == A_LIEN_FAV && z.arg < nfavs) strncpy(st, favs[z.arg].url, sizeof st - 1);
    else page_statut(b, st, sizeof st);
    st[sizeof st - 1] = 0;
    texte_borne(s, font_ui, x + 6, cl.y + cl.h - 22, lw - 12, st, TH->doux);
    if (c->palette) palette(c, s, cl);

    char t[64];
    snprintf(t, sizeof t, "%s - BTNav", page_titre(b)[0] ? page_titre(b) : "Nouvel onglet");
    if (strcmp(t, w->title)) strncpy(w->title, t, sizeof w->title);
}

/* ================================================================ actions */
static void aller(coque_t *c, const char *u) {
    char v[512]; strncpy(v, u, sizeof v - 1); v[sizeof v - 1] = 0;   /* u peut pointer dans une liste qui va bouger */
    c->addr_saisie = false;
    c->quete_n = 0; c->quete[0] = 0;
    page_naviguer(courant(c), v, true);
}

static int nouvel_onglet(coque_t *c, const char *u) {
    if (c->n >= MAX_ONGLETS) { wm_notify("Dix onglets au plus : fermez-en un."); return -1; }
    browser_t *b = page_creer(c->w);
    if (!b) return -1;
    int i = c->n++;
    c->onglet[i] = b;
    c->vu[c->actif] = i;
    c->addr_saisie = false;
    c->quete_n = 0; c->quete[0] = 0;
    page_naviguer(b, u, true);
    return i;
}

static void fermer_onglet(coque_t *c, int i) {
    if (i < 0 || i >= c->n) return;
    browser_t *b = c->onglet[i];
    for (int k = i; k < c->n - 1; k++) c->onglet[k] = c->onglet[k + 1];
    c->n--;
    for (int k = 0; k < 2; k++) {
        if (c->vu[k] > i || (c->vu[k] == i && i == c->n)) c->vu[k]--;
        if (c->vu[k] < 0) c->vu[k] = 0;
    }
    if (c->n < 2) { c->deux = false; c->vu[0] = c->vu[1] = 0; c->actif = 0; }
    else if (c->deux && c->vu[0] == c->vu[1]) c->vu[!c->actif] = (c->vu[c->actif] + 1) % c->n;
    page_fermer(b);
    if (!c->n) nouvel_onglet(c, HOME);
}

static void montrer(coque_t *c, int i) {
    if (c->deux && c->vu[!c->actif] == i) c->actif = !c->actif;
    else c->vu[c->actif] = i;
    c->addr_saisie = false;
}

/* une page interne (favoris, historique, paramètres) : on reprend son onglet s'il existe */
static void vue(coque_t *c, int quoi) {
    static const char *u[3] = { "btos:favoris", "btos:historique", "btos:parametres" };
    for (int i = 0; i < c->n; i++) if (!stricmp(page_url(c->onglet[i]), u[quoi])) { montrer(c, i); return; }
    nouvel_onglet(c, u[quoi]);
}

static void deux_pages(coque_t *c) {
    if (c->deux) {
        c->deux = false;
        c->vu[!c->actif] = c->vu[c->actif];
        return;
    }
    int autre = c->actif ? 0 : 1, moi = c->vu[c->actif], i = -1;
    for (int k = 0; k < c->n; k++) if (k != moi) i = k;
    if (i < 0) { i = nouvel_onglet(c, HOME); if (i < 0) return; c->vu[c->actif] = moi; }
    c->vu[autre] = i;
    c->deux = true;
}

static void ouvrir_palette(coque_t *c) { c->palette = true; c->qn = 0; c->q[0] = 0; c->choix = 0; c->addr_saisie = false; }

static void saisir_adresse(coque_t *c) {
    browser_t *b = courant(c);
    const char *u = page_url(b);
    strncpy(c->addr, strncmp(u, "btos:", 5) ? u : "", sizeof c->addr - 1);
    c->addr_n = strlen(c->addr);
    c->addr_saisie = true; c->addr_neuve = true;
    page_hors_saisie(b);
}

static void executer(coque_t *c, int v) {
    static choix_t ch[PAL_MAX];
    int n = palette_choix(c, ch, PAL_MAX);
    if (v < 0 || v >= n) return;
    choix_t x = ch[v];
    char q[120]; strncpy(q, c->q, sizeof q);
    c->palette = false;
    if (x.type == 1) aller(c, SITES[x.arg].url);
    else if (x.type == 2) montrer(c, x.arg);
    else if (x.type == 3) aller(c, q);
    else switch (x.arg) {
        case C_NOUVEL: nouvel_onglet(c, HOME); break;
        case C_SOMBRE: R.sombre = !R.sombre; enregistrer(); break;
        case C_LECTURE: page_lecture(courant(c), !page_en_lecture(courant(c))); break;
        case C_DEUX: deux_pages(c); break;
        case C_CONCENTRE: c->concentre = !c->concentre; break;
        case C_BARRE: R.compact = !R.compact; enregistrer(); break;
        case C_FAVORIS: vue(c, 0); break;
        case C_HISTORIQUE: vue(c, 1); break;
        case C_PARAMETRES: vue(c, 2); break;
        case C_FERMER: fermer_onglet(c, c->vu[c->actif]); break;
    }
}

static const zone_t *sous(coque_t *c, int x, int y) {
    for (int i = c->nzones - 1; i >= 0; i--) if (dans(c->zone[i].r, x, y)) return &c->zone[i];
    return 0;
}

static void souris(window_t *w, int ev, int x, int y) {
    coque_t *c = w->data;
    if (ev != EV_DOWN && ev != EV_DBLCLICK) return;
    rect_t cl = wm_client(w);
    x += cl.x; y += cl.y;                              /* les zones sont notées en coordonnées écran */
    const zone_t *z = sous(c, x, y);
    if (!z) return;
    zone_t q = *z;
    wm_dirty();
    if (q.action == A_PALETTE) { executer(c, q.arg); return; }
    if (q.action == A_VOILE) { c->palette = false; return; }
    if (c->palette) return;
    if (q.action != A_ADRESSE) c->addr_saisie = false;
    if (c->deux && q.cote != c->actif && q.action >= A_PANNEAU) c->actif = q.cote;
    browser_t *b = courant(c);
    switch (q.action) {
    case A_NOUVEL: nouvel_onglet(c, HOME); break;
    case A_ONGLET: montrer(c, q.arg); break;
    case A_FERMER: fermer_onglet(c, q.arg); break;
    case A_VUE: vue(c, q.arg); break;
    case A_BARRE: if (c->concentre) c->concentre = false; else { R.compact = !R.compact; enregistrer(); } break;
    case A_PREC: page_historique(b, -1); break;
    case A_SUIV: page_historique(b, 1); break;
    case A_RECHARGER: { char u[512]; strncpy(u, page_url(b), sizeof u); page_naviguer(b, u, false); break; }
    case A_ACCUEIL: aller(c, HOME); break;
    case A_ADRESSE: saisir_adresse(c); break;
    case A_ETOILE: {
        int i = favori_de(page_url(b));
        if (i >= 0) { for (; i < nfavs - 1; i++) favs[i] = favs[i + 1]; nfavs--; }
        else if (nfavs < MAX_FAVS) ajouter_lien(&favs[nfavs++], page_url(b), page_titre(b)[0] ? page_titre(b) : page_url(b));
        enregistrer();
        break;
    }
    case A_LECTURE: page_lecture(b, !page_en_lecture(b)); break;
    case A_DEUX: deux_pages(c); break;
    case A_CONCENTRE: c->concentre = !c->concentre; break;
    case A_THEME: case A_SOMBRE: R.sombre = !R.sombre; enregistrer(); break;
    case A_COMPACT: R.compact = !R.compact; enregistrer(); break;
    case A_ANIME: R.anime = !R.anime; enregistrer(); break;
    case A_ACCENT: R.accent = q.arg; enregistrer(); break;
    case A_FOND: R.fond = q.arg; enregistrer(); break;
    case A_PANNEAU: {
        const char *u = page_url(b);
        if (strncmp(u, "btos:", 5) || page_en_erreur(b)) page_clic(b, c->page[c->actif], x, y);
        break;
    }
    case A_LIEN_SITE: aller(c, SITES[q.arg].url); break;
    case A_LIEN_HIST: if (q.arg < nhist) aller(c, hist[q.arg].url); break;
    case A_LIEN_FAV: if (q.arg < nfavs) aller(c, favs[q.arg].url); break;
    case A_OTER_FAV:
        if (q.arg < nfavs) { for (int i = q.arg; i < nfavs - 1; i++) favs[i] = favs[i + 1]; nfavs--; enregistrer(); }
        break;
    case A_CHERCHER: if (c->quete_n) aller(c, c->quete); break;
    case A_VIDER: nhist = 0; break;
    }
}

static bool survol(window_t *w, int x, int y) {
    coque_t *c = w->data;
    rect_t cl = wm_client(w);
    x += cl.x; y += cl.y;
    const zone_t *z = sous(c, x, y);
    zone_t n = z ? *z : (zone_t){ { 0, 0, 0, 0 }, A_RIEN, 0, 0 };
    bool change = n.action != c->survol.action || n.arg != c->survol.arg;
    c->survol = n;
    if (c->palette) {
        if (change && n.action == A_PALETTE) c->choix = n.arg;
        return change;
    }
    for (int k = 0; k < 2; k++) {                       /* survol des liens d'un site */
        browser_t *b = c->onglet[c->vu[k]];
        if (c->page[k].w && strncmp(page_url(b), "btos:", 5) && page_survol(b, c->page[k], x, y)) change = true;
    }
    return change;
}

static void molette(window_t *w, int dz) {
    coque_t *c = w->data;
    if (c->palette) { c->choix += dz; return; }
    int cote = c->actif;
    if (c->deux && c->survol.action != A_RIEN) cote = c->survol.cote;    /* la page sous le pointeur */
    *page_defilement(c->onglet[c->vu[cote]]) += dz * 80;
}

/* ajoute un caractère tapé à un texte UTF-8 */
static void taper(char *t, int *n, int max, int k) {
    if (k == '\b') { while (*n > 0 && ((uint8_t)t[*n - 1] & 0xC0) == 0x80) (*n)--; if (*n) (*n)--; }
    else if (k >= 32 && k < 256 && *n < max - 3) {
        if (k < 0x80) t[(*n)++] = k;
        else { t[(*n)++] = 0xC0 | (k >> 6); t[(*n)++] = 0x80 | (k & 0x3F); }
    }
    t[*n] = 0;
}

static void touche(window_t *w, int k) {
    coque_t *c = w->data;
    if (k == KEY_CTRL + 'k') { if (c->palette) c->palette = false; else ouvrir_palette(c); return; }
    if (c->palette) {
        if (k == 27) c->palette = false;
        else if (k == '\n') executer(c, c->choix);
        else if (k == KEY_DOWN) c->choix++;
        else if (k == KEY_UP) c->choix--;
        else { taper(c->q, &c->qn, sizeof c->q, k); c->choix = 0; }
        return;
    }
    if (k == KEY_CTRL + 't') { nouvel_onglet(c, HOME); return; }
    if (k == KEY_CTRL + 'w') { fermer_onglet(c, c->vu[c->actif]); return; }
    if (k == KEY_CTRL + 'l') { saisir_adresse(c); return; }
    if (k >= KEY_CTRL) return;
    browser_t *b = courant(c);
    if (c->addr_saisie) {
        if (k == '\n') { if (c->addr_n) aller(c, c->addr); else c->addr_saisie = false; return; }
        if (k == 27) { c->addr_saisie = false; return; }
        if (c->addr_neuve && (k == '\b' || (k >= 32 && k < 256))) { c->addr_n = 0; c->addr[0] = 0; }
        c->addr_neuve = false;
        taper(c->addr, &c->addr_n, sizeof c->addr, k);
        return;
    }
    const char *u = page_url(b);
    if (!stricmp(u, HOME) && !page_en_erreur(b)) {      /* sur l'accueil, taper remplit la recherche */
        if (k == '\n') { if (c->quete_n) aller(c, c->quete); return; }
        if (k == 27) { c->quete_n = 0; c->quete[0] = 0; return; }
        if ((k >= 32 && k < 256) || (k == '\b' && c->quete_n)) { taper(c->quete, &c->quete_n, sizeof c->quete, k); return; }
    }
    if (page_touche(b, k)) return;
    if (k == 27 && c->concentre) c->concentre = false;
    else if (k > 32 && k < 256) {                       /* taper ailleurs commence une nouvelle adresse */
        saisir_adresse(c);
        touche(w, k);
    }
}

static void fermeture(window_t *w) {
    coque_t *c = w->data;
    for (coque_t **p = &coques; *p; p = &(*p)->suivant) if (*p == c) { *p = c->suivant; break; }
    for (int i = 0; i < c->n; i++) page_fermer(c->onglet[i]);
    c->n = 0;
    kfree(c);
    w->data = 0;
}

/* le fond de l'accueil bouge : on redessine deux ou trois fois par seconde quand il est visible */
static void animer(void) {
    static uint32_t dernier;
    if (!R.anime || R.fond == 3 || ticks - dernier < 40) return;
    for (coque_t *c = coques; c; c = c->suivant)
        if (c->accueil_visible && !c->w->minimized && wm_focused() == c->w) { dernier = ticks; wm_dirty(); return; }
}

window_t *app_browser(const char *url) {
    static bool inactif;
    lire_config();
    if (!inactif) { inactif = true; wm_add_idle(animer); }
    int larg = screen.w - 20 < 940 ? screen.w - 20 : 940, haut = screen.h - 124 < 628 ? screen.h - 124 : 628;
    window_t *w = wm_open("BTNav", ICON_BROWSER, larg, haut);
    w->x = (screen.w - larg) / 2;
    w->y = 44;                                  /* sous la pastille des réglages, pour garder les boutons de fenêtre */
    coque_t *c = kcalloc(sizeof *c);
    c->w = w;
    w->data = c;
    w->paint = peindre; w->mouse = souris; w->key = touche;
    w->scroll = molette; w->hover = survol; w->on_close = fermeture;
    c->suivant = coques; coques = c;
    nouvel_onglet(c, url ? url : HOME);
    return w;
}

window_t *app_youtube(void) {
    window_t *w = app_browser("https://www.youtube.com/");
    if (wm_alive(w)) w->icon = ICON_YOUTUBE;
    return w;
}
