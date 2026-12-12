/* BTOS — fonction principale du noyau */
#include "disk.h"
#include "wm.h"
#include "vfs.h"
#include "net.h"
#include "son.h"
#include "acpi.h"
#include "pagination.h"

extern uint8_t kernel_end[];

/* une zone de la carte mémoire Multiboot (« size » ne compte pas dans la taille annoncée) */
typedef struct { uint32_t size; uint64_t addr, len; uint32_t type; } __attribute__((packed)) zone_t;

/* Où mettre le tas. En UEFI la mémoire est découpée : « mem_upper » s'arrête au premier trou, parfois après
 * quelques Mo seulement. On prend donc la plus grande zone libre de la carte mémoire (sous 1 Go). */
static void zone_tas(const multiboot_info_t *mb, uintptr_t libre, uintptr_t *debut, uintptr_t *fin) {
    uint64_t haut = 0x100000 + (uint64_t)mb->mem_upper * 1024;
    *debut = libre;
    *fin = haut > 0x40000000 ? 0x40000000 : (uintptr_t)haut;
    if (!(mb->flags & 64)) return;
    uintptr_t meilleur = *fin > libre ? *fin - libre : 0;
    for (uint32_t a = mb->mmap_addr; a < mb->mmap_addr + mb->mmap_length;) {
        const zone_t *z = (const zone_t *)(uintptr_t)a;
        a += z->size + 4;
        if (z->type == 3 || z->type == 4) acpi_zone(z->addr, z->len);    /* tables ACPI */
        if (z->type != 1 || z->addr >= 0x40000000) continue;            /* 1 : mémoire libre */
        uint64_t d = z->addr > libre ? z->addr : libre, f = z->addr + z->len;
        if (f > 0x40000000) f = 0x40000000;
        if (f > d && f - d > meilleur) { meilleur = (uintptr_t)(f - d); *debut = (uintptr_t)d; *fin = (uintptr_t)f; }
    }
}

void kmain(uint32_t magic, multiboot_info_t *mb) {
    serial_init();
    kprintf("\nBTOS demarre...\n");
    if (magic != 0x2BADB002) panic("pas demarre par un chargeur Multiboot");

    cpu_init();
    pagination_init();              /* à partir d'ici, un pointeur nul plante au lieu de corrompre */

    /* la mémoire libre commence après le noyau et les modules chargés par GRUB */
    uintptr_t free_start = (uintptr_t)kernel_end;
    const uint8_t *initrd = 0; size_t initrd_len = 0;
    if ((mb->flags & 8) && mb->mods_count) {
        multiboot_mod_t *m = (multiboot_mod_t *)mb->mods_addr;
        initrd = (const uint8_t *)m[0].start;
        initrd_len = m[0].end - m[0].start;
        for (uint32_t i = 0; i < mb->mods_count; i++) if (m[i].end > free_start) free_start = m[i].end;
    }
    static multiboot_info_t infos;
    infos = *mb;                                    /* le tas peut recouvrir ce que GRUB nous a laissé */
    mb = &infos;
    uintptr_t debut, fin;
    zone_tas(mb, free_start, &debut, &fin);
    heap_init((debut + 0xFFFF) & ~0xFFFFu, fin);
    kprintf("Memoire : %u Mo disponibles\n", heap_total() >> 20);

    if (initrd) vfs_init(initrd, initrd_len);
    storage_init(initrd, initrd_len);           /* C:\ enregistré sur disque si BTOS y est installé */
    gfx_init(mb);

    timer_init();
    kbd_init();
    mouse_init();
    __asm__ volatile("sti");

    net_init();
    int son = snd_init();
    kprintf(son == 2 ? "Son : Intel HD Audio\n" : son ? "Son : AC97\n" : "Son : aucune carte\n");
    wm_init();
    disk_scan_usb();                            /* USB : claviers, souris et clés (après sti : il faut l'horloge) */
    wm_add_idle(usb_poll);
    net_idle = wm_pump;
    wm_notify(net.configured ? "Bienvenue dans BTOS ! Connecté à Internet." : "Bienvenue dans BTOS ! (hors ligne)");
    wm_run();
}
