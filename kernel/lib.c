/* BTOS — petite bibliothèque C du noyau (écrite de zéro) */
#include "kernel.h"
#include "plantage.h"

void *memset(void *d, int c, size_t n) {
    uint8_t *p = d;
    while (n--) *p++ = (uint8_t)c;
    return d;
}

void *memcpy(void *d, const void *s, size_t n) {
    void *r = d;
    size_t words = n >> 2, bytes = n & 3;
    __asm__ volatile("cld; rep movsl" : "+D"(d), "+S"(s), "+c"(words) :: "memory");
    __asm__ volatile("rep movsb" : "+D"(d), "+S"(s), "+c"(bytes) :: "memory");
    return r;
}

void *memmove(void *d, const void *s, size_t n) {
    uint8_t *dp = d; const uint8_t *sp = s;
    if (dp < sp) { while (n--) *dp++ = *sp++; }
    else { dp += n; sp += n; while (n--) *--dp = *--sp; }
    return d;
}

int memcmp(const void *a, const void *b, size_t n) {
    const uint8_t *x = a, *y = b;
    for (; n; n--, x++, y++) if (*x != *y) return *x - *y;
    return 0;
}

size_t strlen(const char *s) { size_t n = 0; while (s[n]) n++; return n; }

int strcmp(const char *a, const char *b) {
    while (*a && *a == *b) { a++; b++; }
    return (uint8_t)*a - (uint8_t)*b;
}

int strncmp(const char *a, const char *b, size_t n) {
    for (; n; n--, a++, b++) {
        if (*a != *b) return (uint8_t)*a - (uint8_t)*b;
        if (!*a) return 0;
    }
    return 0;
}

static int lower(int c) { return (c >= 'A' && c <= 'Z') ? c + 32 : c; }
int stricmp(const char *a, const char *b) {
    while (*a && lower(*a) == lower(*b)) { a++; b++; }
    return lower((uint8_t)*a) - lower((uint8_t)*b);
}

int strnicmp(const char *a, const char *b, size_t n) {
    for (; n; n--, a++, b++) {
        int x = lower((uint8_t)*a), y = lower((uint8_t)*b);
        if (x != y) return x - y;
        if (!x) return 0;
    }
    return 0;
}

char *strstr(const char *h, const char *n) {
    size_t nl = strlen(n);
    for (; *h; h++) if (!strncmp(h, n, nl)) return (char *)h;
    return 0;
}

char *strcpy(char *d, const char *s) { char *r = d; while ((*d++ = *s++)); return r; }

char *strncpy(char *d, const char *s, size_t n) {
    size_t i = 0;
    for (; i + 1 < n && s[i]; i++) d[i] = s[i];
    if (n) d[i] = 0;
    return d;
}

/* ----- formatage ----- */
typedef struct { char *buf; size_t n, pos; } out_t;
static void put(out_t *o, char c) { if (o->pos + 1 < o->n) o->buf[o->pos] = c; o->pos++; }

static void put_num(out_t *o, uint32_t v, int base, int width, char pad, bool neg, bool left) {
    char tmp[16]; int i = 0;
    do { int d = v % base; tmp[i++] = d < 10 ? '0' + d : 'a' + d - 10; v /= base; } while (v);
    if (neg) tmp[i++] = '-';
    int len = i;
    if (!left) while (width-- > len) put(o, pad);
    while (i) put(o, tmp[--i]);
    if (left) while (width-- > len) put(o, ' ');
}

