# BTOS

Un système d'exploitation écrit **entièrement de zéro** : ni Linux, ni Windows en dessous.
Interface « verre » (fenêtres translucides et dépolies, dock flottant), et capacité à lancer
de **vrais programmes Windows (.exe)**.

![Terminal lançant un .exe Windows](docs/captures/terminal-exe.png)

## Ce qui marche déjà (v0.8 « BTIA »)

- **Noyau x86 32 bits** démarré par GRUB (Multiboot) : GDT, interruptions, minuterie, horloge.
- **Pilotes** : clavier AZERTY (accents, touches mortes ^ et ¨) et QWERTY, souris PS/2, écran graphique 1024×768.
- **Moteur graphique maison** : anti-crénelage, coins arrondis, ombres, flou, texte lissé.
- **Bureau « verre »** : fenêtres déplaçables, redimensionnables, agrandir/réduire/fermer, dock, menu Démarrer (bouton prisme ou touche Windows), icônes du bureau, horloge.
- **Réseau maison** : pilote de carte Realtek RTL8139, pile TCP/IP écrite de zéro (Ethernet, ARP, IPv4, ICMP, UDP, DHCP, DNS, TCP, HTTP/1.1). Commandes `reseau` et `ping` (latence à la milliseconde, utile pour les jeux en ligne).
- **HTTPS (TLS 1.3) écrit de zéro** : SHA-256, HMAC/HKDF, échange de clés X25519, AES-128-GCM et ChaCha20-Poly1305. Le certificat du site est vérifié (RSA et ECDSA, autorités racines) : cadenas vert, connexion refusée sinon.
- **Moteur JavaScript écrit de zéro** : variables, fonctions et fermetures, objets, tableaux, classes et héritage, déstructuration, gabarits, exceptions, JSON, Math… Il donne les mêmes résultats que Node.js sur nos tests (`tests/js/`). Console dans le Terminal (`js`) et scripts des pages web (`document.write`, `getElementById`, `alert`).
- **BTIA, l'IA de BTOS** : fenêtre de discussion (réponses en direct, historique, choix du modèle) et commande `ia` dans le Terminal. L'IA tourne sur le PC avec Ollama ; rien ne part sur Internet. BTIA **agit sur tout BTOS** grâce à 13 outils : lire/écrire/supprimer des fichiers, lancer des commandes du Terminal, exécuter du JavaScript, ouvrir des applications, fichiers et pages web, lister/fermer des fenêtres, changer le fond d'écran, le clavier ou le fuseau, infos système, notifications, éteindre/redémarrer. Supprimer, éteindre et redémarrer demandent ta confirmation.
- **Écran distant (vrai YouTube)** : client VNC écrit de zéro. BTOS affiche en direct l'écran d'un vrai Chrome lancé sur le PC hôte et lui envoie souris, molette et clavier. C'est Chrome (sur le PC) qui affiche YouTube : BTOS montre son écran. Voir « Le vrai YouTube » plus bas.
- **YouTube version BTOS** : le moteur JavaScript de BTOS exécute les données que YouTube place dans ses pages (`ytInitialData`), puis le script `/Systeme/youtube.js` construit la page : recherche (tapez `yt` suivi de mots-clés), miniatures, titres, chaînes, vues, page vidéo avec description et suggestions. La lecture des vidéos demandera un décodeur vidéo.
- **Images JPEG** décodées par BTOS et affichées dans les pages (coins arrondis, cliquables).
- **BTNav**, le navigateur de BTOS : écrit de zéro, thème verre, barre d'adresse (adresse ou recherche), liens, historique, molette, titres, listes, texte préformaté, accents.
- **Fluidité** : le curseur est dessiné directement à l'écran, un mouvement de souris ne recompose plus tout le bureau.
- **Matériel des PC récents** : démarrage BIOS et UEFI 64 bits, extinction et redémarrage ACPI, réseau Realtek RTL8139 et Intel PRO/1000, son AC97 et Intel HD Audio, disques IDE et SATA, clavier, souris et clés USB.
- **Réglages rapides** (en haut à droite) : volume, luminosité, mode nuit, style, clavier, mode avion, verrouillage, arrêt.
- **Applications** : Terminal, Fichiers, Navigateur, Bloc-notes, À propos.
- **Programmes Windows (.exe)** : chargeur PE32 + 21 fonctions Win32 réécrites (console, mémoire, temps, `MessageBoxA`). Deux .exe de démonstration, compilés avec le compilateur Windows standard (MinGW).

| JavaScript | Images | Navigateur (HTTPS) | Ping | Fichiers et Bloc-notes | .exe graphique |
|---|---|---|---|---|---|
| ![](docs/captures/javascript.png) | ![](docs/captures/images.png) | ![](docs/captures/navigateur-https.png) | ![](docs/captures/ping.png) | ![](docs/captures/fichiers-bloc-notes.png) | ![](docs/captures/boite-exe.png) |

## Limites actuelles (à lire)

- **Certificats** : pas de liste de révocation. Le code de sécurité n'a pas été relu par une personne : ne saisissez pas de mot de passe.
- **Vrai PC** : tout est vérifié dans QEMU seulement. Secure Boot à désactiver, pas de Wi-Fi ni de NVMe, installation en BIOS seulement.
- **Sites en TLS 1.2** : pris en charge (ECDHE avec X25519 ou P-256, AES-128-GCM ou ChaCha20). Pas les serveurs qui n'acceptent que AES-256 ou une autre courbe.
- **JavaScript partiel** : pas encore d'expressions régulières, de Promise/async réels, ni de DOM complet ; pas de CSS ni de vidéo. Les très gros sites (YouTube, réseaux sociaux) ne s'affichent donc pas encore.
- **Jeux en ligne** : les jeux Windows ont besoin de DirectX/OpenGL, de pilotes de carte graphique et de
  centaines de fonctions Win32 qui n'existent pas encore. Le réseau et la mesure de latence sont la première brique.
