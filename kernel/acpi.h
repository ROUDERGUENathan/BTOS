/* BTOS — extinction et redémarrage par ACPI (acpi.c). Ces fonctions ne reviennent pas si elles réussissent. */
#pragma once

void acpi_off(void);        /* coupe le courant */
void acpi_reset(void);      /* redémarre par le registre ACPI, si la carte mère en annonce un */
