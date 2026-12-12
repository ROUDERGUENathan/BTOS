/* BTOS — gestionnaire de fenêtres « Verre » : fond d'écran, fenêtres translucides,
 * dock, menu Démarrer, icônes du bureau, curseur. Tout est redessiné à chaque image
 * dans un tampon hors écran puis copié vers l'écran. */
#include "acpi.h"
#include "wm.h"
#include "vfs.h"
#include "net.h"
#include "reglages.h"
#include "logo.h"

static surface_t *wall, *wall_blur;
static window_t *windows;
static window_t *focused;
static int mx, my;
static uint8_t mbtn;
static bool dirty = true;
static bool menu_open;
static int last_minute = -1;

/* interactions en cours */
static window_t *drag_win, *resize_win, *capture_win;
static int drag_dx, drag_dy;
static int hover_btn_win_id = -1;      /* bouton de barre de titre survolé */
static window_t *hover_win;
static int hover_dock = -1, hover_menu = -1, hover_desk = -1;
static int sel_desk = -1;
static uint32_t last_click_tick; static int last_click_x, last_click_y;

static char notif[128]; static uint32_t notif_until;
char tz_name[8] = "Paris"; int tz_offset = 1;

static inline void outw(uint16_t p, uint16_t v) { __asm__ volatile("outw %0,%1" :: "a"(v), "Nd"(p)); }
void power_off(void) {
    acpi_off();                                          /* vrai PC */
    outw(0x604, 0x2000); outw(0xB004, 0x2000); outw(0x4004, 0x3400);
    wm_message_box("Arrêt", "Vous pouvez maintenant éteindre l'ordinateur.");
}
void reboot(void) {
    for (int i = 0; i < 100000 && (inb(0x64) & 2); i++) io_wait();   /* absent sur certains PC */
    outb(0x64, 0xFE);
    sleep_ms(200);
    acpi_reset();                               /* PC sans contrôleur clavier 8042 */
    outb(0xCF9, 0x06);                          /* puis le registre de réinitialisation du chipset */
    for (;;) __asm__ volatile("hlt");
}

void wm_dirty(void) { dirty = true; }

static void (*idle_fns[8])(void); static int nidle;
void wm_add_idle(void (*fn)(void)) { if (nidle < 8) idle_fns[nidle++] = fn; }
window_t *wm_focused(void) { return focused; }

bool wm_alive(window_t *w) {
    for (window_t *i = windows; i; i = i->next) if (i == w) return !w->closed;
    return false;
}

rect_t wm_client(window_t *w) {
    return (rect_t){ w->x + 8, w->y + TITLE_H, w->w - 16, w->h - TITLE_H - 8 };
}

/* ======================================================= fond d'écran */
/* Composition originale : dégradé nocturne + halos de lumière colorés « réfractés ». */
typedef struct { int x, y, r; int cr, cg, cb; } blob_t;

/* thèmes de fond d'écran : couleurs des 5 halos + dégradé (haut, bas) */
static const char *theme_names[] = { "violet", "ocean", "foret", "coucher", "nuit", 0 };
static const uint8_t themes[5][7][3] = {
    { {90,60,255}, {255,90,190}, {40,200,255}, {140,80,255}, {255,170,90}, {12,16,48}, {30,14,70} },
    { {40,120,255}, {40,220,230}, {60,170,255}, {20,90,200}, {120,240,220}, {8,20,48}, {10,40,70} },
    { {60,200,120}, {180,230,90}, {40,160,140}, {90,220,170}, {230,220,120}, {8,28,20}, {16,48,30} },
    { {255,120,60}, {255,80,140}, {255,190,90}, {200,70,160}, {255,220,140}, {40,14,30}, {70,24,40} },
    { {60,70,140}, {110,60,160}, {40,90,140}, {80,80,120}, {140,110,180}, {6,8,16}, {12,12,24} },
};
static int theme;

static void make_wallpaper(void) {
    int W = screen.w, H = screen.h;
    if (!wall) wall = surface_new(W, H);
    const uint8_t (*T)[3] = themes[theme];
    const blob_t blobs[] = {
        { W * 18 / 100, H * 30 / 100, W * 45 / 100, T[0][0], T[0][1], T[0][2] },
        { W * 80 / 100, H * 22 / 100, W * 40 / 100, T[1][0], T[1][1], T[1][2] },
        { W * 62 / 100, H * 85 / 100, W * 50 / 100, T[2][0], T[2][1], T[2][2] },
        { W * 35 / 100, H * 95 / 100, W * 30 / 100, T[3][0], T[3][1], T[3][2] },
        { W * 95 / 100, H * 70 / 100, W * 25 / 100, T[4][0], T[4][1], T[4][2] },
    };
    for (int y = 0; y < H; y++) {
        int t = y * 255 / H;
        int br = T[5][0] + (T[6][0] - T[5][0]) * t / 255, bg = T[5][1] + (T[6][1] - T[5][1]) * t / 255, bb = T[5][2] + (T[6][2] - T[5][2]) * t / 255;
        for (int x = 0; x < W; x++) {
            int r = br, g = bg, b = bb;
            for (unsigned i = 0; i < sizeof blobs / sizeof *blobs; i++) {
                const blob_t *o = &blobs[i];
                int dx = x - o->x, dy = (y - o->y) * 5 / 4;
                int d2 = dx * dx + dy * dy, r2 = o->r * o->r;
                if (d2 >= r2) continue;
                int f = 255 - d2 * 255 / r2;           /* 0..255 */
                f = f * f / 255;
                f = f * 150 / 255;
                r += o->cr * f / 255; g += o->cg * f / 255; b += o->cb * f / 255;
            }
            /* fine bande de lumière diagonale */
            int band = (x + y * 2) - W;
            if (band > -60 && band < 60) {
                int k = 60 - (band < 0 ? -band : band);
                r += k / 3; g += k / 3; b += k / 3;
            }
            wall->px[y * W + x] = RGB(r > 255 ? 255 : r, g > 255 ? 255 : g, b > 255 ? 255 : b);
        }
    }
    if (!wall_blur) wall_blur = surface_new(W, H);
    memcpy(wall_blur->px, wall->px, W * H * 4);
    blur(wall_blur, 22, 3);
}

/* ======================================================= icônes */
static void brush(surface_t *s, int x0, int y0, int x1, int y1, int r, uint32_t c) {
    int dx = x1 - x0, dy = y1 - y0;
    int n = (dx < 0 ? -dx : dx) > (dy < 0 ? -dy : dy) ? (dx < 0 ? -dx : dx) : (dy < 0 ? -dy : dy);
    if (!n) n = 1;
    for (int i = 0; i <= n; i++) fill_circle(s, x0 + dx * i / n, y0 + dy * i / n, r, c);
}

