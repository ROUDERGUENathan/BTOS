/* BTOS — pilote des cartes Intel PRO/1000 (VirtualBox, VMware, QEMU « e1000 »). */
#pragma once
#include "kernel.h"

/* Cherche une carte et la démarre ; remplit l'adresse MAC. */
bool e1000_init(uint8_t mac[6]);
void e1000_envoyer(const uint8_t *trame, int taille);
/* Trame reçue suivante (sans CRC) : renvoie sa taille, ou 0 s'il n'y en a pas.
 * Après l'avoir traitée, appeler e1000_liberer(). */
int  e1000_recevoir(uint8_t **trame);
void e1000_liberer(void);
