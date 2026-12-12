#!/bin/sh
# Tests exFAT de BTOS (PC Linux avec gcc et udisks) : BTOS écrit, puis le pilote exFAT du noyau Linux relit et
# écrit à son tour, puis BTOS relit et modifie. verif.py contrôle le volume après chaque étape.
# Échoue au moindre problème (test, AddressSanitizer, verif.py, ou contenu différent sous Linux).
cd "$(dirname "$0")"
T=/tmp/btos-exfat; mkdir -p $T
I=$T/cle.img
dd if=/dev/zero of=$I bs=1M count=64 status=none
gcc -O1 -g -DFAT_TEST -Wall -Wextra -Werror -fsanitize=address,undefined -I../fat -I../../kernel test.c ../../kernel/fat.c ../../kernel/exfat.c -o $T/test || exit 1
L=; M=
nettoie() { [ -n "$M" ] && udisksctl unmount --no-user-interaction -b $L > /dev/null 2>&1; [ -n "$L" ] && udisksctl loop-delete --no-user-interaction -b $L > /dev/null 2>&1; }
trap nettoie EXIT
echec() { echo "ÉCHEC : $1"; exit 1; }
monte() {
    L=$(udisksctl loop-setup --no-user-interaction -f $I -o 1048576 | sed -n 's/.* as \(.*\)\.$/\1/p')
    [ -n "$L" ] || echec "udisksctl loop-setup"
    sleep 1
    M=$(findmnt -n -o TARGET $L)
    [ -n "$M" ] || M=$(udisksctl mount --no-user-interaction -b $L -t exfat | sed -n 's/.* at \(.*\)$/\1/p')
    [ -n "$M" ] || echec "Linux refuse de monter le volume"
}
demonte() { sync; udisksctl unmount --no-user-interaction -b $L > /dev/null || echec "démontage"; M=
    udisksctl loop-delete --no-user-interaction -b $L > /dev/null 2>&1; L=; }   # souvent déjà libéré par le démontage

echo "--- 1. BTOS formate et écrit"
$T/test $I format > $T/s1.txt 2>&1 || { cat $T/s1.txt; echec "tests BTOS (étape 1)"; }
grep -v "^  " $T/s1.txt
python3 verif.py $I 2048 || echec "verif.py après BTOS"

echo "--- 2. Linux relit et écrit"
monte
python3 - "$M" <<'X' || exit 1
import sys, os
m = sys.argv[1]
big = bytes((i * 7 + i // 513) & 255 for i in range(300000))
assert open(m + '/Documents/Été à la plage.txt').read() == 'soleil', 'nom accentué'
assert open(m + '/Documents/gros.bin', 'rb').read() == big, 'gros.bin'
assert open(m + '/Documents/moyen.bin', 'rb').read() == big[:5000], 'moyen.bin'
assert open(m + '/lisez-moi.TXT', 'rb').read() == b'Bonjour depuis BTOS !\n', 'casse (empreinte du nom)'
assert len(os.listdir(m + '/Beaucoup')) == 299, 'Beaucoup'
assert not os.path.exists(m + '/Temp'), 'Temp'
assert os.path.getsize(m + '/vide.txt') == 0
os.makedirs(m + '/Linux/Sous dossier')
open(m + '/Linux/écrit par Linux.txt', 'w').write('bonjour de linux\n')
open(m + '/Linux/gros linux.bin', 'wb').write(bytes((i * 13 + i // 777) & 255 for i in range(1000000)))
open(m + '/Linux/Sous dossier/Un nom vraiment très très long écrit par le pilote exFAT de Linux.txt', 'w').write('long\n')
os.remove(m + '/Lisez-moi.txt')
print('Linux relit les fichiers écrits par BTOS et en ajoute.')
X
demonte
python3 verif.py $I 2048 || echec "verif.py après Linux"

echo "--- 3. BTOS relit ce que Linux a écrit, et modifie"
$T/test $I relire > $T/s3.txt 2>&1 || { cat $T/s3.txt; echec "tests BTOS (étape 3)"; }
grep -v "^  " $T/s3.txt
python3 verif.py $I 2048 || echec "verif.py après BTOS (étape 3)"

echo "--- 4. Linux relit"
monte
python3 - "$M" <<'X' || exit 1
import sys, os
m = sys.argv[1] + '/Linux'
assert open(m + '/écrit par Linux.txt').read() == 'remplacé par BTOS', 'réécriture'
assert not os.path.exists(m + '/gros linux.bin'), 'suppression'
d = m + '/Sous dossier'
assert len(os.listdir(d)) == 202, len(os.listdir(d))
assert open(d + '/f199.txt').read() == '/Linux/Sous dossier/f199.txt'
print('Linux relit les modifications de BTOS.')
X
demonte
echo "exFAT : Linux et BTOS se relisent mutuellement. Tout est bon."