static void icon_base(surface_t *s, int x, int y, int sz, uint32_t top, uint32_t bot) {
    int r = sz * 26 / 100;
    fill_round_grad(s, x, y, sz, sz, r, top, bot);
    fill_round(s, x + 1, y + 1, sz - 2, sz / 2, r, RGBA(255, 255, 255, 40));
    stroke_round(s, x, y, sz, sz, r, RGBA(255, 255, 255, 90));
}

void draw_icon(surface_t *s, int type, int x, int y, int sz) {
    int u = sz;                         /* unité */
    int lw = sz / 20 > 1 ? sz / 20 : 1;
    switch (type) {
    case ICON_TERMINAL:
        icon_base(s, x, y, sz, RGB(58, 63, 92), RGB(20, 22, 36));
        brush(s, x + u * 24 / 100, y + u * 34 / 100, x + u * 42 / 100, y + u * 50 / 100, lw, RGB(126, 230, 186));
        brush(s, x + u * 42 / 100, y + u * 50 / 100, x + u * 24 / 100, y + u * 66 / 100, lw, RGB(126, 230, 186));
        brush(s, x + u * 50 / 100, y + u * 68 / 100, x + u * 74 / 100, y + u * 68 / 100, lw, RGB(220, 230, 255));
        break;
    case ICON_FILES:
        icon_base(s, x, y, sz, RGB(96, 165, 255), RGB(52, 92, 230));
        fill_round(s, x + u * 20 / 100, y + u * 28 / 100, u * 26 / 100, u * 14 / 100, u / 25 + 1, RGBA(255, 255, 255, 200));
        fill_round(s, x + u * 20 / 100, y + u * 34 / 100, u * 60 / 100, u * 40 / 100, u / 16 + 1, RGBA(255, 255, 255, 235));
        break;
    case ICON_FOLDER:
        fill_round(s, x + u * 8 / 100, y + u * 16 / 100, u * 38 / 100, u * 20 / 100, u / 14 + 1, RGB(240, 168, 40));
        fill_round(s, x + u * 8 / 100, y + u * 24 / 100, u * 84 / 100, u * 62 / 100, u / 10 + 1, RGB(255, 196, 70));
        fill_round(s, x + u * 8 / 100, y + u * 24 / 100, u * 84 / 100, u * 20 / 100, u / 10 + 1, RGBA(255, 255, 255, 60));
        break;
    case ICON_NOTES:
        icon_base(s, x, y, sz, RGB(255, 251, 235), RGB(244, 233, 200));
        fill_round(s, x + 1, y + 1, sz - 2, u * 22 / 100, sz * 26 / 100, RGB(255, 200, 60));
        fill_rect(s, x + 1, y + u * 12 / 100, sz - 2, u * 12 / 100, RGB(255, 200, 60));
        for (int i = 0; i < 4; i++)
            fill_rect(s, x + u * 20 / 100, y + u * (38 + i * 13) / 100, u * (i == 3 ? 36 : 60) / 100, lw, RGBA(90, 80, 60, 160));
        break;
    case ICON_ABOUT:
        icon_base(s, x, y, sz, RGB(178, 120, 255), RGB(102, 64, 220));
        fill_circle(s, x + u / 2, y + u * 30 / 100, u * 7 / 100 + 1, RGB(255, 255, 255));
        fill_round(s, x + u * 43 / 100, y + u * 44 / 100, u * 14 / 100 + 1, u * 34 / 100, u / 16 + 1, RGB(255, 255, 255));
        break;
    case ICON_EXE:
        icon_base(s, x, y, sz, RGB(80, 220, 230), RGB(30, 130, 200));
        fill_round(s, x + u * 18 / 100, y + u * 24 / 100, u * 64 / 100, u * 52 / 100, u / 14 + 1, RGBA(255, 255, 255, 235));
        fill_rect(s, x + u * 18 / 100, y + u * 36 / 100, u * 64 / 100, lw, RGBA(30, 130, 200, 200));
        fill_circle(s, x + u * 26 / 100, y + u * 30 / 100, u / 30 + 1, RGB(255, 95, 87));
        break;
    case ICON_TEXT:
    case ICON_FILE:
        fill_round(s, x + u * 18 / 100, y + u * 8 / 100, u * 64 / 100, u * 84 / 100, u / 12 + 1, RGB(250, 251, 255));
        stroke_round(s, x + u * 18 / 100, y + u * 8 / 100, u * 64 / 100, u * 84 / 100, u / 12 + 1, RGBA(0, 0, 0, 50));
        if (type == ICON_TEXT)
            for (int i = 0; i < 4; i++)
                fill_rect(s, x + u * 28 / 100, y + u * (30 + i * 14) / 100, u * (i == 3 ? 26 : 44) / 100, lw, RGBA(80, 100, 160, 170));
        break;
    case ICON_BROWSER: {
        icon_base(s, x, y, sz, RGB(90, 200, 255), RGB(70, 90, 240));
        int cx = x + u / 2, cy = y + u / 2, r = u * 30 / 100;
        uint32_t c = RGBA(255, 255, 255, 235);
        for (int k = 0; k < lw + 1; k++) stroke_round(s, cx - r + k, cy - r + k, 2 * (r - k), 2 * (r - k), r - k, c);
        for (int k = 0; k < lw; k++) stroke_round(s, cx - r * 45 / 100 + k, cy - r + k, 2 * (r * 45 / 100 - k), 2 * (r - k), r * 45 / 100 - k, c);
        fill_rect(s, cx - r, cy - lw / 2, 2 * r, lw, c);
        fill_rect(s, cx - lw / 2, cy - r, lw, 2 * r, c);
        fill_rect(s, cx - r * 85 / 100, cy - r / 2, r * 170 / 100, lw > 1 ? lw - 1 : 1, c);
        fill_rect(s, cx - r * 85 / 100, cy + r / 2, r * 170 / 100, lw > 1 ? lw - 1 : 1, c);
        break;
    }
    case ICON_SCREEN: {                     /* moniteur avec flèches d'agrandissement */
        icon_base(s, x, y, sz, RGB(120, 140, 170), RGB(60, 74, 110));
        fill_round(s, x + u * 18 / 100, y + u * 24 / 100, u * 64 / 100, u * 42 / 100, u / 20 + 1, RGBA(255, 255, 255, 235));
        fill_round(s, x + u * 23 / 100, y + u * 29 / 100, u * 54 / 100, u * 32 / 100, u / 30 + 1, RGB(90, 200, 255));
        fill_rect(s, x + u * 46 / 100, y + u * 66 / 100, u * 8 / 100 + 1, u * 8 / 100, RGBA(255, 255, 255, 235));
        fill_round(s, x + u * 34 / 100, y + u * 73 / 100, u * 32 / 100, u * 6 / 100 + 1, 2, RGBA(255, 255, 255, 235));
        break;
    }
    case ICON_DISK: {                       /* disque dur : boîtier gris + voyant bleu */
        icon_base(s, x, y, sz, RGB(150, 160, 180), RGB(80, 90, 112));
        fill_round(s, x + u * 18 / 100, y + u * 30 / 100, u * 64 / 100, u * 40 / 100, u / 12 + 1, RGBA(255, 255, 255, 235));
        fill_rect(s, x + u * 26 / 100, y + u * 52 / 100, u * 30 / 100, u * 4 / 100 + 1, RGB(150, 160, 180));
        fill_round(s, x + u * 64 / 100, y + u * 49 / 100, u * 9 / 100 + 1, u * 9 / 100 + 1, u * 5 / 100 + 1, RGB(80, 120, 255));
        break;
    }
    case ICON_YOUTUBE: {                    /* rectangle rouge arrondi + triangle « lecture » */
        icon_base(s, x, y, sz, RGB(255, 72, 72), RGB(200, 0, 0));
        int cx = x + u * 54 / 100, cy = y + u / 2, h = u * 34 / 100;
        for (int k = 0; k < h; k++) {               /* triangle pointe à droite */
            int half = (h - k) / 2;
            fill_rect(s, cx - h / 2 + k, cy - half, 1, 2 * half + 1, RGB(255, 255, 255));
        }
        break;
    }
    case ICON_REMOTE: {                     /* écran + flèche : affichage d'un autre ordinateur */
        icon_base(s, x, y, sz, RGB(255, 120, 120), RGB(210, 50, 80));
        fill_round(s, x + u * 18 / 100, y + u * 24 / 100, u * 64 / 100, u * 42 / 100, u / 16 + 1, RGBA(255, 255, 255, 240));
        fill_rect(s, x + u * 44 / 100, y + u * 66 / 100, u * 12 / 100, u * 8 / 100, RGBA(255, 255, 255, 240));
        fill_rect(s, x + u * 32 / 100, y + u * 74 / 100, u * 36 / 100, lw, RGBA(255, 255, 255, 240));
        int cx = x + u / 2, cy = y + u * 45 / 100;
        for (int k = 0; k <= u * 12 / 100; k++) fill_rect(s, cx - u * 5 / 100, cy - u * 12 / 100 + k, k * 2 / 3 + 1, 1, RGB(210, 50, 80));
        for (int k = 0; k <= u * 12 / 100; k++) fill_rect(s, cx - u * 5 / 100, cy + u * 12 / 100 - k, k * 2 / 3 + 1, 1, RGB(210, 50, 80));
        break;
    }
    case ICON_AI: {                         /* bulle de discussion avec une étincelle */
        icon_base(s, x, y, sz, RGB(120, 230, 200), RGB(40, 150, 200));
        fill_round(s, x + u * 16 / 100, y + u * 20 / 100, u * 68 / 100, u * 48 / 100, u / 7 + 1, RGBA(255, 255, 255, 240));
        for (int k = 0; k < u * 14 / 100; k++) fill_rect(s, x + u * 26 / 100, y + u * 66 / 100 + k, u * 14 / 100 - k, 1, RGBA(255, 255, 255, 240));
        int cx = x + u / 2, cy = y + u * 44 / 100, r = u * 13 / 100;
        for (int k = -r; k <= r; k++) { int ww = (r - (k < 0 ? -k : k)) / 3 + 1; fill_rect(s, cx - ww, cy + k, ww * 2 + 1, 1, RGB(40, 150, 200)); fill_rect(s, cx + k, cy - ww, 1, ww * 2 + 1, RGB(40, 150, 200)); }
        break;
    }
    case ICON_PRISM:                     /* le logo BTOS, sur une tuile sombre */
        icon_base(s, x, y, sz, RGB(44, 54, 104), RGB(14, 18, 44));
        logo_dessiner(s, x, y, sz);
        break;
    }
}

