/* BTOS — panneau de réglages rapides (pastille en haut à droite). */
#pragma once
#include "gfx.h"

/* Dessine la pastille, le panneau s'il est ouvert, et l'écran verrouillé. */
void reglages_dessiner(surface_t *s, surface_t *fond_flou);
/* Applique luminosité et mode nuit à toute l'image, juste avant l'affichage. */
void reglages_filtre(surface_t *s);

bool reglages_clic(int x, int y);       /* vrai si le clic a été pris par le panneau */
bool reglages_glisser(int x, int y);    /* vrai s'il faut redessiner */
void reglages_relacher(void);
bool reglages_touche(int k);            /* vrai si la touche a été prise */
void reglages_fermer(void);
bool reglages_verrouille(void);
