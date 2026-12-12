/* BTOS — pilotes de base : minuterie, clavier (AZERTY/QWERTY), souris PS/2, horloge CMOS */
#include "kernel.h"
#include "son_hda.h"

/* ======================= minuterie (PIT) ======================= */
volatile uint32_t ticks;
static void timer_irq(regs_t *r) { (void)r; ticks++; hda_tick(); }

void timer_init(void) {
    uint32_t div = 1193182 / 100;
    outb(0x43, 0x36);
    outb(0x40, div & 0xFF);
    outb(0x40, div >> 8);
    irq_install(0, timer_irq);
}

void sleep_ms(uint32_t ms) {
    uint32_t end = ticks + (ms + 9) / 10;
    while ((int32_t)(end - ticks) > 0) __asm__ volatile("sti; hlt");
}

/* ======================= clavier ======================= */
/* Disposition AZERTY française (scancodes set 1). Les caractères accentués sont en Latin-1. */
static const char az_lo[0x58] = {
    0, 27, '&', '\xe9', '"', '\'', '(', '-', '\xe8', '_', '\xe7', '\xe0', ')', '=', '\b', '\t',
    'a', 'z', 'e', 'r', 't', 'y', 'u', 'i', 'o', 'p', '^', '$', '\n', 0, 'q', 's',
    'd', 'f', 'g', 'h', 'j', 'k', 'l', 'm', '\xf9', '\xb2', 0, '*', 'w', 'x', 'c', 'v',
    'b', 'n', ',', ';', ':', '!', 0, '*', 0, ' ', 0, 0, 0, 0, 0, 0,
    0, 0, 0, 0, 0, 0, 0, '7', '8', '9', '-', '4', '5', '6', '+', '1',
    '2', '3', '0', '.', 0, 0, '<', 0,
};
static const char az_hi[0x58] = {
    0, 27, '1', '2', '3', '4', '5', '6', '7', '8', '9', '0', '\xb0', '+', '\b', '\t',
    'A', 'Z', 'E', 'R', 'T', 'Y', 'U', 'I', 'O', 'P', '\xa8', '\xa3', '\n', 0, 'Q', 'S',
    'D', 'F', 'G', 'H', 'J', 'K', 'L', 'M', '%', 0, 0, '\xb5', 'W', 'X', 'C', 'V',
    'B', 'N', '?', '.', '/', '\xa7', 0, '*', 0, ' ', 0, 0, 0, 0, 0, 0,
    0, 0, 0, 0, 0, 0, 0, '7', '8', '9', '-', '4', '5', '6', '+', '1',
    '2', '3', '0', '.', 0, 0, '>', 0,
};
static const char az_altgr[0x0E] = { 0, 0, 0, '~', '#', '{', '[', '|', '`', '\\', '^', '@', ']', '}' };

static const char qw_lo[0x58] = {
    0, 27, '1', '2', '3', '4', '5', '6', '7', '8', '9', '0', '-', '=', '\b', '\t',
    'q', 'w', 'e', 'r', 't', 'y', 'u', 'i', 'o', 'p', '[', ']', '\n', 0, 'a', 's',
    'd', 'f', 'g', 'h', 'j', 'k', 'l', ';', '\'', '`', 0, '\\', 'z', 'x', 'c', 'v',
    'b', 'n', 'm', ',', '.', '/', 0, '*', 0, ' ', 0, 0, 0, 0, 0, 0,
    0, 0, 0, 0, 0, 0, 0, '7', '8', '9', '-', '4', '5', '6', '+', '1',
    '2', '3', '0', '.', 0, 0, '\\', 0,
};
static const char qw_hi[0x58] = {
    0, 27, '!', '@', '#', '$', '%', '^', '&', '*', '(', ')', '_', '+', '\b', '\t',
    'Q', 'W', 'E', 'R', 'T', 'Y', 'U', 'I', 'O', 'P', '{', '}', '\n', 0, 'A', 'S',
    'D', 'F', 'G', 'H', 'J', 'K', 'L', ':', '"', '~', 0, '|', 'Z', 'X', 'C', 'V',
    'B', 'N', 'M', '<', '>', '?', 0, '*', 0, ' ', 0, 0, 0, 0, 0, 0,
    0, 0, 0, 0, 0, 0, 0, '7', '8', '9', '-', '4', '5', '6', '+', '1',
    '2', '3', '0', '.', 0, 0, '|', 0,
};

