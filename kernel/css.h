/* BTOS — Moteur CSS écrit de zéro.
 * Analyse des feuilles de style (balises <style>, fichiers .css, attribut style="") et calcul du style
 * de chaque élément : sélecteurs (balise, .classe, #id, descendant, enfant), cascade (origine, !important,
 * spécificité, ordre), héritage, @media (largeur), variables var(--x).
 * Sans dépendance au noyau : testable sur PC (tests/css/lancer.sh). */
#pragma once
#include <stdint.h>
#include <stdbool.h>

enum { CSS_D_INLINE, CSS_D_BLOCK, CSS_D_NONE, CSS_D_INLINE_BLOCK, CSS_D_FLEX, CSS_D_LIST_ITEM,
       CSS_D_TABLE, CSS_D_TABLE_ROW, CSS_D_TABLE_CELL, CSS_D_CONTENTS, CSS_D_GRID };
#define CSS_MAX_COLS 6

#define CSS_MAX_CLASSES 12
/* un élément vu par les sélecteurs (noms réduits à des empreintes) */
typedef struct {
    uint32_t tag, id;
    uint32_t cls[CSS_MAX_CLASSES]; int ncls;
    const char *attrs; int attrs_len;     /* attributs bruts de la balise, pour les sélecteurs [attribut] */
} css_node_t;

/* style calculé d'un élément (longueurs en pixels) */
typedef struct {
    /* hérités */
    uint32_t color;
    int font_px, weight, align;          /* align : 0 gauche, 1 centre, 2 droite */
    bool mono, list_none, pre, upper, invisible;
    /* non hérités */
    int display;
    bool hide;                           /* display:none ou texte « visuellement caché » */
    bool color_set;                      /* couleur donnée par le site à CET élément (liens) */
    bool no_underline;
    uint32_t bg;                         /* fond (alpha 0 = transparent) */
    int radius;
    int m[4], p[4];                      /* marges et retraits : haut, droite, bas, gauche */
    bool m_set[4], m_auto[4];
    int width, max_width;                /* -1 = non précisé */
    bool flex_col;
    /* colonnes : grille (largeur fixe en pixels, ou part « fr ») et rangées flex */
    int grid_n, grid_px[CSS_MAX_COLS], grid_fr[CSS_MAX_COLS];
    int gap, grow, basis;                /* basis : -1 = non précisée */
    bool flex_wrap, toute_la_largeur, hors_flux;
} css_style_t;

typedef struct css_sheet css_sheet_t;

css_sheet_t *css_new(void);                                   /* contient déjà la feuille par défaut */
void css_free(css_sheet_t *s);
void css_parse(css_sheet_t *s, const char *src, int len);     /* ajoute les règles d'une feuille du site */
int  css_rule_count(const css_sheet_t *s);

void css_node(css_node_t *n, const char *tag, const char *id, const char *classes);
/* texte des attributs de la balise ; il doit rester valide tant que le nœud sert */
void css_node_attrs(css_node_t *n, const char *attrs, int len);
void css_root_style(css_style_t *st, uint32_t color);         /* style de départ (avant <html>) */
/* stack[0..depth-1] = ancêtres, stack[depth] = l'élément ; parent = style calculé du parent */
void css_compute(const css_sheet_t *s, const css_node_t *stack, int depth, const char *inline_style,
                 const css_style_t *parent, int container_w, int viewport_w, css_style_t *out);
