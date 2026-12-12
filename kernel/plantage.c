/* BTOS — écran de plantage. Quand le noyau s'arrête, on écrit à l'écran tout ce qui aide à comprendre :
 * sur un vrai PC il n'y a pas de port série, et une photo de l'écran est le seul rapport possible.
 * On ne s'appuie que sur le tampon d'écran et la police : ni fenêtres, ni mémoire à réserver. */
#include "kernel.h"
#include "gfx.h"
#include "son.h"
#include "plantage.h"

#define JOURNAL 2048
static char journal[JOURNAL];           /* derniers caractères écrits par kprintf, en boucle */
static unsigned ecrit;
static const regs_t *registres;
extern char texte_fin[];                /* fin du code du noyau (linker.ld) */

void plantage_journal(char c) { if (c != '\r') journal[ecrit++ % JOURNAL] = c; }
void plantage_registres(const regs_t *r) { registres = r; }

static int ligne_y;
static void ligne(const font_t *f, uint32_t couleur, const char *texte) {
    draw_text(&screen, f, 40, ligne_y, texte, couleur);
    ligne_y += f->height + 2;
}

/* les n dernières lignes du journal */
static void dernieres_lignes(int n, uint32_t couleur) {
    unsigned debut = ecrit > JOURNAL ? ecrit - JOURNAL : 0, i = ecrit;
    if (i > debut && journal[(i - 1) % JOURNAL] == '\n') i--;
    while (i > debut && n) { i--; if (journal[i % JOURNAL] == '\n') { n--; if (!n) i++; } }
    char t[110];
    int l = 0;
    for (; i < ecrit; i++) {
        char c = journal[i % JOURNAL];
        if (c == '\n') { t[l] = 0; if (l) ligne(font_mono, couleur, t); l = 0; }
        else if (l < (int)sizeof t - 1) t[l++] = c;
    }
    t[l] = 0;
    if (l) ligne(font_mono, couleur, t);
}

void plantage_afficher(const char *motif) {
    static bool deja;
    if (deja || !screen.px) return;     /* une panne pendant l'affichage ne doit pas boucler */
    deja = true;
    snd_stop();                         /* sans l'horloge, une carte HD Audio jouerait en boucle */
    screen.clip = (rect_t){ 0, 0, screen.w, screen.h };
    fill_rect(&screen, 0, 0, screen.w, screen.h, RGB(24, 32, 72));
    uint32_t blanc = RGB(255, 255, 255), gris = RGB(170, 180, 210), jaune = RGB(255, 214, 102);
    ligne_y = 36;
    ligne(font_h2, blanc, "BTOS s'est arrêté");
    ligne_y += 6;
    ligne(font_ui, gris, "Prenez une photo de cet écran, puis éteignez le PC avec son bouton.");
    ligne_y += 14;
    char t[160];
    snprintf(t, sizeof t, "Cause : %s", motif);
    ligne(font_ui, jaune, t);
    const regs_t *r = registres;
    if (r) {
        ligne_y += 8;
        snprintf(t, sizeof t, "exception %u  erreur %x  adresse %x  drapeaux %x", r->num, r->err, r->eip, r->eflags);
        ligne(font_mono, blanc, t);
        if (r->num == 14) {                             /* faute de page : quelle adresse était visée ? */
            uint32_t vise;
            __asm__ volatile("mov %%cr2, %0" : "=r"(vise));
            snprintf(t, sizeof t, "%s à l'adresse %x%s", r->err & 2 ? "écriture" : "lecture", vise,
                     vise < 4096 ? "  (pointeur nul)" : "");
            ligne(font_mono, jaune, t);
        }
        snprintf(t, sizeof t, "eax %x  ebx %x  ecx %x  edx %x", r->eax, r->ebx, r->ecx, r->edx);
        ligne(font_mono, blanc, t);
        snprintf(t, sizeof t, "esi %x  edi %x  ebp %x", r->esi, r->edi, r->ebp);
        ligne(font_mono, blanc, t);
        /* adresses de retour probables : les valeurs de la pile qui tombent dans le code du noyau */
        const uint32_t *p = &r->eflags + 1;
        int n = snprintf(t, sizeof t, "appels :"), trouve = 0;
        for (int i = 0; i < 256 && trouve < 8; i++)
            if (p[i] > 0x100000 && p[i] < (uint32_t)(uintptr_t)texte_fin) {
                n += snprintf(t + n, sizeof t - n, " %x", p[i]);
                trouve++;
            }
        ligne(font_mono, blanc, t);
    }
    ligne_y += 14;
    ligne(font_ui, gris, "Derniers messages :");
    ligne_y += 4;
    dernieres_lignes(14, blanc);
    gfx_present();
}
