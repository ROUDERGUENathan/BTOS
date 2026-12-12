#!/bin/sh
# Tests du système de fichiers FAT32 de BTOS (PC Linux avec gcc, dosfstools et mtools).
# Échoue si un test échoue, si AddressSanitizer trouve une erreur ou si fsck.fat signale un problème.
cd "$(dirname "$0")"
T=/tmp/btos-fat; mkdir -p $T
dd if=/dev/zero of=$T/disque.img bs=1M count=64 status=none
gcc -O1 -g -DFAT_TEST -Wall -Wextra -fsanitize=address,undefined -I. -I../../kernel test.c ../../kernel/fat.c ../../kernel/exfat.c -o $T/test || exit 1
$T/test $T/disque.img > $T/sortie.txt 2>&1; r=$?
grep -vE "^  (\[d\]|   ) /" $T/sortie.txt
[ $r -eq 0 ] || { echo "ÉCHEC des tests (code $r)"; exit 1; }
dd if=$T/disque.img of=$T/part.img bs=512 skip=2048 status=none
echo "--- fsck.fat (vérification officielle de Linux)"
/usr/sbin/fsck.fat -n $T/part.img > $T/fsck.txt 2>&1; r=$?
tail -1 $T/fsck.txt
if [ $r -ne 0 ] || grep -qiE "uninitialized|wrong|differ|lost|bad|invalid" $T/fsck.txt; then cat $T/fsck.txt; echo "ÉCHEC : fsck.fat signale un problème"; exit 1; fi
echo "--- mtools (lecture par Linux)"
MTOOLS_SKIP_CHECK=1 mtype -i $T/part.img "::/Documents/Été à la plage.txt" | grep -q soleil || { echo "ÉCHEC : mtools ne relit pas le fichier"; exit 1; }
echo "Linux relit les fichiers écrits par BTOS. Tout est bon."
