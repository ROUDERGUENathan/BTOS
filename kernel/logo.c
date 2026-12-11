/* BTOS — affichage du logo. */
#include "logo.h"
#include "logo_data.h"

void logo_dessiner(surface_t *s, int x, int y, int cote) {
    for (int j = 0; j < cote; j++) {
        int ty = y + j;
        if (ty < s->clip.y || ty >= s->clip.y + s->clip.h) continue;
        int y0 = j * LOGO_COTE / cote, y1 = (j + 1) * LOGO_COTE / cote;
        if (y1 <= y0) y1 = y0 + 1;
        for (int i = 0; i < cote; i++) {
            int tx = x + i;
            if (tx < s->clip.x || tx >= s->clip.x + s->clip.w) continue;
            int x0 = i * LOGO_COTE / cote, x1 = (i + 1) * LOGO_COTE / cote;
            if (x1 <= x0) x1 = x0 + 1;
            /* moyenne des pixels source, pondérée par leur opacité */
            uint32_t a = 0, r = 0, v = 0, b = 0, n = 0;
            for (int sy = y0; sy < y1; sy++)
                for (int sx = x0; sx < x1; sx++, n++) {
                    uint32_t c = logo_pixels[sy * LOGO_COTE + sx], ca = c >> 24;
                    a += ca;
                    r += ((c >> 16) & 255) * ca;
                    v += ((c >> 8) & 255) * ca;
                    b += (c & 255) * ca;
                }
            if (!a) continue;
            uint32_t *p = &s->px[ty * s->w + tx];
            *p = blend(*p, RGB(r / a, v / a, b / a), (int)(a / n));
        }
    }
}