int vsnprintf(char *buf, size_t n, const char *f, __builtin_va_list ap) {
    out_t o = { buf, n, 0 };
    for (; *f; f++) {
        if (*f != '%') { put(&o, *f); continue; }
        f++;
        bool left = false; char pad = ' '; int width = 0;
        if (*f == '-') { left = true; f++; }
        if (*f == '0') { pad = '0'; f++; }
        while (*f >= '0' && *f <= '9') width = width * 10 + (*f++ - '0');
        int prec = -1;
        if (*f == '.') {
            f++;
            if (*f == '*') { prec = __builtin_va_arg(ap, int); f++; }
            else { prec = 0; while (*f >= '0' && *f <= '9') prec = prec * 10 + (*f++ - '0'); }
        }
        switch (*f) {
        case 'd': { int v = __builtin_va_arg(ap, int);
                    put_num(&o, v < 0 ? -v : v, 10, width, pad, v < 0, left); break; }
        case 'u': put_num(&o, __builtin_va_arg(ap, uint32_t), 10, width, pad, false, left); break;
        case 'x': put_num(&o, __builtin_va_arg(ap, uint32_t), 16, width, pad, false, left); break;
        case 'p': put(&o, '0'); put(&o, 'x');
                  put_num(&o, __builtin_va_arg(ap, uint32_t), 16, 8, '0', false, false); break;
        case 'c': put(&o, (char)__builtin_va_arg(ap, int)); break;
        case 's': { const char *s = __builtin_va_arg(ap, const char *);
                    if (!s) s = "(null)";
                    int len = strlen(s);
                    if (prec >= 0 && prec < len) len = prec;
                    if (!left) while (width-- > len) put(&o, ' ');
                    for (int i = 0; i < len; i++) put(&o, s[i]);
                    if (left) while (width-- > len) put(&o, ' ');
                    break; }
        case '%': put(&o, '%'); break;
        default: put(&o, '%'); put(&o, *f); break;
        }
    }
    if (n) buf[o.pos < n ? o.pos : n - 1] = 0;
    return o.pos;
}

int snprintf(char *buf, size_t n, const char *fmt, ...) {
    __builtin_va_list ap; __builtin_va_start(ap, fmt);
    int r = vsnprintf(buf, n, fmt, ap);
    __builtin_va_end(ap);
    return r;
}

/* ----- port série COM1 (journal de debug, visible avec qemu -serial stdio) ----- */
void serial_init(void) {
    outb(0x3F9, 0); outb(0x3FB, 0x80); outb(0x3F8, 3); outb(0x3F9, 0);
    outb(0x3FB, 3); outb(0x3FA, 0xC7); outb(0x3FC, 0x0B);
}

static void serial_putc(char c) {
    while (!(inb(0x3FD) & 0x20)) {}
    outb(0x3F8, c);
}

void kprintf(const char *fmt, ...) {
    char buf[512];
    __builtin_va_list ap; __builtin_va_start(ap, fmt);
    vsnprintf(buf, sizeof buf, fmt, ap);
    __builtin_va_end(ap);
    for (char *p = buf; *p; p++) { plantage_journal(*p); if (*p == '\n') serial_putc('\r'); serial_putc(*p); }
}

void panic(const char *msg) {
    kprintf("\n*** PANIQUE NOYAU : %s ***\n", msg);
    __asm__ volatile("cli");
    plantage_afficher(msg);
    for (;;) __asm__ volatile("hlt");
}

/* ----- division 64 bits (le compilateur 32 bits appelle ces fonctions) ----- */
unsigned long long __udivmoddi4(unsigned long long n, unsigned long long d, unsigned long long *rem) {
    unsigned long long q = 0, r = 0;
    if (!d) { if (rem) *rem = 0; return 0; }
    if (!(d >> 32) && !(n >> 32)) { if (rem) *rem = (uint32_t)n % (uint32_t)d; return (uint32_t)n / (uint32_t)d; }
    for (int i = 63; i >= 0; i--) {
        r = (r << 1) | ((n >> i) & 1);
        if (r >= d) { r -= d; q |= 1ULL << i; }
    }
    if (rem) *rem = r;
    return q;
}
unsigned long long __udivdi3(unsigned long long n, unsigned long long d) { return __udivmoddi4(n, d, 0); }
unsigned long long __umoddi3(unsigned long long n, unsigned long long d) { unsigned long long r; __udivmoddi4(n, d, &r); return r; }
long long __divdi3(long long n, long long d) {
    int neg = (n < 0) ^ (d < 0);
    unsigned long long un = n < 0 ? -(unsigned long long)n : (unsigned long long)n, ud = d < 0 ? -(unsigned long long)d : (unsigned long long)d;
    unsigned long long q = __udivmoddi4(un, ud, 0);
    return neg ? -(long long)q : (long long)q;
}
long long __moddi3(long long n, long long d) {
    unsigned long long r;
    unsigned long long un = n < 0 ? -(unsigned long long)n : (unsigned long long)n, ud = d < 0 ? -(unsigned long long)d : (unsigned long long)d;
    __udivmoddi4(un, ud, &r);
    return n < 0 ? -(long long)r : (long long)r;
}
