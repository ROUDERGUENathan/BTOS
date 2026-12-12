/* BTOS — déclarations communes du noyau */
#pragma once
#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>

/* ---------- utilitaires (lib.c) ---------- */
void *memset(void *d, int c, size_t n);
void *memcpy(void *d, const void *s, size_t n);
void *memmove(void *d, const void *s, size_t n);
int   memcmp(const void *a, const void *b, size_t n);
size_t strlen(const char *s);
int   strcmp(const char *a, const char *b);
int   strncmp(const char *a, const char *b, size_t n);
int   stricmp(const char *a, const char *b);
int   strnicmp(const char *a, const char *b, size_t n);
char *strcpy(char *d, const char *s);
char *strstr(const char *h, const char *n);
char *strncpy(char *d, const char *s, size_t n);
int   snprintf(char *buf, size_t n, const char *fmt, ...);
int   vsnprintf(char *buf, size_t n, const char *fmt, __builtin_va_list ap);

/* ---------- mémoire (mem.c) ---------- */
void  heap_init(uintptr_t start, uintptr_t end);
void *kmalloc(size_t n);
void *kcalloc(size_t n);
void  kfree(void *p);
size_t heap_used(void);
size_t heap_total(void);

/* ---------- ports E/S ---------- */
static inline void outb(uint16_t p, uint8_t v) { __asm__ volatile("outb %0,%1" :: "a"(v), "Nd"(p)); }
static inline uint8_t inb(uint16_t p) { uint8_t v; __asm__ volatile("inb %1,%0" : "=a"(v) : "Nd"(p)); return v; }
static inline void io_wait(void) { outb(0x80, 0); }

/* ---------- CPU (cpu.c) ---------- */
typedef struct {
    uint32_t gs, fs, es, ds;
    uint32_t edi, esi, ebp, esp, ebx, edx, ecx, eax;
    uint32_t num, err;
    uint32_t eip, cs, eflags;
} regs_t;
typedef void (*irq_handler_t)(regs_t *);
void cpu_init(void);
void irq_install(int irq, irq_handler_t h);

/* ---------- pilotes (drivers.c) ---------- */
extern volatile uint32_t ticks;           /* 100 Hz */
void timer_init(void);
void sleep_ms(uint32_t ms);

enum { KEY_UP = 0x100, KEY_DOWN, KEY_LEFT, KEY_RIGHT, KEY_HOME, KEY_END, KEY_DEL, KEY_SUPER, KEY_CTRL = 0x200 /* + lettre : Ctrl+K... */ };
void kbd_init(void);
int  kbd_get(void);
void kbd_inject(uint8_t scancode);          /* clavier USB : code « jeu 1 » (0xE0 pour les touches étendues) */                       /* -1 si vide ; sinon caractère Latin-1 ou KEY_* */

typedef struct { int dx, dy, dz; uint8_t buttons; } mouse_evt_t;
void mouse_init(void);
bool mouse_get(mouse_evt_t *e);
void mouse_inject(int dx, int dy, int dz, uint8_t buttons);   /* souris USB */

typedef struct { int sec, min, hour, day, month, year; } rtc_time_t;
void rtc_read(rtc_time_t *t);

/* ---------- console de secours (debug série) ---------- */
void serial_init(void);
void kprintf(const char *fmt, ...);

/* ---------- multiboot ---------- */
typedef struct {
    uint32_t flags, mem_lower, mem_upper, boot_device, cmdline;
    uint32_t mods_count, mods_addr;
    uint32_t syms[4];
    uint32_t mmap_length, mmap_addr;
    uint32_t drives_length, drives_addr, config_table, boot_loader_name, apm_table;
    uint32_t vbe_control_info, vbe_mode_info;
    uint16_t vbe_mode, vbe_interface_seg, vbe_interface_off, vbe_interface_len;
    uint64_t fb_addr;
    uint32_t fb_pitch, fb_width, fb_height;
    uint8_t  fb_bpp, fb_type;
} __attribute__((packed)) multiboot_info_t;

typedef struct { uint32_t start, end, string, reserved; } multiboot_mod_t;

void panic(const char *msg);
