/* BTOS — pagination, écrite de zéro d'après le manuel Intel (volume 3, « Paging »).
 * Première étape : chaque adresse virtuelle désigne la même adresse physique (rien ne change pour les pilotes,
 * qui donnent des adresses physiques aux cartes), sauf la toute première page, retirée exprès. Lire ou écrire
 * par un pointeur nul provoque alors une « faute de page », expliquée par l'écran de plantage, au lieu de
 * corrompre la mémoire en silence. C'est aussi la base pour isoler un jour les programmes entre eux.
 * Pages de 4 Mo partout, et de 4 Ko dans les 4 premiers Mo. Les attributs de cache restent ceux que le BIOS a
 * réglés pour chaque zone (MTRR), comme sans pagination. */
#include "kernel.h"
#include "pagination.h"

#define PRESENT  0x001u
#define ECRITURE 0x002u
#define GRANDE   0x080u                 /* entrée du répertoire : page de 4 Mo */

static uint32_t repertoire[1024] __attribute__((aligned(4096)));
static uint32_t premiers[1024] __attribute__((aligned(4096)));    /* les 4 premiers Mo, page par page */
uint16_t segment_ebda;                  /* lu dans la zone du BIOS avant qu'elle soit retirée */

void pagination_init(void) {
    __asm__ volatile("movw 0x40E, %0" : "=r"(segment_ebda));

    uint32_t a = 1, b, c, d;
    __asm__ volatile("cpuid" : "+a"(a), "=b"(b), "=c"(c), "=d"(d));
    if (!(d & (1u << 3))) { kprintf("Pagination : processeur sans pages de 4 Mo, non activee\n"); return; }

    for (uint32_t i = 1; i < 1024; i++) repertoire[i] = (i << 22) | GRANDE | ECRITURE | PRESENT;
    for (uint32_t i = 1; i < 1024; i++) premiers[i] = (i << 12) | ECRITURE | PRESENT;
    premiers[0] = 0;                                    /* adresses 0 à 4095 : interdites */
    repertoire[0] = (uint32_t)(uintptr_t)premiers | ECRITURE | PRESENT;

    uint32_t r;
    __asm__ volatile("mov %%cr4, %0" : "=r"(r));
    __asm__ volatile("mov %0, %%cr4" :: "r"(r | (1u << 4)));                   /* pages de 4 Mo */
    __asm__ volatile("mov %0, %%cr3" :: "r"((uint32_t)(uintptr_t)repertoire));
    __asm__ volatile("mov %%cr0, %0" : "=r"(r));
    __asm__ volatile("mov %0, %%cr0" :: "r"(r | 0x80000000u) : "memory");      /* pagination active */
}