/* ======================================================= fenêtres */
window_t *wm_open(const char *title, int icon, int w, int h) {
    window_t *win = kcalloc(sizeof *win);
    strncpy(win->title, title, sizeof win->title);
    win->icon = icon;
    win->w = w; win->h = h;
    static int cascade;
    win->x = (screen.w - w) / 2 + 40 + cascade * 30;
    win->y = (screen.h - h) / 2 - 70 + cascade * 26;
    if (win->x < 120) win->x = 120;
    if (win->x + w > screen.w - 10) win->x = screen.w - w - 10 > 10 ? screen.w - w - 10 : 10;
    if (win->y < 10) win->y = 10;
    cascade = (cascade + 1) % 6;
    win->resizable = true;
    if (!windows) windows = win;
    else { window_t *t = windows; while (t->next) t = t->next; t->next = win; }
    focused = win;
    dirty = true;
    return win;
}

static void unlink(window_t *w) {
    if (windows == w) windows = w->next;
    else for (window_t *t = windows; t; t = t->next) if (t->next == w) { t->next = w->next; break; }
    w->next = 0;
}

static window_t *top_visible(void) {
    window_t *r = 0;
    for (window_t *t = windows; t; t = t->next) if (!t->minimized && !t->closed) r = t;
    return r;
}

void wm_close(window_t *w) {
    if (!wm_alive(w)) return;
    w->closed = true;
    if (w->on_close) w->on_close(w);
    unlink(w);
    if (capture_win == w) capture_win = 0;
    if (drag_win == w) drag_win = 0;
    if (resize_win == w) resize_win = 0;
    if (hover_win == w) hover_win = 0;
    if (focused == w) focused = top_visible();
    /* La structure n'est pas libérée : un .exe ou une boîte modale peut encore la référencer. */
    dirty = true;
}

void wm_focus(window_t *w) {
    if (!w) return;
    w->minimized = false;
    unlink(w);
    if (!windows) windows = w;
    else { window_t *t = windows; while (t->next) t = t->next; t->next = w; }
    focused = w;
    dirty = true;
}

/* change la taille de l'écran et réarrange le bureau ; faux si la carte graphique refuse */
bool wm_set_resolution(int w, int h) {
    if (w == screen.w && h == screen.h) return true;
    if (!gfx_set_mode(w, h)) return false;
    surface_free(wall); surface_free(wall_blur); wall = wall_blur = 0;
    make_wallpaper();
    for (window_t *t = windows; t; t = t->next) {
        if (t->maximized) { t->x = 6; t->y = 6; t->w = screen.w - 12; t->h = screen.h - 86; continue; }
        if (t->w > screen.w - 12) t->w = screen.w - 12;
        if (t->h > screen.h - 86) t->h = screen.h - 86;
        if (t->x + t->w > screen.w - 6) t->x = screen.w - 6 - t->w;
        if (t->y + t->h > screen.h - 80) t->y = screen.h - 80 - t->h;
        if (t->x < 6) t->x = 6;
        if (t->y < 6) t->y = 6;
    }
    if (mx >= screen.w) mx = screen.w - 1;
    if (my >= screen.h) my = screen.h - 1;
    dirty = true;
    return true;
}

