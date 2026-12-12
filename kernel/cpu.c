/* BTOS — initialisation du processeur : GDT, IDT, contrôleur d'interruptions (PIC) */
#include "kernel.h"
#include "plantage.h"

typedef struct { uint16_t limit_lo, base_lo; uint8_t base_mid, access, gran, base_hi; } __attribute__((packed)) gdt_entry_t;
typedef struct { uint16_t limit; uint32_t base; } __attribute__((packed)) table_ptr_t;
typedef struct { uint16_t off_lo, sel; uint8_t zero, flags; uint16_t off_hi; } __attribute__((packed)) idt_entry_t;

static gdt_entry_t gdt[3];
static idt_entry_t idt[256];
static table_ptr_t gdtp, idtp;
static irq_handler_t irq_handlers[16];

extern void gdt_flush(table_ptr_t *);
extern void idt_load(table_ptr_t *);
extern uint32_t isr_table[48];

static void gdt_set(int i, uint8_t access, uint8_t gran) {
    gdt[i] = (gdt_entry_t){ 0xFFFF, 0, 0, access, gran, 0 };
}

static void pic_remap(void) {
    uint8_t m1 = inb(0x21), m2 = inb(0xA1);
    outb(0x20, 0x11); io_wait(); outb(0xA0, 0x11); io_wait();
    outb(0x21, 0x20); io_wait(); outb(0xA1, 0x28); io_wait();   /* IRQ 0-15 -> vecteurs 32-47 */
    outb(0x21, 4);    io_wait(); outb(0xA1, 2);    io_wait();
    outb(0x21, 1);    io_wait(); outb(0xA1, 1);    io_wait();
    outb(0x21, m1); outb(0xA1, m2);
}

static void irq_unmask(int irq) {
    uint16_t port = irq < 8 ? 0x21 : 0xA1;
    outb(port, inb(port) & ~(1 << (irq & 7)));
    if (irq >= 8) outb(0x21, inb(0x21) & ~(1 << 2));
}

void irq_install(int irq, irq_handler_t h) {
    irq_handlers[irq] = h;
    irq_unmask(irq);
}

static const char *exc_names[] = {
    "Division par zero", "Debug", "NMI", "Point d'arret", "Debordement", "Hors limites",
    "Instruction invalide", "Pas de coprocesseur", "Double faute", "Segment coprocesseur",
    "TSS invalide", "Segment absent", "Faute de pile", "Protection generale", "Faute de page",
};

void isr_dispatch(regs_t *r) {
    if (r->num < 32) {
        kprintf("\nException %u (%s) err=%x eip=%p\n", r->num,
                r->num < 15 ? exc_names[r->num] : "?", r->err, r->eip);
        plantage_registres(r);
        panic(r->num < 15 ? exc_names[r->num] : "exception processeur");
    }
    int irq = r->num - 32;
    if (irq_handlers[irq]) irq_handlers[irq](r);
    if (irq >= 8) outb(0xA0, 0x20);
    outb(0x20, 0x20);
}

void cpu_init(void) {
    memset(gdt, 0, sizeof gdt);
    gdt_set(1, 0x9A, 0xCF);   /* code noyau 4 Go */
    gdt_set(2, 0x92, 0xCF);   /* données noyau 4 Go */
    gdtp = (table_ptr_t){ sizeof gdt - 1, (uint32_t)gdt };
    gdt_flush(&gdtp);

    pic_remap();
    outb(0x21, 0xFF); outb(0xA1, 0xFF);   /* tout masqué au départ */
    for (int i = 0; i < 48; i++) {
        uint32_t a = isr_table[i];
        idt[i] = (idt_entry_t){ a & 0xFFFF, 0x08, 0, 0x8E, a >> 16 };
    }
    idtp = (table_ptr_t){ sizeof idt - 1, (uint32_t)idt };
    idt_load(&idtp);

    /* active le FPU / SSE (utile pour les .exe compilés pour Windows) */
    uint32_t cr0, cr4;
    __asm__ volatile("mov %%cr0,%0" : "=r"(cr0));
    cr0 = (cr0 & ~(1u << 2)) | (1u << 1);
    __asm__ volatile("mov %0,%%cr0" :: "r"(cr0));
    __asm__ volatile("mov %%cr4,%0" : "=r"(cr4));
    cr4 |= (1u << 9) | (1u << 10);
    __asm__ volatile("mov %0,%%cr4" :: "r"(cr4));
    __asm__ volatile("fninit");
}
