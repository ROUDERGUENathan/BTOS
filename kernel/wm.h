/* BTOS — gestionnaire de fenêtres « Verre » */
#pragma once
#include "gfx.h"

#define TITLE_H 38
#define WIN_RADIUS 14

enum { EV_DOWN, EV_UP, EV_MOVE, EV_DBLCLICK };
enum { ICON_TERMINAL, ICON_FILES, ICON_NOTES, ICON_ABOUT, ICON_EXE, ICON_FOLDER, ICON_TEXT, ICON_FILE, ICON_PRISM, ICON_BROWSER, ICON_REMOTE, ICON_AI, ICON_YOUTUBE, ICON_SCREEN, ICON_DISK };

typedef struct window window_t;
struct window {
    char title[64];
    int icon;
    int x, y, w, h;                 /* rectangle extérieur, barre de titre comprise */
    int sx, sy, sw, sh;             /* position sauvegardée avant agrandissement */
    bool minimized, maximized, closed;
    bool resizable, dialog;
    void *data;
    void (*paint)(window_t *, surface_t *, rect_t client);
    void (*key)(window_t *, int key);
    void (*mouse)(window_t *, int ev, int x, int y);   /* coordonnées relatives à la zone client */
    void (*on_close)(window_t *);
    void (*scroll)(window_t *, int dz);                /* molette */
    bool (*hover)(window_t *, int x, int y);           /* survol ; vrai s'il faut redessiner */
    window_t *next;                 /* ordre d'empilement : du fond vers le premier plan */
};

void wm_init(void);
void wm_run(void);                  /* boucle principale, ne revient jamais */
void wm_pump(void);                 /* traite les événements en attente et redessine (utilisé pendant les .exe) */
window_t *wm_open(const char *title, int icon, int w, int h);
void wm_close(window_t *w);
void wm_focus(window_t *w);
bool wm_alive(window_t *w);
window_t *wm_focused(void);
void wm_dirty(void);
rect_t wm_client(window_t *w);
void draw_icon(surface_t *s, int type, int x, int y, int size);
void wm_message_box(const char *title, const char *text);   /* boîte modale (bloquante) */
void wm_notify(const char *text);
void wm_date_longue(char *out, int n);     /* « samedi 12 décembre - 18:05 » */
bool wm_confirm(const char *title, const char *text);       /* Oui / Non */
bool wm_set_theme(const char *name);
bool wm_set_resolution(int w, int h);      /* change la taille de l'écran ; faux si impossible */
extern const int screen_modes[][2];        /* tailles proposées (largeur, hauteur), terminé par {0, 0} */
window_t *app_screen(void);                /* fenêtre « Taille de l'écran » */
window_t *app_installer(void);                             /* install.c */
const char *wm_theme_list(void);
int  wm_list_windows(char *out, int max);
bool wm_close_title(const char *title);                           /* petite notification en haut à droite */
extern char tz_name[8];
extern int tz_offset;
void power_off(void);
void reboot(void);

/* applications intégrées (apps.c) */
window_t *app_terminal(void);
window_t *app_files(const char *dir);
window_t *app_notes(const char *path);
window_t *app_about(void);
window_t *app_browser(const char *url);
window_t *app_youtube(void);              /* navigateur ouvert sur YouTube */
window_t *app_remote(const char *addr);
window_t *app_ai(void);                   /* assistant IA local (Ollama sur le PC) */
void ai_ask_terminal(window_t *term, const char *question);
int  term_run_capture(const char *cmd, char *out, int max);   /* exécute une commande dans le Terminal de BTIA */
void term_exec_line(window_t *w, const char *line);   /* écran distant (VNC) */
void wm_add_idle(void (*fn)(void));        /* appelée à chaque tour de la boucle principale */
void open_path(const char *path, window_t *console);
void term_write(window_t *t, const char *s, int len);
int  term_read_line(window_t *t, char *buf, int max);   /* bloquant ; -1 si la fenêtre est fermée */
bool term_is(window_t *w);
void term_color(window_t *t, int attr);                 /* attribut couleur style console Windows */
extern bool kbd_azerty;