static void toggle_max(window_t *w) {
    if (w->maximized) { w->x = w->sx; w->y = w->sy; w->w = w->sw; w->h = w->sh; w->maximized = false; }
    else {
        w->sx = w->x; w->sy = w->y; w->sw = w->w; w->sh = w->h;
        w->x = 6; w->y = 44; w->w = screen.w - 12; w->h = screen.h - 124;
        w->maximized = true;
    }
    dirty = true;
}

/* boutons de la barre de titre : 0 = fermer, 1 = agrandir, 2 = réduire */
static void title_btn(window_t *w, int i, int *cx, int *cy) {
    *cx = w->x + w->w - 24 - i * 32;
    *cy = w->y + TITLE_H / 2 + 1;
}
static int title_btn_count(window_t *w) { return w->dialog ? 1 : 3; }

static int hit_title_btn(window_t *w, int x, int y) {
    for (int i = 0; i < title_btn_count(w); i++) {
        int cx, cy; title_btn(w, i, &cx, &cy);
        if ((x - cx) * (x - cx) + (y - cy) * (y - cy) <= 13 * 13) return i;
    }
    return -1;
}

static void paint_window(window_t *w) {
    bool foc = w == focused;
    int x = w->x, y = w->y, W = w->w, H = w->h;
    shadow(&screen, x, y, W, H, WIN_RADIUS, foc ? 22 : 14, foc ? 70 : 40);
    blit_round_from(&screen, wall_blur, x, y, W, H, WIN_RADIUS);                 /* verre dépoli */
    fill_round(&screen, x, y, W, H, WIN_RADIUS, foc ? RGBA(255, 255, 255, 120) : RGBA(235, 240, 250, 95));
    fill_round(&screen, x, y, W, TITLE_H + 4, WIN_RADIUS, RGBA(255, 255, 255, foc ? 60 : 30));   /* reflet haut */
    stroke_round(&screen, x, y, W, H, WIN_RADIUS, RGBA(255, 255, 255, foc ? 170 : 110));
    stroke_round(&screen, x - 1, y - 1, W + 2, H + 2, WIN_RADIUS + 1, RGBA(0, 0, 0, 40));

    draw_icon(&screen, w->icon, x + 14, y + 10, 20);
    set_clip(&screen, (rect_t){ x, y, W - 34 * title_btn_count(w) - 10, TITLE_H });
    draw_text(&screen, font_bold, x + 42, y + (TITLE_H - font_bold->height) / 2 + 1, w->title,
              foc ? RGB(22, 26, 40) : RGBA(30, 36, 56, 170));
    reset_clip(&screen);

    for (int i = 0; i < title_btn_count(w); i++) {
        int cx, cy; title_btn(w, i, &cx, &cy);
        bool hov = hover_win == w && hover_btn_win_id == i;
        uint32_t bg = hov ? (i == 0 ? RGB(232, 72, 85) : RGBA(255, 255, 255, 200)) : RGBA(255, 255, 255, 70);
        uint32_t fg = hov && i == 0 ? RGB(255, 255, 255) : RGB(40, 46, 66);
        fill_circle(&screen, cx, cy, 11, bg);
        if (i == 0) { draw_line(&screen, cx - 4, cy - 4, cx + 4, cy + 4, fg); draw_line(&screen, cx - 4, cy + 4, cx + 4, cy - 4, fg);
                      draw_line(&screen, cx - 3, cy - 4, cx + 4, cy + 3, fg); draw_line(&screen, cx - 4, cy + 3, cx + 3, cy - 4, fg); }
        if (i == 1) stroke_round(&screen, cx - 4, cy - 4, 9, 9, 2, fg);
        if (i == 2) fill_rect(&screen, cx - 4, cy, 9, 2, fg);
    }

    rect_t c = wm_client(w);
    set_clip(&screen, c);
    if (w->paint) w->paint(w, &screen, c);
    reset_clip(&screen);
    if (w->resizable && !w->maximized)
        for (int i = 0; i < 3; i++)
            draw_line(&screen, x + W - 6 - i * 4, y + H - 3, x + W - 3, y + H - 6 - i * 4, RGBA(40, 46, 66, 90));
}

/* ======================================================= bureau, dock, menu */
typedef struct { const char *label; int icon; const char *target; } launcher_t;
static const launcher_t desk_items[] = {
    { "Terminal", ICON_TERMINAL, "app:terminal" },
    { "Fichiers", ICON_FILES, "app:files" },
    { "BTNav", ICON_BROWSER, "app:browser" },
    { "YouTube", ICON_YOUTUBE, "app:youtube" },
    { "Chrome distant", ICON_REMOTE, "app:remote" },
    { "BTIA", ICON_AI, "app:ai" },
    { "Bloc-notes", ICON_NOTES, "app:notes" },
    { "Bonjour.exe", ICON_EXE, "/Programmes/bonjour.exe" },
    { "Lisez-moi", ICON_TEXT, "/Documents/Lisez-moi.txt" },
};
#define NDESK (int)(sizeof desk_items / sizeof *desk_items)
static const launcher_t pinned[] = {
    { "Terminal", ICON_TERMINAL, "app:terminal" },
    { "BTNav", ICON_BROWSER, "app:browser" },
    { "YouTube", ICON_YOUTUBE, "app:youtube" },
    { "BTIA", ICON_AI, "app:ai" },
    { "Fichiers", ICON_FILES, "app:files" },
    { "Bloc-notes", ICON_NOTES, "app:notes" },
    { "À propos", ICON_ABOUT, "app:about" },
};
#define NPIN 7
static const launcher_t menu_items[] = {
    { "BTIA (IA locale)", ICON_AI, "app:ai" },
    { "BTNav (web)", ICON_BROWSER, "app:browser" },
    { "YouTube", ICON_YOUTUBE, "app:youtube" },
    { "Chrome distant (écran du PC)", ICON_REMOTE, "app:remote" },
    { "Taille de l'écran", ICON_SCREEN, "app:screen" },
    { "Installer BTOS sur le disque", ICON_DISK, "app:installer" },
    { "Terminal", ICON_TERMINAL, "app:terminal" },
    { "Fichiers", ICON_FILES, "app:files" },
    { "Bloc-notes", ICON_NOTES, "app:notes" },
    { "Bonjour.exe (console)", ICON_EXE, "/Programmes/bonjour.exe" },
    { "Fenetre.exe (graphique)", ICON_EXE, "/Programmes/fenetre.exe" },
    { "À propos de BTOS", ICON_ABOUT, "app:about" },
};
#define NMENU 12

static void launch(const char *t) {
    if (!strcmp(t, "app:terminal")) app_terminal();
    else if (!strcmp(t, "app:files")) app_files("/");
    else if (!strcmp(t, "app:notes")) app_notes(0);
    else if (!strcmp(t, "app:about")) app_about();
    else if (!strcmp(t, "app:browser")) app_browser(0);
    else if (!strcmp(t, "app:youtube")) app_youtube();
    else if (!strcmp(t, "app:screen")) app_screen();
    else if (!strcmp(t, "app:installer")) app_installer();
    else if (!strcmp(t, "app:remote")) app_remote(0);
    else if (!strcmp(t, "app:ai")) app_ai();
    else open_path(t, 0);
}

