#!/usr/bin/env python3
"""Génère kernel/racines.h à partir des autorités de confiance du système.

Source par défaut : /etc/ssl/certs/ca-certificates.crt (paquet Debian/Ubuntu
« ca-certificates », liste de Mozilla). On ne garde que le nom et la clé publique.

    python3 tools/racines.py > kernel/racines.h
"""
import base64
import re
import sys


def elements(d):
    """Découpe une suite DER en (tag, contenu, élément complet)."""
    i = 0
    while i < len(d):
        debut, tag, l = i, d[i], d[i + 1]
        i += 2
        if l & 0x80:
            n = l & 0x7F
            l = int.from_bytes(d[i:i + n], "big")
            i += n
        yield tag, d[i:i + l], d[debut:i + l]
        i += l


def sujet_et_cle(der):
    certificat = next(elements(der))[1]
    tbs = list(elements(next(elements(certificat))[1]))
    if tbs[0][0] == 0xA0:                       # version
        tbs = tbs[1:]
    return tbs[4][2], tbs[5][2]                 # sujet, subjectPublicKeyInfo


def tableau(nom, octets):
    lignes = [",".join(str(b) for b in octets[i:i + 24]) for i in range(0, len(octets), 24)]
    return "static const uint8_t %s[] = {\n%s\n};\n" % (nom, ",\n".join(lignes))


def main():
    chemin = sys.argv[1] if len(sys.argv) > 1 else "/etc/ssl/certs/ca-certificates.crt"
    texte = open(chemin, encoding="ascii", errors="ignore").read()
    blocs = re.findall(r"-----BEGIN CERTIFICATE-----(.*?)-----END CERTIFICATE-----", texte, re.S)
    print("/* Autorités de certification de confiance (nom et clé publique).")
    print(" * Produit par tools/racines.py : ne pas modifier à la main. */")
    entrees = []
    for i, b in enumerate(blocs):
        sujet, cle = sujet_et_cle(base64.b64decode(b))
        print(tableau("rs%d" % i, sujet) + tableau("rk%d" % i, cle), end="")
        entrees.append("    { rs%d, sizeof rs%d, rk%d, sizeof rk%d }," % (i, i, i, i))
    print("static const racine_t racines_integrees[] = {")
    print("\n".join(entrees))
    print("};")


if __name__ == "__main__":
    main()
