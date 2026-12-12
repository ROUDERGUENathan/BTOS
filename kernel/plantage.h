/* BTOS — écran de plantage (plantage.c) */
#pragma once
#include "kernel.h"

void plantage_journal(char c);                  /* kprintf y recopie chaque caractère */
void plantage_registres(const regs_t *r);       /* à donner avant panic, pour une exception du processeur */
void plantage_afficher(const char *motif);      /* appelé par panic */