/* icônes du bureau en colonnes, selon la hauteur de l'écran (le dock reste libre) */
static rect_t desk_rect(int i) {
    int per_col = (screen.h - 90) / 84; if (per_col < 1) per_col = 1;
    return (rect_t){ 18 + (i / per_col) * 96, 10 + (i % per_col) * 84, 88, 82 };
}

/* éléments du dock : 0 = Démarrer, 1..NPIN = épinglés, puis fenêtres non épinglées */
#define DOCK_ITEM 46
#define DOCK_GAP 8
static window_t *dock_extra[16]; static int ndock_extra;

static int pinned_for(window_t *w) {
    if (w->dialog) return -2;
    for (int i = 0; i < NPIN; i++) if (pinned[i].icon == w->icon) return i;
    return -1;
}

static rect_t dock_rect(void) {
    ndock_extra = 0;
    for (window_t *t = windows; t && ndock_extra < 16; t = t->next)
        if (pinned_for(t) == -1) dock_extra[ndock_extra++] = t;
    int n = 1 + NPIN + ndock_extra;
    int w = n * (DOCK_ITEM + DOCK_GAP) + DOCK_GAP + (ndock_extra ? 14 : 0) + 14;
    int x = (screen.w - w) / 2;
    if (x + w > screen.w - 160) x = screen.w - 160 - w;    /* petit écran : on laisse la place à l'horloge */
    if (x < 8) x = 8;
    return (rect_t){ x, screen.h - 70, w, 62 };
}

static rect_t dock_item(int i) {
    rect_t d = dock_rect();
    int x = d.x + DOCK_GAP + i * (DOCK_ITEM + DOCK_GAP);
    if (i >= 1) x += 14;
    if (i >= 1 + NPIN) x += 14;
    return (rect_t){ x, d.y + 8, DOCK_ITEM, DOCK_ITEM };
}

/* le menu s'adapte à la hauteur de l'écran : les éléments se resserrent si la place manque */
static int menu_step(void) {
    rect_t d = dock_rect();
    int avail = d.y - 12 - 8, step = (avail - 88 - 66) / NMENU;
    return step > 46 ? 46 : (step < 30 ? 30 : step);
}
static rect_t menu_rect(void) {
    rect_t d = dock_rect();
    int h = 88 + NMENU * menu_step() + 66;
    return (rect_t){ d.x, d.y - 12 - h, 320, h };
}
static rect_t menu_item(int i) { rect_t m = menu_rect(); int st = menu_step(); return (rect_t){ m.x + 12, m.y + 88 + i * st, m.w - 24, st - 4 }; }
static rect_t menu_power(int i) { rect_t m = menu_rect(); return (rect_t){ m.x + 12 + i * 150, m.y + m.h - 54, 144, 40 }; }

static void glass_panel(rect_t r, int rad, int tint) {
    shadow(&screen, r.x, r.y, r.w, r.h, rad, 16, 60);
    blit_round_from(&screen, wall_blur, r.x, r.y, r.w, r.h, rad);
    fill_round(&screen, r.x, r.y, r.w, r.h, rad, RGBA(255, 255, 255, tint));
    stroke_round(&screen, r.x, r.y, r.w, r.h, rad, RGBA(255, 255, 255, 160));
}

static int weekday(int y, int m, int d) {
    static const int t[] = { 0, 3, 2, 5, 0, 3, 5, 1, 4, 6, 2, 4 };
    if (m < 3) y--;
    return (y + y / 4 - y / 100 + y / 400 + t[m - 1] + d) % 7;
}

static void local_time(rtc_time_t *t) {
    rtc_read(t);
    t->hour += tz_offset;
    static const int mdays[] = { 31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31 };
    if (t->hour >= 24) {
        t->hour -= 24; t->day++;
        int md = mdays[t->month - 1] + (t->month == 2 && t->year % 4 == 0);
        if (t->day > md) { t->day = 1; if (++t->month > 12) { t->month = 1; t->year++; } }
    } else if (t->hour < 0) { t->hour += 24; if (--t->day < 1) { if (--t->month < 1) { t->month = 12; t->year--; } t->day = mdays[t->month - 1]; } }
}

void wm_date_longue(char *out, int n) {
    static const char *jours[] = { "dimanche", "lundi", "mardi", "mercredi", "jeudi", "vendredi", "samedi" };
    static const char *mois[] = { "janvier", "février", "mars", "avril", "mai", "juin", "juillet", "août",
                                  "septembre", "octobre", "novembre", "décembre" };
    rtc_time_t t; local_time(&t);
    snprintf(out, n, "%s %d %s · %02d:%02d", jours[weekday(t.year, t.month, t.day)], t.day, mois[(t.month - 1) % 12], t.hour, t.min);
}

static void paint_desktop(void) {
    memcpy(screen.px, wall->px, screen.w * screen.h * 4);
    for (int i = 0; i < NDESK; i++) {
        rect_t r = desk_rect(i);
        if (sel_desk == i || hover_desk == i)
            fill_round(&screen, r.x, r.y, r.w, r.h, 12, RGBA(255, 255, 255, sel_desk == i ? 70 : 35));
        draw_icon(&screen, desk_items[i].icon, r.x + 22, r.y + 6, 44);
        rect_t tr = { r.x - 4, r.y + 54, r.w + 8, 24 };
        draw_text_center(&screen, font_ui, (rect_t){ tr.x + 1, tr.y + 1, tr.w, tr.h }, desk_items[i].label, RGBA(0, 0, 0, 140));
        draw_text_center(&screen, font_ui, tr, desk_items[i].label, RGB(255, 255, 255));
    }
}