bool kbd_azerty = true;
static bool shift, caps, altgr, ctrl, ext, dead_circ, dead_trema;
static int kbuf[64];
static volatile int khead, ktail;

static void kpush(int c) {
    int n = (khead + 1) % 64;
    if (n != ktail) { kbuf[khead] = c; khead = n; }
}

/* Touches mortes ^ et ¨ (AZERTY) : ê, â, î, ô, û, ë, ï, ü... */
static int compose(int dead, int c) {
    static const char base[] = "aeiouAEIOU";
    static const unsigned char circ[] = { 0xe2,0xea,0xee,0xf4,0xfb,0xc2,0xca,0xce,0xd4,0xdb };
    static const unsigned char trem[] = { 0xe4,0xeb,0xef,0xf6,0xfc,0xc4,0xcb,0xcf,0xd6,0xdc };
    for (int i = 0; base[i]; i++) if (base[i] == c) return dead == '^' ? circ[i] : trem[i];
    return -1;
}

/* traite un code de touche (« scancode » jeu 1) : clavier PS/2, ou clavier USB traduit par usb.c */
static void kbd_scancode(uint8_t sc) {
    if (sc == 0xE0) { ext = true; return; }
    bool rel = sc & 0x80;
    sc &= 0x7F;
    if (ext) {
        ext = false;
        if (sc == 0x38) { altgr = !rel; return; }
        if (sc == 0x1D) { ctrl = !rel; return; }
        if (rel) return;
        switch (sc) {
        case 0x48: kpush(KEY_UP); break;    case 0x50: kpush(KEY_DOWN); break;
        case 0x4B: kpush(KEY_LEFT); break;  case 0x4D: kpush(KEY_RIGHT); break;
        case 0x47: kpush(KEY_HOME); break;  case 0x4F: kpush(KEY_END); break;
        case 0x53: kpush(KEY_DEL); break;   case 0x5B: case 0x5C: kpush(KEY_SUPER); break;
        case 0x1C: kpush('\n'); break;      case 0x35: kpush('/'); break;
        }
        return;
    }
    if (sc == 0x2A || sc == 0x36) { shift = !rel; return; }
    if (sc == 0x1D) { ctrl = !rel; return; }
    if (rel) return;
    if (sc == 0x3A) { caps = !caps; return; }
    if (sc >= 0x58) return;

    int c;
    if (kbd_azerty && altgr && sc < 0x0E && az_altgr[sc]) c = (uint8_t)az_altgr[sc];
    else {
        const char *lo = kbd_azerty ? az_lo : qw_lo, *hi = kbd_azerty ? az_hi : qw_hi;
        bool up = shift;
        uint8_t l = lo[sc];
        if (caps && ((l >= 'a' && l <= 'z') || l >= 0xE0)) up = !up;
        c = (uint8_t)(up ? hi[sc] : lo[sc]);
        if (caps && !shift && l >= 0xE0 && !hi[sc]) c = l - 0x20;  /* é -> É avec Verr. Maj */
    }
    if (!c) return;
    if (ctrl && !altgr) {                              /* raccourcis du navigateur */
        int l = c | 32;
        if (l == 'k' || l == 't' || l == 'w' || l == 'l') { kpush(KEY_CTRL + l); return; }
    }
    if (kbd_azerty && !altgr && sc == 0x1A) {          /* touches mortes */
        if (c == '^') { dead_circ = true; return; }
        if (c == 0xA8) { dead_trema = true; return; }
    }
    if (dead_circ || dead_trema) {
        int d = dead_circ ? '^' : 0xA8;
        dead_circ = dead_trema = false;
        int k = compose(d, c);
        if (k >= 0) { kpush(k); return; }
        kpush(d == '^' ? '^' : 0xA8);
        if (c == ' ') return;
    }
    kpush(c);
}

static void kbd_irq(regs_t *r) {
    (void)r;
    kbd_scancode(inb(0x60));
}

/* appelé hors interruption (clavier USB) : on bloque les interruptions le temps de traiter le code */
void kbd_inject(uint8_t sc) {
    uint32_t fl;
    __asm__ volatile("pushf; pop %0; cli" : "=r"(fl));
    kbd_scancode(sc);
    if (fl & 0x200) __asm__ volatile("sti");
}

void kbd_init(void) {
    while (inb(0x64) & 1) inb(0x60);
    irq_install(1, kbd_irq);
}

int kbd_get(void) {
    if (khead == ktail) return -1;
    int c = kbuf[ktail];
    ktail = (ktail + 1) % 64;
    return c;
}

