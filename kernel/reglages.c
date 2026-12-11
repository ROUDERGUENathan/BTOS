/* BTOS — panneau de réglages rapides, style « verre ».
 * Ce que le noyau ne sait pas encore faire (son, Bluetooth, capture d'écran) est
 * affiché grisé ou le dit clairement : rien n'est simulé. */
#include "reglages.h"
#include "wm.h"
#include "net.h"
#include "son.h"
#include "logo.h"

#define LARGEUR 344
#define HAUTEUR 392
#define LUM_MIN 30

static bool ouvert, verrou, sombre = true, nuit, regle_lum, regle_son;
static int luminosite = 100;            /* en % */

/* ------------------------------------------------------------- géométrie */
static rect_t pastille(void) { return (rect_t){ screen.w - 106, 8, 96, 30 }; }
static rect_t panneau(void) { return (rect_t){ screen.w - LARGEUR - 10, 46, LARGEUR, HAUTEUR }; }
static rect_t zone(int x, int y, int w, int h) {
    rect_t p = panneau();
    return (rect_t){ p.x + x, p.y + y, w, h };
}
static rect_t rond(int i) { return zone(156 + i * 46, 12, 40, 40); }       /* 0..3 */
static rect_t barre_son(void) { return zone(12, 64, 320, 56); }
static rect_t barre_lum(void) { return zone(12, 130, 320, 56); }
static rect_t tuile(int i) { return zone(12 + (i % 2) * 164, 196 + (i / 2) * 62, 156, 52); }

static bool dans(rect_t r, int x, int y) { return x >= r.x && y >= r.y && x < r.x + r.w && y < r.y + r.h; }

/* ------------------------------------------------------------- couleurs */
static uint32_t encre(void) { return sombre ? RGB(240, 242, 255) : RGB(20, 24, 40); }
static uint32_t voile(void) { return sombre ? RGBA(255, 255, 255, 38) : RGBA(255, 255, 255, 130); }
static const uint32_t ACTIF = RGB(222, 240, 255);
static const uint32_t BLEU = RGB(20, 110, 220);

/* ------------------------------------------------------------- icônes */
enum { I_RESEAU, I_BLUETOOTH, I_NUIT, I_STYLE, I_CLAVIER, I_AVION };

static void trait(surface_t *s, int x0, int y0, int x1, int y1, uint32_t c) {
    draw_line(s, x0, y0, x1, y1, c);
    draw_line(s, x0 + 1, y0, x1 + 1, y1, c);
}

/* Icône d'environ 16 x 16 centrée sur (x, y). */
static void icone(surface_t *s, int type, int x, int y, uint32_t c) {
    switch (type) {
    case I_RESEAU:                       /* barres de signal */
        for (int i = 0; i < 4; i++) fill_rect(s, x - 8 + i * 5, y + 4 - i * 4, 3, 4 + i * 4, c);
        break;
    case I_BLUETOOTH:
        trait(s, x, y - 8, x, y + 8, c);
        trait(s, x, y - 8, x + 5, y - 4, c);  trait(s, x + 5, y - 4, x - 5, y + 4, c);
        trait(s, x, y + 8, x + 5, y + 4, c);  trait(s, x + 5, y + 4, x - 5, y - 4, c);
        break;
    case I_NUIT:                         /* soleil */
        fill_circle(s, x, y, 4, c);
        trait(s, x, y - 8, x, y - 6, c);  trait(s, x, y + 6, x, y + 8, c);
        trait(s, x - 8, y, x - 6, y, c);  trait(s, x + 6, y, x + 8, y, c);
        trait(s, x - 6, y - 6, x - 5, y - 5, c);  trait(s, x + 4, y + 4, x + 5, y + 5, c);
        trait(s, x - 6, y + 6, x - 5, y + 5, c);  trait(s, x + 4, y - 4, x + 5, y - 5, c);
        break;
    case I_STYLE:                        /* disque à moitié plein */
        stroke_round(s, x - 8, y - 8, 16, 16, 8, c);
        for (int j = -7; j <= 7; j++)
            for (int i = -7; i <= 0; i++)
                if (i * i + j * j <= 49) fill_rect(s, x + i, y + j, 1, 1, c);
        break;
    case I_CLAVIER:
        stroke_round(s, x - 9, y - 6, 18, 12, 3, c);
        for (int i = 0; i < 4; i++) fill_rect(s, x - 6 + i * 4, y - 3, 2, 2, c);
        fill_rect(s, x - 5, y + 2, 10, 2, c);
        break;
    case I_AVION:
        trait(s, x - 8, y, x + 7, y, c);
        trait(s, x, y, x - 3, y - 7, c);  trait(s, x, y, x - 3, y + 7, c);
        trait(s, x - 7, y, x - 8, y - 3, c);  trait(s, x - 7, y, x - 8, y + 3, c);
        break;
    }
}