- Cartes réseau prises en charge : Realtek RTL8139 et Intel PRO/1000 (QEMU, VirtualBox). Les cartes récentes viendront ensuite.

## BTIA, l'IA locale

```bash
sh tools/ia-locale.sh            # installe Ollama si besoin, télécharge le modèle llama3.2:3b et le démarre
sh tools/ia-locale.sh qwen2.5:7b # (variante : modèle plus fort, bon avec les outils)
make run
```

Dans BTOS : double-clic sur **BTIA** (ou `ia ta question` dans le Terminal). Clique sur « Modèle » pour changer de
modèle installé. Pour que BTIA puisse agir sur BTOS, le modèle doit savoir utiliser des outils : `qwen2.5:7b`,
`llama3.2:3b` ou `mistral` conviennent. L'IA tourne sur le processeur/la carte graphique du PC, pas dans BTOS.
Limite : BTIA modifie les fichiers, réglages et programmes JavaScript de BTOS, mais pas le code compilé du noyau
pendant qu'il tourne (il faudrait un compilateur dans BTOS).

## YouTube dans le navigateur de BTOS (v0.9)

Le navigateur affiche YouTube dans une vue dessinée par BTOS : recherche, catégories, grille de miniatures, page vidéo
avec lecteur, description et suggestions. Les vidéos se lisent dans BTOS (le son viendra avec le pilote AC97).
C'est **yt-dlp sur le PC** qui parle à YouTube, via une petite passerelle locale ; BTOS lit le résultat lui-même.

Installation sur le PC, **une seule fois** :

```bash
sh tools/installer-pc.sh
```

Elle installe yt-dlp, fait démarrer la passerelle toute seule à chaque ouverture de session (127.0.0.1 seulement)
et ajoute une icône **BTOS** sur le Bureau et dans le menu des applications (`--retirer` pour tout enlever).
Ensuite : double-clic sur **BTOS**, puis sur **YouTube** (bureau ou dock de BTOS), et on tape sa recherche
directement dans la barre YouTube.

| Accueil | Page vidéo |
|---|---|
| ![](docs/captures/youtube-accueil.png) | ![](docs/captures/youtube-video-page.png) |

## Le vrai YouTube dans BTOS (Écran distant)

BTOS ne sait pas encore afficher lui-même des sites aussi complexes que YouTube. En attendant, l'application
**Écran distant** affiche un vrai Chrome qui tourne sur ton PC :

```bash
sudo apt install xvfb x11vnc chromium      # une seule fois (ou google-chrome)
./tools/chrome-distant.sh                  # lance Chrome sur YouTube, en arrière-plan
make run                                   # dans un autre terminal : démarre BTOS
```

Dans BTOS, double-clique sur **Chrome distant**. Le partage n'écoute que sur ce PC (127.0.0.1) : QEMU y accède par
l'adresse 10.0.2.2, les autres machines du réseau ne peuvent pas s'y connecter.

## Construire et lancer

Sous Linux, WSL (Windows) ou macOS avec les outils suivants :

```bash
# Debian / Ubuntu / WSL
sudo apt install build-essential nasm grub-pc-bin grub-common xorriso mtools qemu-system-x86 gcc-mingw-w64-i686
# pour que l'ISO démarre aussi en UEFI :
sudo apt install grub-efi-amd64-bin

make        # produit build/btos.iso
make run    # lance l'ISO dans QEMU (1 Go de mémoire, réseau)
```

L'ISO peut aussi être démarrée dans VirtualBox / VMware (type « Other 32-bit », 256 Mo de RAM)
ou gravée sur une clé USB pour un vrai PC (BIOS, ou UEFI 64 bits avec `grub-efi-amd64-bin`).
Dans VirtualBox, choisissez la carte « Intel PRO/1000 MT Desktop » (pas encore essayé).

## Organisation

```
kernel/       le noyau (C + assembleur)
  boot.asm    point d'entrée, interruptions
  cpu.c       GDT, IDT, PIC
  drivers.c   minuterie, clavier, souris, horloge
  mem.c       allocateur mémoire
  gfx.c       moteur graphique
  wm.c        gestionnaire de fenêtres « verre »
  apps.c      Terminal, Fichiers, Bloc-notes, À propos
  vfs.c       système de fichiers en mémoire
  pe.c        chargeur .exe + API Win32
  net.c       pilote réseau + pile TCP/IP + HTTP
  crypto.c    SHA-256, HKDF, X25519, AES-GCM, ChaCha20-Poly1305
  tls.c       client TLS 1.3 (HTTPS)
  browser.c   navigateur web
  js.c        moteur JavaScript (analyseur + interpréteur)
  jsrun.c     exécution de JavaScript sur sa propre pile
  jpeg.c      décodeur d'images JPEG
  vnc.c       écran distant (protocole VNC/RFB)
  ai.c        assistant IA (client Ollama, fenêtre de discussion)
programmes/   sources des .exe de démonstration
rootfs/       fichiers copiés dans le disque virtuel (C:\)
tools/        outils de construction (génération des polices)
docs/         feuille de route, captures
```

Voir [docs/FEUILLE-DE-ROUTE.md](docs/FEUILLE-DE-ROUTE.md) pour la suite, et [CLAUDE.md](CLAUDE.md) pour les règles du projet.

## Polices

Les polices sont converties en bitmaps par `tools/genfont.py` à partir de polices libres :
Inter (SIL Open Font License) et DejaVu Sans Mono (licence Bitstream Vera / domaine public).
