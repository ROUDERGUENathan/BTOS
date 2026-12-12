# CLAUDE.md — règles du projet BTOS

> **Reprise en cours :** lire `REPRISE.md` en premier (état du projet, travail YouTube en cours, commandes).


Ce fichier est lu automatiquement par Claude Code. Il sert de contexte commun aux deux
développeurs (et à leurs Claude respectifs). Mettez-le à jour quand une décision change.

## Le projet
- OS écrit **de zéro** : aucun code de Linux, de Windows, ni d'un autre OS. Pas de copier-coller
  de projets existants (ReactOS, Wine, SerenityOS…). On peut s'inspirer des documentations
  publiques (OSDev wiki, spécifications Microsoft du format PE, Intel SDM).
- Objectif : faire tourner les programmes Windows (.exe) en réimplémentant l'API Win32 nous-mêmes.
- Style visuel « verre » : fenêtres translucides et floutées, coins arrondis (14 px), ombres douces,
  texte sombre sur verre clair, accent bleu `RGB(80,120,255)`. Rester cohérent avec `wm.c`.
- Langue : interface, messages et commentaires **en français**.

## Architecture (v0.8)
- x86 32 bits, mode protégé, pas encore de pagination ni de multitâche (tout en anneau 0).
- Mémoire : `kmalloc/kfree` (mem.c), tas après le noyau et l'initrd.
- Affichage : tout est redessiné dans `screen` (tampon hors écran) puis copié par `gfx_present()`.
- Fenêtres : `window_t` avec des fonctions `paint`, `key`, `mouse`. Une app = une fonction `app_xxx()` dans apps.c.
- Fichiers : archive TAR chargée en RAM par GRUB (`rootfs/` → `C:\`). Si BTOS est installé sur un disque ATA
  (install.c), les fichiers de la partition FAT32 sont chargés par-dessus au démarrage et chaque `vfs_write`,
  `vfs_remove`, `vfs_mkdir` est aussi écrit sur le disque (`vfs_set_store`). `\Systeme` vient toujours de l'archive.
- Disque : ata.c (IDE en PIO, sans IRQ, + liste commune des disques), ahci.c (SATA/AHCI par DMA, emplacement de
  commande 0, sans IRQ ; adresses physiques = adresses du noyau : la pagination est à l'identique, voir pagination.c, et la page 0 est interdite), fat.c (FAT32 + noms longs, testé sur PC : `tests/fat/lancer.sh` + fsck.fat),
  exfat.c (exFAT, appelé par les fonctions `fat_*` quand le volume est en exFAT ; testé sur PC contre le pilote exFAT
  du noyau Linux monté par udisks : `tests/exfat/lancer.sh`, et vérifié par `tests/exfat/verif.py`).
  Disque installé : MBR (boot/mbr.asm), secteur 1 = table « BTOSBOOT », secteurs 2–62 = boot/etape2.asm (lit le
  noyau ELF et l'initrd, mode VESA, infos Multiboot), noyau au secteur 64, partition FAT32 à partir du secteur 32768 (16 Mo).
  L'installation est BIOS (Legacy) seulement ; le CD ou la clé démarrent aussi en UEFI (grub-efi-amd64-bin). Pas de NVMe.
- USB : usb.c (xHCI sans IRQ ; hubs USB 2 et 1.1 en cascade, 5 étages, avec « route string » et TT ; pas la partie
  SuperSpeed des hubs USB 3) : claviers et souris en protocole « boot » (rapports traduits en codes PS/2
  et passés à `kbd_inject` / `mouse_inject`, répétition des touches faite par logiciel, lus par `usb_poll` à chaque
  tour de boucle) et clés USB Bulk-Only/SCSI. Démarré automatiquement après `wm_init` (il faut l'horloge) ; la
  commande `usb` cherche les clés branchées depuis (aussi sur les hubs). Pas de détection du débranchement. La clé FAT32 ou exFAT apparaît dans `C:\USB` (fichiers chargés en mémoire, 96 Mo au plus) ;
  `install.c` aiguille les écritures : `/USB/...` → clé, le reste → disque d'installation. Test : `-device qemu-xhci
  -device usb-storage` (voir docs/FEUILLE-DE-ROUTE.md). Test SATA : `qemu-system-i386 -machine q35 ...`. Le noyau et le chargeur sont copiés dans l'initrd
  (`\Systeme\noyau.elf`, `\Systeme\demarrage\`) par le Makefile pour que l'installateur les trouve.
- .exe : `pe.c` charge le PE32, applique les relocalisations et relie les imports à la table `exports[]`.
  **Ajouter une fonction Win32** = écrire `static ... WINAPI k_Nom(...)` + une ligne dans `exports[]`.
  Un .exe dont un import manque est refusé avec la liste des fonctions manquantes.
- Son : son.c (AC97) et son_hda.c (Intel HD Audio), même interface son.h. Arrêt : acpi.c.
- Réseau : net.c (RTL8139) et e1000.c (Intel PRO/1000), interrogées en boucle, pas d'IRQ. Les attentes réseau appellent `net_idle` (= `wm_pump`)
  pour que l'interface reste fluide. TCP client : une seule connexion à la fois.
- HTTPS : crypto.c (primitives testées contre les vecteurs de référence) + tls.c (TLS 1.3 client). `http_get(..., https, ...)`.
  Les certificats sont vérifiés (x509.c, pk.c, racines.h), sans révocation ; code non relu par une personne.
- Navigateur : browser.c, analyse HTML tolérante → liste de « runs » (morceaux de texte positionnés), recalculée si la largeur change.
- JavaScript : js.c (sans dépendance au noyau, testable sur PC avec `tests/js/lancer.sh`). Mémoire en « arène »
  libérée d'un coup ; limites : 8 millions d'étapes, 70 appels imbriqués. Dans le noyau, toujours passer par
  `kjs_run()` (jsrun.c) qui utilise une pile dédiée de 4 Mo.
- YouTube (v0.9) : si la passerelle du PC répond (10.0.2.2:8090, tools/passerelle-youtube.py, yt-dlp + ffmpeg),
  youtube.com est demandé en `/api/...` (texte « BTYT1 », champs séparés par des tabulations) et dessiné par la
  « vue YouTube » de browser.c (`yt_parse`, `yt_render`, `yt_click`). Vidéo : video.c lit le flux BTV1 (TCP n° 3).
  Exception à « tout de zéro » : yt-dlp et ffmpeg tournent sur le PC, jamais dans le noyau.
- YouTube sans passerelle : browser.c extrait `ytInitialData` / `ytInitialPlayerResponse` et les fait exécuter avec
  `rootfs/Systeme/youtube.js` (pages de test dans `tests/youtube/`, sortie identique sous Node.js).
- TCP : plusieurs connexions (emplacements). `tcp_use(n)` choisit la connexion courante ; le navigateur utilise
  l'emplacement 0, l'écran distant le 1. Toujours restaurer l'emplacement précédent.
- Écran distant : vnc.c (RFB 3.8, encodages Raw + CopyRect), lu à chaque tour de boucle via `wm_add_idle`.
  Toujours indiquer à l'écran que le rendu est fait par l'ordinateur distant.
- BTIA (IA) : ai.c parle à Ollama, avec appels d'outils (liste `TOOLS`, exécution dans `tool_exec`). Toute action
  destructrice passe par `wm_confirm()`. Ajouter un outil = une entrée dans `TOOLS` + un cas dans `tool_exec`.
- IA : ai.c parle à Ollama (http://10.0.2.2:11434, API /api/chat en flux NDJSON), connexion TCP n°2.
  Test sans modèle : `python3 tests/ia/faux-ollama.py` sur le PC, puis `make run`.
- Images : jpeg.c (baseline uniquement) ; le navigateur charge les <img> après le texte.
- Curseur : dessiné directement dans le framebuffer (`gfx_fb_plot`), jamais dans `screen`. Un mouvement de souris
  sans changement visuel ne déclenche pas de recomposition : les fenêtres peuvent fournir `hover()` pour le signaler.
- Chaînes : UTF-8 dans le code ; les octets Latin-1 isolés (claviers, .exe) sont aussi acceptés par `utf8_next`.

## Conventions
- C11 (gnu11), freestanding, pas de bibliothèque standard : utiliser lib.c.
- Indentation 4 espaces, accolades sur la même ligne, noms en `snake_case`.
- Pas d'avertissement de compilation toléré (`make` doit être propre).
- Tester avec `make run` avant chaque pull request ; joindre une capture si l'interface change.

## Travail à deux
- Une branche par fonctionnalité (`feat/pilote-disque`, `feat/win32-fenetres`…), puis pull request.
- Se répartir par fichier/module pour éviter les conflits ; annoncer dans `docs/FEUILLE-DE-ROUTE.md`
  qui prend quoi (colonne « Qui »).

## Commandes
- `make` : construit `build/btos.iso`
- `make run` : lance dans QEMU (journal du noyau sur le terminal via le port série)
- `make fonts` : régénère les polices (Python + Pillow)