static void haut_parleur(surface_t *s, int x, int y, uint32_t c) {
    fill_rect(s, x - 8, y - 3, 4, 7, c);
    for (int i = 0; i < 6; i++) fill_rect(s, x - 4 + i, y - 3 - i, 1, 7 + 2 * i, c);
    trait(s, x + 5, y - 4, x + 5, y + 4, c);
}

static void marche_arret(surface_t *s, int x, int y, uint32_t c) {
    stroke_round(s, x - 8, y - 7, 16, 16, 8, c);
    stroke_round(s, x - 7, y - 6, 14, 14, 7, c);
    trait(s, x - 1, y - 10, x - 1, y, c);
}

/* ------------------------------------------------------------- dessin */
static void verre(surface_t *s, surface_t *flou, rect_t r, int rayon, uint32_t teinte) {
    blit_round_from(s, flou, r.x, r.y, r.w, r.h, rayon);
    fill_round(s, r.x, r.y, r.w, r.h, rayon, teinte);
    stroke_round(s, r.x, r.y, r.w, r.h, rayon, RGBA(255, 255, 255, 90));
}

static void dessiner_tuile(surface_t *s, int i, int ic, const char *titre, const char *detail,
                           bool actif, bool dispo) {
    rect_t r = tuile(i);
    uint32_t fond = actif ? ACTIF : voile();
    uint32_t c = actif ? BLEU : encre();
    if (!dispo) c = (c & 0xFFFFFF) | 0x70000000u;
    fill_round(s, r.x, r.y, r.w, r.h, 26, fond);
    stroke_round(s, r.x, r.y, r.w, r.h, 26, RGBA(255, 255, 255, 70));
    icone(s, ic, r.x + 26, r.y + 26, c);
    if (detail) {
        draw_text(s, font_bold, r.x + 48, r.y + 8, titre, c);
        draw_text(s, font_ui, r.x + 48, r.y + 28, detail, c);
    } else {
        draw_text(s, font_bold, r.x + 48, r.y + (r.h - font_bold->height) / 2, titre, c);
    }
}

static void dessiner_pastille(surface_t *s, surface_t *flou) {
    rect_t p = pastille();
    verre(s, flou, p, 15, RGBA(20, 16, 40, 90));
    uint32_t c = RGB(255, 255, 255), eteint = RGBA(255, 255, 255, 90);
    icone(s, net.avion ? I_AVION : I_RESEAU, p.x + 22, p.y + 15, net.configured || net.avion ? c : eteint);
    haut_parleur(s, p.x + 48, p.y + 15, snd_present() && snd_volume() ? c : eteint);
    marche_arret(s, p.x + 76, p.y + 16, c);
}

