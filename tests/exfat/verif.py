#!/usr/bin/env python3
"""Vérification indépendante d'un volume exFAT (écrite à part de exfat.c, d'après la spécification) :
somme du secteur de démarrage, sommes de contrôle des ensembles d'entrées, empreintes des noms,
chaînes de clusters, bitmap (aucun cluster utilisé deux fois, non marqué, ou marqué sans être utilisé)."""
import struct, sys

img = open(sys.argv[1], 'rb').read()
off = int(sys.argv[2]) * 512
errs = []
def sec(n, k=1): return img[off + n * 512: off + (n + k) * 512]
b = sec(0)
assert b[3:11] == b'EXFAT   ', 'pas exFAT'
fatoff, fatlen, heap, nclus, root = struct.unpack_from('<IIIII', b, 80)
shift = b[109]; cb = 512 << shift
s = 0
reg = sec(0, 11)
for i, x in enumerate(reg):
    if i in (106, 107, 112): continue
    s = (((s & 1) << 31) + (s >> 1) + x) & 0xFFFFFFFF
if struct.unpack_from('<I', sec(11))[0] != s: errs.append('somme du secteur de démarrage')
fat = sec(fatoff, fatlen)
def fnext(c): return struct.unpack_from('<I', fat, c * 4)[0]
def clus(c): return img[off + (heap + (c - 2) * (1 << shift)) * 512: off + (heap + (c - 1) * (1 << shift)) * 512]
def chain(first, size, nofat, what):
    n = (size + cb - 1) // cb
    if first == 0:
        if size: errs.append(f'{what} : taille {size} sans cluster')
        return []
    out = []
    if nofat:
        out = list(range(first, first + n))
    else:
        c = first
        while True:
            if not (2 <= c < nclus + 2): errs.append(f'{what} : cluster {c:#x} invalide'); break
            out.append(c)
            if len(out) > nclus: errs.append(f'{what} : chaîne en boucle'); break
            c = fnext(c)
            if c == 0xFFFFFFFF: break
        if len(out) != n: errs.append(f'{what} : {len(out)} clusters pour {size} octets')
    return out
used = {}
def mark(cs, what):
    for c in cs:
        if c in used: errs.append(f'cluster {c} utilisé par {used[c]} et {what}')
        used[c] = what
# la racine : taille inconnue, on suit la chaîne
rootc = []; c = root
while 2 <= c < nclus + 2 and len(rootc) <= nclus:
    rootc.append(c); c = fnext(c)
    if c == 0xFFFFFFFF: break
mark(rootc, '/')
rd = b''.join(clus(c) for c in rootc)
bm = up = None
for i in range(0, len(rd), 32):
    t = rd[i]
    if t == 0x81: bm = struct.unpack_from('<IQ', rd, i + 20)
    if t == 0x82: up = struct.unpack_from('<IQ', rd, i + 20); upsum = struct.unpack_from('<I', rd, i + 4)[0]
    if t == 0: break
bmc = chain(bm[0], bm[1], False, 'bitmap'); mark(bmc, 'bitmap')
upc = chain(up[0], up[1], False, 'majuscules'); mark(upc, 'majuscules')
bmdata = b''.join(clus(c) for c in bmc)
updata = b''.join(clus(c) for c in upc)[:up[1]]
s = 0
for x in updata: s = (((s & 1) << 31) + (s >> 1) + x) & 0xFFFFFFFF
if s != upsum: errs.append('somme de la table des majuscules')
upt = list(range(65536)); ch = 0; k = 0
while k + 1 < len(updata):
    v = struct.unpack_from('<H', updata, k)[0]
    if v == 0xFFFF: ch += struct.unpack_from('<H', updata, k + 2)[0]; k += 4
    else: upt[ch] = v; ch += 1; k += 2
count = [0, 0]
def walk(data, path, depth):
    i = 0; ended = False
    while i < len(data):
        t = data[i]
        if t == 0: ended = True; i += 32; continue
        if ended: errs.append(f'{path} : entrée {t:#x} après la fin du dossier'); i += 32; continue
        if t != 0x85: i += 32; continue
        n = data[i + 1]
        es = data[i: i + 32 * (n + 1)]
        if len(es) < 32 * (n + 1) or es[32] != 0xC0: errs.append(f'{path} : ensemble incomplet'); i += 32; continue
        s = 0
        for j, x in enumerate(es):
            if j in (2, 3): continue
            s = (((s & 1) << 15) + (s >> 1) + x) & 0xFFFF
        flags = es[33]; L = es[35]; h = struct.unpack_from('<H', es, 36)[0]
        vdl, = struct.unpack_from('<Q', es, 40); first, size = struct.unpack_from('<IQ', es, 52)
        name = []
        for j in range(2, n + 1):
            e = es[32 * j: 32 * j + 32]
            if e[0] != 0xC1: errs.append(f'{path} : entrée nom manquante'); break
            name += struct.unpack_from('<15H', e, 2)
        if n - 1 != (L + 14) // 15: errs.append(f'{path} : {n - 1} entrées nom pour {L} caractères')
        name = name[:L]
        nm = ''.join(map(chr, name)); full = path.rstrip('/') + '/' + nm
        if s != struct.unpack_from('<H', es, 2)[0]: errs.append(f'{full} : somme de contrôle de l\'ensemble')
        hh = 0
        for c in name:
            u = upt[c]
            for x in (u & 255, u >> 8): hh = (((hh & 1) << 15) + (hh >> 1) + x) & 0xFFFF
        if hh != h: errs.append(f'{full} : empreinte du nom')
        if vdl > size: errs.append(f'{full} : ValidDataLength > DataLength')
        attr = struct.unpack_from('<H', es, 4)[0]
        cs = chain(first, size, flags & 2, full); mark(cs, full)
        if attr & 0x10:
            count[1] += 1
            if size != len(cs) * cb: errs.append(f'{full} : taille de dossier {size}')
            walk(b''.join(clus(c) for c in cs), full, depth + 1)
        else: count[0] += 1
        i += 32 * (n + 1)
walk(rd, '/', 0)
for c in range(2, nclus + 2):
    on = bmdata[(c - 2) // 8] >> ((c - 2) % 8) & 1
    if on and c not in used: errs.append(f'cluster {c} marqué occupé mais perdu')
    if not on and c in used: errs.append(f'cluster {c} utilisé par {used[c]} mais libre dans le bitmap')
for e in errs[:30]: print('ERREUR :', e)
print(f'verif.py : {count[0]} fichiers, {count[1]} dossiers, {len(used)} clusters utilisés, {len(errs)} erreur(s)')
sys.exit(1 if errs else 0)
