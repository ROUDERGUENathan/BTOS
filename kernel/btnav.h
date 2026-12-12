/* BTNav : la fenêtre du navigateur (btnav.c) et le moteur de page (browser.c). */
#pragma once
#include "wm.h"

typedef struct browser browser_t;           /* un onglet : sa page, son historique, ses images */

/* ---- moteur de page (browser.c) ---- */
browser_t *page_creer(window_t *w);
void page_fermer(browser_t *b);             /* libérée tout de suite, ou à la fin du chargement en cours */
void page_naviguer(browser_t *b, const char *saisie, bool empiler);
void page_historique(browser_t *b, int sens);
bool page_peut(const browser_t *b, int sens);
const char *page_url(const browser_t *b);
const char *page_titre(const browser_t *b);
void page_statut(browser_t *b, char *out, int max);   /* état du chargement, ou adresse du lien survolé */
bool page_occupee(const browser_t *b);
bool page_sure(const browser_t *b);                   /* HTTPS avec certificat vérifié */
bool page_en_erreur(const browser_t *b);
int *page_defilement(browser_t *b);
void page_peindre(browser_t *b, surface_t *s, rect_t pr, bool sombre);
void page_clic(browser_t *b, rect_t pr, int x, int y);
bool page_survol(browser_t *b, rect_t pr, int x, int y);
bool page_touche(browser_t *b, int k);                /* faux si la page n'en a pas voulu */
void page_hors_saisie(browser_t *b);
void page_lecture(browser_t *b, bool oui);
bool page_en_lecture(const browser_t *b);
void page_hote(const char *url, char *out, int max);