static void dessiner_panneau(surface_t *s, surface_t *flou) {
    rect_t p = panneau();
    shadow(s, p.x, p.y, p.w, p.h, 24, 18, 70);
    verre(s, flou, p, 24, sombre ? RGBA(24, 18, 48, 130) : RGBA(240, 244, 255, 150));

    /* heure et boutons ronds : capture, réglages, verrou, arrêt */
    rtc_time_t t;
    rtc_read(&t);
    char heure[8];
    snprintf(heure, sizeof heure, "%02d:%02d", (t.hour + tz_offset + 24) % 24, t.min);
    rect_t h = zone(12, 12, 96, 40);
    fill_round(s, h.x, h.y, h.w, h.h, 20, voile());
    draw_text_center(s, font_bold, h, heure, encre());
    for (int i = 0; i < 4; i++) {
        rect_t r = rond(i);
        int x = r.x + 20, y = r.y + 20;
        uint32_t c = i == 0 ? (encre() & 0xFFFFFF) | 0x70000000u : encre();
        fill_round(s, r.x, r.y, r.w, r.h, 20, voile());
        if (i == 0) {                                     /* capture (pas encore) */
            stroke_round(s, x - 8, y - 7, 16, 14, 3, c);
            stroke_round(s, x - 3, y - 3, 6, 6, 3, c);
        }
        if (i == 1) {                                     /* réglages */
            stroke_round(s, x - 7, y - 7, 14, 14, 7, c);
            fill_circle(s, x, y, 3, c);
            for (int k = -1; k <= 1; k += 2) { trait(s, x - 1, y + k * 9, x - 1, y + k * 7, c); trait(s, x + k * 9, y, x + k * 7, y, c); }
        }
        if (i == 2) {                                     /* verrou */
            stroke_round(s, x - 5, y - 9, 10, 12, 5, c);
            fill_round(s, x - 7, y - 2, 14, 11, 3, c);
        }
        if (i == 3) marche_arret(s, x, y, c);
    }

    /* son */
    rect_t b = barre_son();
    uint32_t pale = (encre() & 0xFFFFFF) | 0x60000000u;
    fill_round(s, b.x, b.y, b.w, b.h, 26, voile());
    haut_parleur(s, b.x + 28, b.y + 28, snd_present() ? encre() : pale);
    if (snd_present()) {
        int large = b.w - 72, plein = large * snd_volume() / 100;
        fill_round(s, b.x + 52, b.y + 24, large, 8, 4, RGBA(255, 255, 255, 60));
        if (plein) fill_round(s, b.x + 52, b.y + 24, plein < 8 ? 8 : plein, 8, 4, ACTIF);
    } else {
        draw_text(s, font_ui, b.x + 52, b.y + (b.h - font_ui->height) / 2, "Son : aucune carte", pale);
    }

    /* luminosité */
    b = barre_lum();
    fill_round(s, b.x, b.y, b.w, b.h, 26, voile());
    icone(s, I_NUIT, b.x + 28, b.y + 28, encre());
    int x0 = b.x + 52, large = b.w - 72;
    int plein = large * (luminosite - LUM_MIN) / (100 - LUM_MIN);
    fill_round(s, x0, b.y + 24, large, 8, 4, RGBA(255, 255, 255, 60));
    fill_round(s, x0, b.y + 24, plein < 8 ? 8 : plein, 8, 4, ACTIF);

    char adresse[16] = "hors ligne";
    if (net.configured) ip_str(net.ip, adresse);
    dessiner_tuile(s, 0, I_RESEAU, "Réseau", net.avion ? "coupé" : adresse, net.configured && !net.avion, true);
    dessiner_tuile(s, 1, I_BLUETOOTH, "Bluetooth", "non géré", false, false);
    dessiner_tuile(s, 2, I_NUIT, "Mode nuit", 0, nuit, true);
    dessiner_tuile(s, 3, I_STYLE, "Style sombre", 0, sombre, true);
    dessiner_tuile(s, 4, I_CLAVIER, "Clavier", kbd_azerty ? "AZERTY" : "QWERTY", false, true);
    dessiner_tuile(s, 5, I_AVION, "Mode avion", 0, net.avion, true);
}

