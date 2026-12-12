/* BTOS — pilote Intel HD Audio. Utilisé par son.c : les programmes passent par son.h. */
#pragma once
#include <stdint.h>

int      hda_init(void);
uint32_t hda_set_rate(uint32_t hz);
uint32_t hda_push(const int16_t *pcm, uint32_t trames);
uint32_t hda_queued_frames(void);
uint32_t hda_played_frames(void);
void     hda_stop(void);
void     hda_set_volume(int pourcent);      /* 0 à 100 */
void     hda_tick(void);                    /* appelé par l'horloge (100 Hz) */
