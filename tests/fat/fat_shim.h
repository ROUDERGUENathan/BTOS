/* Remplace kernel.h pour tester fat.c et exfat.c sur PC */
#include <stdint.h>
#include <stdbool.h>
#include <string.h>
#include <strings.h>
#include <stdlib.h>
#include <stdio.h>
#define kmalloc malloc
#define kfree free
#define kprintf printf
#define kcalloc(n) calloc(1, (n))
#define stricmp strcasecmp
typedef struct { int sec, min, hour, day, month, year; } rtc_time_t;
static inline void rtc_read(rtc_time_t *t) { t->sec = 30; t->min = 15; t->hour = 14; t->day = 10; t->month = 12; t->year = 2026; }
static uint32_t ticks __attribute__((unused)) = 12345;