static void paint_dock(void) {
    rect_t d = dock_rect();
    glass_panel(d, 22, 70);
    for (int i = 0; i < 1 + NPIN + ndock_extra; i++) {
        rect_t r = dock_item(i);
        bool active = false, running = false;
        int icon;
        if (i == 0) { icon = ICON_PRISM; active = menu_open; }
        else if (i <= NPIN) {
            icon = pinned[i - 1].icon;
            for (window_t *t = windows; t; t = t->next) if (pinned_for(t) == i - 1) { running = true; if (t == focused) active = true; }
        } else { icon = dock_extra[i - 1 - NPIN]->icon; running = true; active = dock_extra[i - 1 - NPIN] == focused; }
        if (active || hover_dock == i)
            fill_round(&screen, r.x - 3, r.y - 3, r.w + 6, r.h + 6, 14, RGBA(255, 255, 255, active ? 110 : 60));
        if (i == 0) {
            fill_round(&screen, r.x, r.y, r.w, r.h, 12, RGBA(30, 40, 90, 150));
            draw_icon(&screen, ICON_PRISM, r.x + 5, r.y + 5, 36);
        } else draw_icon(&screen, icon, r.x + 4, r.y + 4, 38);
        if (running) fill_circle(&screen, r.x + r.w / 2, r.y + r.h + 4, 2, RGB(255, 255, 255));
    }
    /* séparateurs */
    rect_t a = dock_item(1);
    fill_rect(&screen, a.x - 11, d.y + 14, 1, d.h - 28, RGBA(255, 255, 255, 120));
    if (ndock_extra) { rect_t b = dock_item(1 + NPIN); fill_rect(&screen, b.x - 11, d.y + 14, 1, d.h - 28, RGBA(255, 255, 255, 120)); }

    /* horloge */
    rtc_time_t t; local_time(&t);
    static const char *jours[] = { "dim.", "lun.", "mar.", "mer.", "jeu.", "ven.", "sam." };
    static const char *mois[] = { "janv.", "févr.", "mars", "avr.", "mai", "juin", "juil.", "août", "sept.", "oct.", "nov.", "déc." };
    char hm[16], date[32];
    snprintf(hm, sizeof hm, "%02d:%02d", t.hour, t.min);
    snprintf(date, sizeof date, "%s %d %s", jours[weekday(t.year, t.month, t.day)], t.day, mois[(t.month - 1) % 12]);
    rect_t c = { screen.w - 150, d.y, 136, d.h };
    glass_panel(c, 22, 70);
    draw_text_center(&screen, font_bold, (rect_t){ c.x, c.y + 8, c.w, 22 }, hm, RGB(20, 24, 40));
    draw_text_center(&screen, font_ui, (rect_t){ c.x, c.y + 32, c.w, 20 }, date, RGBA(20, 24, 40, 190));
    fill_circle(&screen, c.x + 16, c.y + 19, 4, net.configured ? RGB(60, 200, 120) : RGBA(20, 24, 40, 90));
}

static void paint_menu(void) {
    rect_t m = menu_rect();
    glass_panel(m, 20, 150);
    draw_icon(&screen, ICON_PRISM, m.x + 18, m.y + 16, 48);
    draw_text(&screen, font_big, m.x + 76, m.y + 14, "BTOS", RGB(20, 24, 40));
    draw_text(&screen, font_ui, m.x + 78, m.y + 50, "Bonjour ! Que voulez-vous faire ?", RGBA(20, 24, 40, 170));
    fill_rect(&screen, m.x + 16, m.y + 78, m.w - 32, 1, RGBA(20, 24, 40, 40));
    for (int i = 0; i < NMENU; i++) {
        rect_t r = menu_item(i);
        if (hover_menu == i) fill_round(&screen, r.x, r.y, r.w, r.h, 10, RGBA(255, 255, 255, 150));
        int is = r.h - 8 < 30 ? r.h - 8 : 30;
        draw_icon(&screen, menu_items[i].icon, r.x + 8 + (30 - is) / 2, r.y + (r.h - is) / 2, is);
        draw_text(&screen, font_ui, r.x + 50, r.y + (r.h - font_ui->height) / 2, menu_items[i].label, RGB(20, 24, 40));
    }
    const char *pw[] = { "Redémarrer", "Éteindre" };
    for (int i = 0; i < 2; i++) {
        rect_t r = menu_power(i);
        fill_round(&screen, r.x, r.y, r.w, r.h, 10, hover_menu == 100 + i ? RGBA(255, 255, 255, 190) : RGBA(255, 255, 255, 90));
        draw_text_center(&screen, font_ui, r, pw[i], i ? RGB(190, 40, 60) : RGB(20, 24, 40));
    }
}

/* curseur : flèche dessinée à la main (1 = contour, 2 = remplissage) */
static const char *cursor_shape[] = {
    "1", "11", "121", "1221", "12221", "122221", "1222221", "12222221", "122222221",
    "1222222221", "12222222221", "122222211111", "1222122221", "122112221", "12101222", "1100 1221",
    "100  1221", "     1221", "      11",
};
/* Le curseur n'est jamais dessiné dans le tampon : il est posé directement à l'écran.
 * Un simple mouvement de souris ne coûte donc que la recopie de 2 petites zones,
 * au lieu de recomposer tout le bureau (gain de fluidité important). */
static int cur_x = -100, cur_y = -100;
static void paint_cursor(void) {
    for (int j = 0; j < 19; j++)
        for (int i = 0; cursor_shape[j][i]; i++) {
            char c = cursor_shape[j][i];
            if (c == '1') gfx_fb_plot(mx + i, my + j, RGB(25, 28, 40));
            if (c == '2') gfx_fb_plot(mx + i, my + j, RGB(255, 255, 255));
        }
    cur_x = mx; cur_y = my;
}
static void move_cursor(void) {
    gfx_present_rect(cur_x, cur_y, 14, 20);
    paint_cursor();
}

static void paint_notif(void) {
    if (!notif[0] || (int32_t)(ticks - notif_until) > 0) { notif[0] = 0; return; }
    int w = text_width(font_ui, notif) + 40;
    rect_t r = { screen.w - w - 120, 8, w, 36 };
    glass_panel(r, 14, 150);
    draw_text_center(&screen, font_ui, r, notif, RGB(20, 24, 40));
}

void wm_notify(const char *text) {
    strncpy(notif, text, sizeof notif);
    notif_until = ticks + 300;
    dirty = true;
}

static void redraw(void) {
    paint_desktop();
    for (window_t *w = windows; w; w = w->next) if (!w->minimized) paint_window(w);
    paint_dock();
    if (menu_open) paint_menu();
    reglages_dessiner(&screen, wall_blur);
    if (!reglages_verrouille()) paint_notif();
    reglages_filtre(&screen);
    gfx_present();
    paint_cursor();
    dirty = false;
}

/* ======================================================= événements */
static bool in(rect_t r, int x, int y) { return x >= r.x && y >= r.y && x < r.x + r.w && y < r.y + r.h; }

static window_t *window_at(int x, int y) {
    window_t *r = 0;
    for (window_t *w = windows; w; w = w->next)
        if (!w->minimized && x >= w->x && y >= w->y && x < w->x + w->w && y < w->y + w->h) r = w;
    return r;
}

static void dock_click(int i) {
    if (i == 0) { menu_open = !menu_open; return; }
    menu_open = false;
    if (i > NPIN) {
        window_t *w = dock_extra[i - 1 - NPIN];
        if (w == focused && !w->minimized) { w->minimized = true; focused = top_visible(); }
        else wm_focus(w);
        return;
    }
    window_t *found = 0;
    for (window_t *t = windows; t; t = t->next) if (pinned_for(t) == i - 1) found = t;
    if (!found) { launch(pinned[i - 1].target); return; }
    if (found == focused && !found->minimized) { found->minimized = true; focused = top_visible(); }
    else wm_focus(found);
}

