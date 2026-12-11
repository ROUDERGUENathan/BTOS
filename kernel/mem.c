/* BTOS — allocateur mémoire du noyau (liste chaînée, first-fit, fusion des blocs libres) */
#include "kernel.h"

typedef struct block {
    size_t size;            /* taille utile */
    struct block *next;
    uint32_t free;
    uint32_t magic;
} block_t;

#define MAGIC 0x50524953u   /* "PRIS" */
static block_t *head;
static size_t total, used;

void heap_init(uintptr_t start, uintptr_t end) {
    start = (start + 15) & ~15u;
    head = (block_t *)start;
    head->size = end - start - sizeof(block_t);
    head->next = 0;
    head->free = 1;
    head->magic = MAGIC;
    total = head->size;
    used = 0;
}

void *kmalloc(size_t n) {
    /* refuser avant l'arrondi : une taille énorme repasserait à presque zéro */
    if (n > total) { kprintf("kmalloc: demande trop grande (%u octets)\n", n); return 0; }
    n = (n + 15) & ~15u;
    for (block_t *b = head; b; b = b->next) {
        if (!b->free || b->size < n) continue;
        if (b->size >= n + sizeof(block_t) + 64) {
            block_t *nb = (block_t *)((uint8_t *)(b + 1) + n);
            nb->size = b->size - n - sizeof(block_t);
            nb->next = b->next;
            nb->free = 1;
            nb->magic = MAGIC;
            b->next = nb;
            b->size = n;
        }
        b->free = 0;
        used += b->size;
        return b + 1;
    }
    kprintf("kmalloc: plus de memoire (%u octets)\n", n);
    return 0;
}

void *kcalloc(size_t n) {
    void *p = kmalloc(n);
    if (p) memset(p, 0, n);
    return p;
}

void kfree(void *p) {
    if (!p) return;
    block_t *b = (block_t *)p - 1;
    if (b->magic != MAGIC || b->free) { kprintf("kfree: bloc invalide %p\n", p); return; }
    b->free = 1;
    used -= b->size;
    for (block_t *c = head; c; c = c->next)
        while (c->free && c->next && c->next->free && (uint8_t *)(c + 1) + c->size == (uint8_t *)c->next) {
            c->size += sizeof(block_t) + c->next->size;
            c->next = c->next->next;
        }
}

size_t heap_used(void) { return used; }
size_t heap_total(void) { return total; }
