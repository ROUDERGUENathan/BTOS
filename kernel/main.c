/* BTOS — fonction principale du noyau */
#include "disk.h"
#include "wm.h"
#include "vfs.h"
#include "net.h"
#include "son.h"

extern uint8_t kernel_end[];

void kmain(uint32_t magic, multiboot_info_t *mb) {
    serial_init();
    kprintf("\nBTOS demarre...\n");
    if (magic != 0x2BADB002) panic("pas demarre par un chargeur Multiboot");

    cpu_init();

    /* la mémoire libre commence après le noyau et les modules chargés par GRUB */
    uintptr_t free_start = (uintptr_t)kernel_end;
    const uint8_t *initrd = 0; size_t initrd_len = 0;
    if ((mb->flags & 8) && mb->mods_count) {
        multiboot_mod_t *m = (multiboot_mod_t *)mb->mods_addr;
        initrd = (const uint8_t *)m[0].start;
        initrd_len = m[0].end - m[0].start;
        for (uint32_t i = 0; i < mb->mods_count; i++) if (m[i].end > free_start) free_start = m[i].end;
    }
    uintptr_t mem_end = 0x100000 + (uintptr_t)mb->mem_upper * 1024;
    if (mem_end > 0x40000000) mem_end = 0x40000000;
    heap_init((free_start + 0xFFFF) & ~0xFFFFu, mem_end);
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
