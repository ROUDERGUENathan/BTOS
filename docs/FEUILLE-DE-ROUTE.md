# Feuille de route BTOS

Indiquez votre prénom dans la colonne « Qui » quand vous prenez une tâche.

## v0.1 « Aube » — fait
- [x] Démarrage, interruptions, clavier, souris, horloge
- [x] Moteur graphique et bureau « verre »
- [x] Terminal, Fichiers, Bloc-notes, À propos
- [x] Chargeur .exe (PE32) + 21 fonctions Win32 (console, mémoire, temps, MessageBoxA)

## v0.2 « Brise » — fait
- [x] Nom : BTOS
- [x] Pilote réseau RTL8139 + pile TCP/IP + DHCP + DNS + HTTP
- [x] Navigateur web (HTML, liens, historique, molette), commandes `reseau` et `ping`
- [x] Curseur fluide, molette de souris

## v0.3 « Cristal » — fait
- [x] TLS 1.3 écrit de zéro (X25519, AES-128-GCM, ChaCha20-Poly1305) : les sites https s'ouvrent

- [x] Navigateur : contenu <noscript>, redirections <meta refresh>, bandeau « ce site a besoin de JavaScript »

## v0.4 « Lumière » — fait
- [x] Moteur JavaScript écrit de zéro (console `js`, scripts des pages)
- [x] Décodeur JPEG + images dans le navigateur

## v0.5 « Écran » — fait
- [x] YouTube affiché par le moteur JavaScript (recherche, miniatures, page vidéo, suggestions)

## v0.6 « Fenêtre » — fait
- [x] Plusieurs connexions TCP simultanées
- [x] Écran distant (client VNC) : vrai Chrome / vrai YouTube affiché dans BTOS

## v0.7 « Esprit » — fait
- [x] Assistant IA local (Ollama sur le PC) : fenêtre de discussion + commande `ia`

## v0.8 « BTIA » — fait
- [x] BTIA : l'IA locale agit sur BTOS (13 outils, confirmations pour les actions risquées)

## v0.11 « Racines » — fait
- [x] Pilotes de disque IDE (ata.c) et SATA/AHCI par DMA (ahci.c), système de fichiers FAT32 avec noms longs (fat.c, tests dans `tests/fat`)
- [x] Chargeur de démarrage maison (boot/mbr.asm + boot/etape2.asm) : BTOS démarre du disque sans GRUB
- [x] Installateur (menu « Installer BTOS sur le disque » ou `disque installer`) ; C:\ est enregistré sur le disque
- [x] Clés USB (xHCI + stockage de masse) : commande `usb`, la clé FAT32 apparaît dans C:\USB, `usb ejecter`
  (test QEMU : `-device qemu-xhci,id=x -drive if=none,id=k,file=cle.img,format=raw -device usb-storage,bus=x.0,drive=k -boot d`)
- [x] Claviers et souris USB (protocole boot, répétition des touches), USB démarré automatiquement
- [x] Clés exFAT (lecture et écriture ; `tests/exfat/lancer.sh` : relecture croisée avec Linux)
- [x] Hubs USB 2 / 1.1 en cascade (test : `-device usb-hub,bus=x.0,port=1 -device usb-kbd,bus=x.0,port=1.1`)
- [x] Terminal : `disque`, `md`, `del`, `echo texte > fichier`

## Priorité : web moderne et jeux en ligne
| Tâche | Qui | Notes |
|---|---|---|
| Vérification des certificats (X.509, RSA, ECDSA P-256, autorités racines) | |
| Robustesse : bornes dans pe.c, mem.c, net.c, tls.c (correctifs prêts) | Nathan (+ son Claude) | voir ticket #1 |
| Test réel de Google, YouTube, Wikipédia | Nathan (+ son Claude) | voir ticket #2 | pour garantir l'identité des sites |
| TLS 1.2 (anciens serveurs) et compression gzip — **faits** | | gzip branché dans `http_get` (`gzip_inflate`) ; TLS 1.2 dans tls.c |
| Images dans le navigateur (PNG, JPEG, GIF) | LilBull04 (+ son Claude) | JPEG et PNG faits (png.c, inflate.c) ; restent GIF, WebP, SVG |
| ~~CSS de base (couleurs, marges, tailles)~~ | LilBull04 (+ son Claude) | fait : css.c (branche feat/navigateur-css) ; restent colonnes côte à côte (grid, float), images de fond, bordures |
| JavaScript : expressions régulières, Promise/async, Map/Set, getters/setters complets | LilBull04 (+ son Claude) | |
| DOM complet (createElement, appendChild, événements) + CSS de base | | nécessaire pour les sites modernes |
| Lecture vidéo YouTube : flux MP4 (H.264) + AAC, pilote son | | pour regarder les vidéos sans l'écran distant |
| Écran distant : compression (Tight/ZRLE) et son | | plus fluide pour la vidéo |
| Pilote réseau Intel e1000 (VirtualBox, beaucoup de PC) | Nathan (+ son Claude) | |
| Accélération graphique / OpenGL ou DirectX via notre couche Win32 | | prérequis pour les jeux |

## v0.3 — fondations
| Tâche | Qui | Notes |
|---|---|---|
| Pagination (mémoire virtuelle) | Nathan (+ son Claude) | fait : adresses identiques, page nulle interdite (pagination.c) ; restent les espaces séparés par programme |
| Multitâche (plusieurs programmes en même temps) | | ordonnanceur + changement de contexte |
| Anneau 3 pour les .exe + appels système | | un .exe qui plante ne doit plus faire planter l'OS |
| Pilote disque (ATA/AHCI) + système de fichiers FAT32 | LilBull04 (+ son Claude) | IDE + SATA (AHCI) + clés USB (xHCI) + FAT32 + installation faits (v0.11) ; clavier, souris, hubs USB et clés exFAT faits ; restent NVMe, hubs USB 3 (SuperSpeed), UEFI |
| Démarrage UEFI (PCs récents) | Nathan (+ son Claude) | CD/clé : fait (QEMU/OVMF) ; restent installation UEFI et vrai PC |

## v0.3 — vrais programmes Windows
| Tâche | Qui | Notes |
|---|---|---|
| user32 : `RegisterClass`, `CreateWindowEx`, boucle de messages | | permettra les vraies fenêtres Windows |
| gdi32 : dessin de base (`BeginPaint`, `TextOut`, `FillRect`…) | | branché sur gfx.c |
| msvcrt : `printf`, `malloc`, `fopen`… | | la plupart des .exe en ont besoin |
| Fichiers Win32 : `CreateFileA`, `ReadFile`… | | dépend du pilote disque |
| Chargement de DLL (`LoadLibrary`, `GetProcAddress`) | | |
| PE32+ (programmes 64 bits) | | nécessite le passage du noyau en 64 bits |

## Plus tard
- Réseau (carte e1000 de QEMU, TCP/IP)
- Son
- Fonds d'écran et thèmes, paramètres
- Navigateur web minimal