static void on_down(int x, int y, bool dbl) {
    if (reglages_clic(x, y)) { menu_open = false; return; }
    if (menu_open) {
        rect_t m = menu_rect();
        if (in(m, x, y)) {
            for (int i = 0; i < NMENU; i++) if (in(menu_item(i), x, y)) { menu_open = false; launch(menu_items[i].target); }
            if (in(menu_power(0), x, y)) reboot();
            if (in(menu_power(1), x, y)) { menu_open = false; power_off(); }
            return;
        }
        if (!in(dock_item(0), x, y)) menu_open = false;
    }
    if (in(dock_rect(), x, y)) {
        for (int i = 0; i < 1 + NPIN + ndock_extra; i++) if (in(dock_item(i), x, y)) { dock_click(i); return; }
        return;
    }
    window_t *w = window_at(x, y);
    if (w) {
        if (w != focused || w->next) wm_focus(w);
        int b = hit_title_btn(w, x, y);
        if (b == 0) { wm_close(w); return; }
        if (b == 1) { toggle_max(w); return; }
        if (b == 2) { w->minimized = true; focused = top_visible(); return; }
        if (y < w->y + TITLE_H) {
            if (dbl && !w->dialog) { toggle_max(w); return; }
            drag_win = w; drag_dx = x - w->x; drag_dy = y - w->y;
            return;
        }
        if (w->resizable && !w->maximized && x >= w->x + w->w - 16 && y >= w->y + w->h - 16) { resize_win = w; return; }
        rect_t c = wm_client(w);
        if (in(c, x, y)) {
            capture_win = w;
            if (w->mouse) w->mouse(w, dbl ? EV_DBLCLICK : EV_DOWN, x - c.x, y - c.y);
        }
        return;
    }
    sel_desk = -1;
    for (int i = 0; i < NDESK; i++)
        if (in(desk_rect(i), x, y)) { sel_desk = i; if (dbl) launch(desk_items[i].target); }
}

static bool on_move(int x, int y) {
    if (reglages_verrouille()) return false;
    if (reglages_glisser(x, y)) return true;
    if (drag_win) {
        if (drag_win->maximized) { drag_win->maximized = false; drag_win->w = drag_win->sw; drag_win->h = drag_win->sh; drag_dx = drag_win->w / 2; }
        drag_win->x = x - drag_dx;
        drag_win->y = y - drag_dy;
        if (drag_win->y < 0) drag_win->y = 0;
        if (drag_win->y > screen.h - 90) drag_win->y = screen.h - 90;
        return true;
    }
    if (resize_win) {
        int nw = x - resize_win->x + 4, nh = y - resize_win->y + 4;
        resize_win->w = nw < 260 ? 260 : nw;
        resize_win->h = nh < 160 ? 160 : nh;
        return true;
    }
    bool changed = false;
    if (capture_win && (mbtn & 1) && capture_win->mouse) {
        rect_t c = wm_client(capture_win);
        capture_win->mouse(capture_win, EV_MOVE, x - c.x, y - c.y);
        changed = true;
    }
    /* survol */
    window_t *ow = hover_win; int ob = hover_btn_win_id, od = hover_dock, om = hover_menu, ok = hover_desk;
    hover_win = window_at(x, y);
    hover_btn_win_id = hover_win ? hit_title_btn(hover_win, x, y) : -1;
    hover_dock = -1;
    if (in(dock_rect(), x, y)) for (int i = 0; i < 1 + NPIN + ndock_extra; i++) if (in(dock_item(i), x, y)) hover_dock = i;
    hover_menu = -1;
    if (menu_open) {
        for (int i = 0; i < NMENU; i++) if (in(menu_item(i), x, y)) hover_menu = i;
        for (int i = 0; i < 2; i++) if (in(menu_power(i), x, y)) hover_menu = 100 + i;
    }
    hover_desk = -1;
    if (!hover_win) for (int i = 0; i < NDESK; i++) if (in(desk_rect(i), x, y)) hover_desk = i;
    if (hover_win && hover_win->hover) { rect_t c = wm_client(hover_win); if (hover_win->hover(hover_win, x - c.x, y - c.y)) changed = true; }
    return changed || (ow != hover_win && (ob >= 0 || hover_btn_win_id >= 0)) || ob != hover_btn_win_id
        || od != hover_dock || om != hover_menu || ok != hover_desk;
}

static void on_up(int x, int y) {
    reglages_relacher();
    drag_win = resize_win = 0;
    if (capture_win && capture_win->mouse) {
        rect_t c = wm_client(capture_win);
        capture_win->mouse(capture_win, EV_UP, x - c.x, y - c.y);
    }
    capture_win = 0;
}

void wm_pump(void) {
    mouse_evt_t e;
    bool moved = false;
    net_poll();
    static int idle_depth;
    if (!idle_depth) { idle_depth++; for (int i = 0; i < nidle; i++) idle_fns[i](); idle_depth--; }
    while (mouse_get(&e)) {
        mx += e.dx; my += e.dy;
        if (mx < 0) mx = 0;
        if (my < 0) my = 0;
        if (mx >= screen.w) mx = screen.w - 1;
        if (my >= screen.h) my = screen.h - 1;
        moved = true;
        uint8_t pressed = e.buttons & ~mbtn, released = mbtn & ~e.buttons;
        mbtn = e.buttons;
        if (pressed & 1) {
            bool dbl = ticks - last_click_tick < 45 && (mx - last_click_x) * (mx - last_click_x) + (my - last_click_y) * (my - last_click_y) < 50;
            last_click_tick = dbl ? 0 : ticks; last_click_x = mx; last_click_y = my;
            on_down(mx, my, dbl);
        }
        if (released & 1) on_up(mx, my);
        if (pressed || released) dirty = true;
        if (e.dz && !reglages_verrouille()) {
            window_t *w = window_at(mx, my);
            if (w && w->scroll) { w->scroll(w, e.dz); dirty = true; }
        }
    }
    if (moved && on_move(mx, my)) dirty = true;

    int k;
    while ((k = kbd_get()) >= 0) {
        if (reglages_touche(k)) { dirty = true; continue; }
        if (k == KEY_SUPER) { menu_open = !menu_open; reglages_fermer(); }
        else if (k == 27 && menu_open) menu_open = false;
        else if (focused && !focused->minimized && focused->key) focused->key(focused, k);
        dirty = true;
    }

    static uint32_t last_rtc;
    if (ticks - last_rtc >= 100) {
        last_rtc = ticks;
        rtc_time_t t; rtc_read(&t);
        if (t.min != last_minute) { last_minute = t.min; dirty = true; }
    }
    if (notif[0] && (int32_t)(ticks - notif_until) > 0) dirty = true;

    if (dirty) redraw();
    else if (moved) move_cursor();
    __asm__ volatile("sti; hlt");
}

void wm_init(void) {
    make_wallpaper();
    mx = screen.w / 2; my = screen.h / 2;
}

void wm_run(void) {
    for (;;) wm_pump();
}

/* ======================================================= boîte de dialogue modale */
typedef struct { const char *text; bool done; bool hover; } msgbox_t;