/* ======================= souris PS/2 ======================= */
static mouse_evt_t mbuf[64];
static volatile int mhead, mtail;
static uint8_t mpkt[4];
static int mcycle, mpkt_len = 3;          /* 4 octets si la souris a une molette */

static void ps2_wait_w(void) { for (int i = 0; i < 100000 && (inb(0x64) & 2); i++) {} }
static void ps2_wait_r(void) { for (int i = 0; i < 100000 && !(inb(0x64) & 1); i++) {} }
static void mouse_cmd(uint8_t c) {
    ps2_wait_w(); outb(0x64, 0xD4);
    ps2_wait_w(); outb(0x60, c);
    ps2_wait_r(); inb(0x60);              /* ACK */
}
static void mouse_cmd2(uint8_t c, uint8_t arg) { mouse_cmd(c); mouse_cmd(arg); }

static void mouse_irq(regs_t *r) {
    (void)r;
    uint8_t b = inb(0x60);
    if (mcycle == 0 && !(b & 0x08)) return;   /* resynchronisation */
    mpkt[mcycle++] = b;
    if (mcycle < mpkt_len) return;
    mcycle = 0;
    if (mpkt[0] & 0xC0) return;               /* débordement */
    mouse_evt_t e;
    e.dx = (int)mpkt[1] - ((mpkt[0] & 0x10) ? 256 : 0);
    e.dy = -((int)mpkt[2] - ((mpkt[0] & 0x20) ? 256 : 0));
    e.buttons = mpkt[0] & 7;
    e.dz = mpkt_len == 4 ? (int8_t)(mpkt[3] << 4) >> 4 : 0;
    int n = (mhead + 1) % 64;
    if (n != mtail) { mbuf[mhead] = e; mhead = n; }
}

/* souris USB (usb.c) : même file d'événements que la souris PS/2 */
void mouse_inject(int dx, int dy, int dz, uint8_t buttons) {
    uint32_t fl;
    __asm__ volatile("pushf; pop %0; cli" : "=r"(fl));
    int n = (mhead + 1) % 64;
    if (n != mtail) { mbuf[mhead] = (mouse_evt_t){ dx, dy, dz, buttons & 7 }; mhead = n; }
    if (fl & 0x200) __asm__ volatile("sti");
}

void mouse_init(void) {
    ps2_wait_w(); outb(0x64, 0xA8);
    ps2_wait_w(); outb(0x64, 0x20);
    ps2_wait_r(); uint8_t st = (inb(0x60) | 2) & ~0x20;
    ps2_wait_w(); outb(0x64, 0x60);
    ps2_wait_w(); outb(0x60, st);
    mouse_cmd(0xF6);
    /* séquence « IntelliMouse » : active la molette si elle existe */
    mouse_cmd2(0xF3, 200); mouse_cmd2(0xF3, 100); mouse_cmd2(0xF3, 80);
    mouse_cmd(0xF2);
    ps2_wait_r(); uint8_t id = inb(0x60);
    if (id == 3) mpkt_len = 4;
    kprintf("Souris : identifiant %u (%s)\n", id, id == 3 ? "molette" : "standard");
    mouse_cmd2(0xF3, 100);                /* 100 mesures/s : curseur fluide */
    mouse_cmd(0xF4);
    irq_install(12, mouse_irq);
}

bool mouse_get(mouse_evt_t *e) {
    if (mhead == mtail) return false;
    *e = mbuf[mtail];
    mtail = (mtail + 1) % 64;
    return true;
}

/* ======================= horloge CMOS ======================= */
static uint8_t cmos(uint8_t reg) { outb(0x70, reg); return inb(0x71); }
static int bcd(int v) { return (v & 0x0F) + (v >> 4) * 10; }

void rtc_read(rtc_time_t *t) {
    while (cmos(0x0A) & 0x80) {}
    uint8_t b = cmos(0x0B);
    int s = cmos(0), m = cmos(2), h = cmos(4), d = cmos(7), mo = cmos(8), y = cmos(9);
    if (!(b & 4)) { s = bcd(s); m = bcd(m); h = bcd(h & 0x7F) | (h & 0x80); d = bcd(d); mo = bcd(mo); y = bcd(y); }
    if (!(b & 2) && (h & 0x80)) h = ((h & 0x7F) + 12) % 24;
    t->sec = s; t->min = m; t->hour = h & 0x7F; t->day = d; t->month = mo; t->year = 2000 + y;
}