static void dessiner_verrou(surface_t *s, surface_t *flou) {
    blit(s, flou, 0, 0);
    fill_rect(s, 0, 0, s->w, s->h, RGBA(10, 8, 30, 110));
    rtc_time_t t;
    rtc_read(&t);
    char heure[8];
    snprintf(heure, sizeof heure, "%02d:%02d", (t.hour + tz_offset + 24) % 24, t.min);
    logo_dessiner(s, s->w / 2 - 100, s->h / 2 - 260, 200);
    draw_text_center(s, font_big, (rect_t){ 0, s->h / 2 - 40, s->w, 36 }, heure, RGB(255, 255, 255));
    draw_text_center(s, font_ui, (rect_t){ 0, s->h / 2 + 6, s->w, 20 },
                     "Cliquez ou appuyez sur Entrée pour revenir", RGBA(255, 255, 255, 200));
}

void reglages_dessiner(surface_t *s, surface_t *fond_flou) {
    if (verrou) { dessiner_verrou(s, fond_flou); return; }
    dessiner_pastille(s, fond_flou);
    if (ouvert) dessiner_panneau(s, fond_flou);
}

void reglages_filtre(surface_t *s) {
    if (luminosite >= 100 && !nuit) return;
    uint32_t fr = luminosite * 256 / 100, fv = fr, fb = fr;
    if (nuit) { fv = fv * 85 / 100; fb = fb * 60 / 100; }     /* moins de bleu */
    for (int i = 0; i < s->w * s->h; i++) {
        uint32_t c = s->px[i];
        uint32_t r = ((c >> 16) & 255) * fr >> 8;
        uint32_t v = ((c >> 8) & 255) * fv >> 8;
        uint32_t b = (c & 255) * fb >> 8;
        s->px[i] = 0xFF000000u | (r << 16) | (v << 8) | b;
    }
}

/* ------------------------------------------------------------- événements */
static void choisir_volume(int x) {
    rect_t b = barre_son();
    snd_set_volume((x - (b.x + 52)) * 100 / (b.w - 72));
}

static void choisir_luminosite(int x) {
    rect_t b = barre_lum();
    int v = LUM_MIN + (x - (b.x + 52)) * (100 - LUM_MIN) / (b.w - 72);
    luminosite = v < LUM_MIN ? LUM_MIN : v > 100 ? 100 : v;
}

bool reglages_clic(int x, int y) {
    if (verrou) { verrou = false; return true; }
    if (dans(pastille(), x, y)) { ouvert = !ouvert; return true; }
    if (!ouvert) return false;
    if (!dans(panneau(), x, y)) { ouvert = false; return false; }

    if (dans(rond(0), x, y)) wm_notify("Capture d'écran : pas encore disponible.");
    if (dans(rond(1), x, y)) { ouvert = false; app_about(); }
    if (dans(rond(2), x, y)) { ouvert = false; verrou = true; }
    if (dans(rond(3), x, y)) { ouvert = false; power_off(); }
    if (dans(barre_son(), x, y)) {
        if (snd_present()) { regle_son = true; choisir_volume(x); }
        else wm_notify("Aucune carte son détectée.");
    }
    if (dans(barre_lum(), x, y)) { regle_lum = true; choisir_luminosite(x); }
    if (dans(tuile(0), x, y)) wm_notify(net.up ? net.card : "Aucune carte réseau détectée.");
    if (dans(tuile(1), x, y)) wm_notify("Le Bluetooth n'est pas géré par BTOS.");
    if (dans(tuile(2), x, y)) nuit = !nuit;
    if (dans(tuile(3), x, y)) sombre = !sombre;
    if (dans(tuile(4), x, y)) kbd_azerty = !kbd_azerty;
    if (dans(tuile(5), x, y)) net.avion = !net.avion;
    return true;
}

bool reglages_glisser(int x, int y) {
    (void)y;
    if (regle_son) {
        int ancien = snd_volume();
        choisir_volume(x);
        return snd_volume() != ancien;
    }
    if (!regle_lum) return false;
    int avant = luminosite;
    choisir_luminosite(x);
    return luminosite != avant;
}

void reglages_relacher(void) { regle_lum = regle_son = false; }

bool reglages_touche(int k) {
    if (verrou) {
        if (k == '\n') verrou = false;
        return true;
    }
    if (ouvert && k == 27) { ouvert = false; return true; }
    return false;
}

void reglages_fermer(void) { ouvert = false; }
bool reglages_verrouille(void) { return verrou; }
