/* BTOS — pagination (pagination.c) */
#pragma once
#include <stdint.h>

extern uint16_t segment_ebda;       /* segment de l'EBDA noté par le BIOS (0x40E), pour ACPI */
void pagination_init(void);         /* à appeler une fois, après cpu_init */