static rect_t msg_btn(window_t *w) {
    rect_t c = wm_client(w);
    return (rect_t){ c.w - 110, c.h - 48, 96, 36 };
}

static void msg_paint(window_t *w, surface_t *s, rect_t c) {
    msgbox_t *m = w->data;
    fill_round(s, c.x, c.y, c.w, c.h, 10, RGBA(255, 255, 255, 150));
    draw_icon(s, ICON_ABOUT, c.x + 18, c.y + 18, 36);
    /* texte sur plusieurs lignes (\n) */
    int y = c.y + 22;
    char line[160]; int n = 0;
    for (const char *p = m->text;; p++) {
        if (*p == '\n' || !*p || n == 159) {
            line[n] = 0;
            draw_text(s, font_ui, c.x + 70, y, line, RGB(20, 24, 40));
            y += font_ui->height + 4; n = 0;
            if (!*p) break;
            if (*p != '\n') line[n++] = *p;
        } else line[n++] = *p;
    }
    rect_t b = msg_btn(w);
    b.x += c.x; b.y += c.y;
    fill_round(s, b.x, b.y, b.w, b.h, 10, m->hover ? RGB(70, 110, 255) : RGB(90, 130, 255));
    draw_text_center(s, font_bold, b, "OK", RGB(255, 255, 255));
}

static void msg_mouse(window_t *w, int ev, int x, int y) {
    msgbox_t *m = w->data;
    rect_t b = msg_btn(w);
    bool on = in(b, x, y);
    m->hover = on;
    if (ev == EV_UP && on) m->done = true;
}

static void msg_key(window_t *w, int k) {
    msgbox_t *m = w->data;
    if (k == '\n' || k == 27 || k == ' ') m->done = true;
}

void wm_message_box(const char *title, const char *text) {
    msgbox_t m = { text, false, false };
    int lines = 1, maxw = 0, cur = 0;
    for (const char *p = text; *p; p++) if (*p == '\n') lines++;
    char tmp[160]; int n = 0;
    for (const char *p = text;; p++) {
        if (*p == '\n' || !*p || n == 159) { tmp[n] = 0; cur = text_width(font_ui, tmp); if (cur > maxw) maxw = cur; n = 0; if (!*p) break; }
        else tmp[n++] = *p;
    }
    int w = maxw + 120; if (w < 340) w = 340;
    int h = TITLE_H + 8 + 30 + lines * (font_ui->height + 4) + 60;
    window_t *win = wm_open(title, ICON_ABOUT, w, h);
    win->x = (screen.w - w) / 2; win->y = (screen.h - h) / 2 - 40;
    win->dialog = true; win->resizable = false;
    win->data = &m;
    win->paint = msg_paint; win->mouse = msg_mouse; win->key = msg_key;
    while (!m.done && wm_alive(win)) wm_pump();
    if (wm_alive(win)) wm_close(win);
    win->data = 0;
}


/* ======================================================= services pour BTIA (l'assistant IA) */
bool wm_set_theme(const char *name) {
    for (int i = 0; theme_names[i]; i++)
        if (!stricmp(name, theme_names[i])) { theme = i; make_wallpaper(); dirty = true; return true; }
    return false;
}
const char *wm_theme_list(void) { return "violet, ocean, foret, coucher, nuit"; }

int wm_list_windows(char *out, int max) {
    int k = 0, n = 0;
    out[0] = 0;
    for (window_t *t = windows; t && k < max - 80; t = t->next) {
        if (t->closed) continue;
        k += snprintf(out + k, max - k, "%s- %s%s\n", "", t->title, t == focused ? " (au premier plan)" : t->minimized ? " (réduite)" : "");
        n++;
    }
    if (!n) snprintf(out, max, "(aucune fenêtre ouverte)\n");
    return n;
}

bool wm_close_title(const char *title) {
    for (window_t *t = windows; t; t = t->next)
        if (!t->closed && (!stricmp(t->title, title) || strstr(t->title, title))) { wm_close(t); return true; }
    return false;
}

/* boîte de dialogue Oui / Non (bloquante) */
typedef struct { const char *text; int answer; int hover; } confirm_t;
static rect_t conf_btn(window_t *w, int i) { rect_t c = wm_client(w); return (rect_t){ c.w - 220 + i * 110, c.h - 48, 100, 36 }; }
static void conf_paint(window_t *w, surface_t *s, rect_t c) {
    confirm_t *m = w->data;
    fill_round(s, c.x, c.y, c.w, c.h, 10, RGBA(255, 255, 255, 160));
    draw_icon(s, ICON_AI, c.x + 18, c.y + 18, 36);
    int y = c.y + 20; char line[200]; int n = 0;
    for (const char *p = m->text;; p++) {
        if (*p == '\n' || !*p || n == 199) {
            line[n] = 0; draw_text(s, font_ui, c.x + 70, y, line, RGB(20, 24, 40)); y += font_ui->height + 4; n = 0;
            if (!*p) break;
            if (*p != '\n') line[n++] = *p;
        } else line[n++] = *p;
    }
    for (int i = 0; i < 2; i++) {
        rect_t b = conf_btn(w, i); b.x += c.x; b.y += c.y;
        fill_round(s, b.x, b.y, b.w, b.h, 10, i ? RGB(232, 72, 85) : RGBA(255, 255, 255, 220));
        draw_text_center(s, font_bold, b, i ? "Oui" : "Non", i ? RGB(255, 255, 255) : RGB(20, 24, 40));
    }
}
static void conf_mouse(window_t *w, int ev, int x, int y) {
    confirm_t *m = w->data;
    if (ev != EV_UP) return;
    for (int i = 0; i < 2; i++) if (in(conf_btn(w, i), x, y)) m->answer = i;
}
static void conf_key(window_t *w, int k) { confirm_t *m = w->data; if (k == 27) m->answer = 0; if (k == '\n') m->answer = 1; }

bool wm_confirm(const char *title, const char *text) {
    confirm_t m = { text, -1, -1 };
    int lines = 1, maxw = 0;
    char tmp[200]; int n = 0;
    for (const char *p = text;; p++) {
        if (*p == '\n' || !*p || n == 199) { tmp[n] = 0; int cw = text_width(font_ui, tmp); if (cw > maxw) maxw = cw; n = 0; if (*p == '\n') lines++; if (!*p) break; }
        else tmp[n++] = *p;
    }
    int w = maxw + 120; if (w < 380) w = 380;
    int h = TITLE_H + 8 + 30 + lines * (font_ui->height + 4) + 60;
    window_t *win = wm_open(title, ICON_AI, w, h);
    win->x = (screen.w - w) / 2; win->y = (screen.h - h) / 2 - 40;
    win->dialog = true; win->resizable = false;
    win->data = &m; win->paint = conf_paint; win->mouse = conf_mouse; win->key = conf_key;
    while (m.answer < 0 && wm_alive(win)) wm_pump();
    if (wm_alive(win)) wm_close(win);
    win->data = 0;
    return m.answer == 1;
}
