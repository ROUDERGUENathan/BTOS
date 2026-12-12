/* BTOS — extinction et redémarrage par ACPI (acpi.c). Ces fonctions ne reviennent pas si elles réussissent. */
#pragma once

#include <stdint.h>

/* en UEFI, les tables ne sont pas aux adresses du BIOS : main.c indique où la carte mémoire les place */
void acpi_zone(uint64_t debut, uint64_t taille);
void acpi_off(void);        /* coupe le courant */
void acpi_reset(void);      /* redémarre par le registre ACPI, si la carte mère en annonce un */
