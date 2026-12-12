/* BTOS — son : AC97 (« -device AC97 » de QEMU) ou Intel HD Audio (PC récents, « -device intel-hda »).
 * Sortie : PCM 16 bits signé, stéréo entrelacé (gauche, droite). Une « trame » = les deux. */
#pragma once
#include <stdint.h>

int      snd_init(void);                                   /* 1 : AC97, 2 : HD Audio, 0 : aucune carte */
uint32_t snd_set_rate(uint32_t hz);                        /* fréquence obtenue (48000 sans VRA), 0 sans carte */
uint32_t snd_push(const int16_t *pcm, uint32_t trames);    /* ne bloque pas ; renvoie le nombre de trames acceptées */
uint32_t snd_queued_frames(void);                          /* trames en attente, pas encore jouées */
uint32_t snd_played_frames(void);                          /* trames jouées depuis snd_set_rate / snd_stop */
void     snd_stop(void);                                   /* coupe la lecture et vide la file */

/* réglages (panneau) : ne touchent pas à la lecture en cours */
int      snd_present(void);
int      snd_volume(void);                                 /* 0 à 100 */
void     snd_set_volume(int pourcent);                     /* 0 : coupé */
