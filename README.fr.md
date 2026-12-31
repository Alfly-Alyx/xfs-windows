[English](README.md)

# XFS for Windows

Un driver qui permet à Windows 10 et 11 (x64) de lire et d'écrire des disques XFS, avec
les outils qui l'accompagnent. Il s'appelait openXFS avant la version 0.2.

**C'est une version d'essai.** Le driver a une signature d'essai : Windows ne le charge
qu'en mode test. L'essayer d'abord dans une machine virtuelle, avec des disques dont le
contenu peut être perdu.

| | |
|---|---|
| `xfsfsd.sys` | le driver : monte, lit et écrit les volumes XFS |
| `xfsfmt.dll` | ajoute XFS à [VolFormat](https://github.com/Alfly-Alyx/VolFormat), l'utilitaire de formatage |
| `xfsdefrag.exe` | TRIM et défragmentation |
| `uxfs.dll`, `xfs_check.exe` | vérification et réparation, pour `chkdsk` et la fenêtre de réparation |
| `xfsunlock.exe` | demande le mot de passe d'un volume LUKS, pour le driver ([LUKS](#luks)) |
| `xfsalert.exe` | à l'ouverture de session, fait proposer par Windows la réparation des disques XFS abîmés |
| `xfsbitlocker.exe`, `xfsmenu.dll` | activer BitLocker sur un volume XFS ; ne montrer nos entrées du clic droit que là où elles servent |
| `mkfs.xfs.exe`, `xfs_repair.exe`, `xfs_replay.exe` | les outils de Linux, pour des fichiers image seulement ; non installés |

Le driver utilise le code XFS de Linux 6.6 et de xfsprogs 6.6.0. Il n'utilise pas WinFsp.

## Le driver

- Les volumes XFS se montent tout seuls et reçoivent une lettre, sur les disques internes
  et externes, y compris quand la partition a été créée par Linux. Un disque interne garde sa lettre
  après un redémarrage, comme avec NTFS.
- Les modifications passent par le journal XFS, au format de Linux. Quand un disque est
  débranché sans être éjecté, le montage suivant, sous Windows ou sous Linux, rejoue le
  journal : le système de fichiers reste cohérent. Comme avec NTFS, ce qu'un programme
  n'avait pas encore enregistré est perdu.
- La règle de suppression du Gestionnaire de périphériques est suivie. Avec « Suppression rapide »,
  choix par défaut des disques USB, une grande écriture va aussitôt sur le disque et une petite en
  une seconde environ, comme avec FAT, et tout est écrit à la fermeture du fichier. Avec
  « Meilleures performances », XFS écrit plus tard, comme NTFS et FAT : c'est plus rapide, mais il
  faut éjecter le disque. Débranché sans cela, le système de fichiers reste cohérent, mais les
  derniers fichiers peuvent être perdus.
- Les liens symboliques, jonctions, liens physiques et raccourcis fonctionnent. Une
  jonction, ou un lien vers un autre lecteur, est gardée comme lien symbolique, avec un
  attribut étendu (`user.xfsfsd.reparse`) qui conserve sa forme exacte pour Windows.
- Les fichiers supprimés sont signalés aux SSD par TRIM, sauf si Windows est réglé pour ne
  pas le faire (`fsutil behavior set DisableDeleteNotify 1`).

### Limites

- Montés en lecture seule, ou refusés : quotas, section temps réel, journal externe et
  fonctions plus récentes que Linux 6.6. L'ancien format v4 est en lecture seule.
- Les fichiers et dossiers protégés sous Linux par `chattr +i` ou `+a` ne peuvent pas être
  modifiés sous Windows.
- Les droits d'accès ne sont pas traduits : tout utilisateur de Windows accède à tout le
  volume. Un nouveau fichier reçoit le propriétaire et les droits de son dossier.
- Pas d'attributs étendus, de flux nommés, de compression, de chiffrement ni de
  `fsutil hardlink list`.
- `xfsdefrag` ne déplace pas les fichiers qui partagent des blocs (`cp --reflink`).

## Installation

`XFS-for-Windows-setup.exe` installe tout, en anglais ou en français selon Windows.
VolFormat, l'outil de formatage, est un choix dans sa fenêtre ; sans lui, XFS n'y est pas ajouté, et le
`chkdsk` de Windows ne trouve pas le nôtre. `/S` installe sans fenêtre, `/S /VOLFORMAT=0` sans VolFormat. Il retire d'abord openXFS s'il est présent. Une version plus récente peut
être installée sur l'ancienne, qui reste active jusqu'au redémarrage de Windows. Après une
désinstallation, Windows doit redémarrer avant que XFS for Windows puisse être installé à nouveau :
l'installateur le dit et s'arrête (code de sortie 4). Le driver n'est installé que si Windows est
en mode test :

    bcdedit /set testsigning on       (administrateur, puis redémarrer ; Secure Boot désactivé)

Si VolFormat est demandé, et manque ou est plus ancien que la version 1.1, `get_volformat.exe` télécharge la
version 1.1 depuis GitHub, vérifie son empreinte SHA-256 et l'installe sans fenêtre. Si ce n'est
pas possible, le reste est quand même installé, sans l'entrée XFS s'il n'y a pas de VolFormat ;
relancer l'installation plus tard.

## Formatage

Dans VolFormat, choisir XFS.

- Volume de 300 Mio au minimum, étiquette de 12 octets au plus.
- Blocs proposés : 1024, 2048 et 4096 octets (4096 par défaut). Linux ne monte les
  blocs plus grands qu'à partir de la version 6.12.
- Le superbloc est écrit en dernier : un formatage interrompu laisse un volume non
  formaté, jamais un volume XFS incomplet.

## Optimisation (TRIM et défragmentation)

    xfsdefrag.exe X:        ce qui convient au disque : TRIM (SSD) ou défragmentation (disque dur)
    xfsdefrag.exe /C /O /S  tous les volumes XFS fixes, comme la tâche planifiée

L'installation crée la tâche `XFS for Windows\Optimisation`, avec les réglages de la tâche de
Windows pour NTFS : chaque semaine, quand le PC est inactif et sur secteur. Elle ne refait
le TRIM d'un SSD qu'une fois par mois au plus. Codes de retour : 0 réussi, 1 le volume n'est pas XFS, 2 arguments
incorrects, 3 accès refusé (droits d'administrateur nécessaires), 4 échec ou demande impossible
(`/L` sur un disque sans TRIM, par exemple), 5 interrompu,
6 disque déjà en cours d'optimisation
(avec `/S` : 0, la tâche repassera). Pendant une optimisation, le mutex
`Global\VolFormatOptimize-Disk<numéro du disque>` est pris, ou `Global\VolFormatOptimize-NoDisk`
si Windows ne donne pas de disque pour un volume chiffré. Avec `/C`, c'est le dernier code non nul.

L'installation déclare aussi `xfsdefrag.exe` à VolFormat (valeurs `Optimize...` de la clé
`Checkers\XFS`). La version de VolFormat qui suivra la 1.1 doit installer une commande `defrag` : avec
elle, `defrag X:` fonctionne aussi sur un disque XFS. VolFormat 1.1 ne l'a pas : utilisez
`xfsdefrag.exe`.

## Vérification et réparation

`uxfs.dll` exporte `ChkdskEx`, qui lance `xfs_repair` sur le volume dans un processus à
part. Elle vérifie d'abord que le volume est en XFS et n'écrit jamais sur un autre. Le chkdsk
de Windows voit un disque XFS comme RAW et charge `uraw.dll` ; celle de
VolFormat 1.1 trouve cette DLL grâce à la clé `Checkers\XFS` écrite par l'installation :
`chkdsk X:` et `chkdsk X: /f` fonctionnent. XFS for Windows n'installe, ne modifie et ne retire pas `uraw.dll`.

Quand le driver trouve un dégât, au montage ou en lisant, il le signale à Windows
(`FSCTL_IS_VOLUME_DIRTY`, l'événement `FSRTL_VOLUME_NEEDS_CHKDSK` et l'événement 55 du journal
Système), pour que Windows puisse proposer une réparation. Windows n'examine un disque qu'à son
arrivée : pour un dégât trouvé pendant l'usage, le driver lui dit que le média est parti puis revenu.
Le disque reste en place, mais un de ses dossiers ouvert dans l'Explorateur se ferme. À l'ouverture de
session, la tâche `XFS for Windows\Alert` fait de même pour les disques abîmés déjà présents. Rien n'est
réparé sans votre accord.
Un disque simplement débranché n'est pas abîmé : son journal est rejoué. Un disque où il ne reste
qu'un ancien en-tête XFS, sous un RAID ou LVM par exemple, n'est ni monté ni réparé.

L'installateur met aussi une copie de `uxfs.dll` dans `System32`, où la fenêtre de réparation de
Windows cherche l'outil d'un système de fichiers. Cette fenêtre montre seulement si la réparation
a réussi : les messages sont dans le journal Application de Windows (source `XFS for Windows`). Si le driver ne peut pas rejouer le journal du
disque, la réparation que vous demandez l'efface, avec un message à cet endroit : les dernières
modifications faites avant le débranchement peuvent être perdues.

## Volumes chiffrés

XFS fonctionne dans un volume qu'un autre programme a déverrouillé : VeraCrypt ou BitLocker. Le
montage, l'écriture, la réparation et la défragmentation sont les mêmes que sur un disque
ordinaire. Tant que le volume est verrouillé, rien n'y est monté, vérifié ni écrit.

- **VeraCrypt** : créer le volume sans système de fichiers, le déverrouiller, puis le formater
  avec VolFormat. TRIM ne marche que sur une partition ou un disque chiffré, si les options de
  VeraCrypt l'autorisent. Si VeraCrypt ne donne pas le type du disque, `xfsdefrag X: /D`
  défragmente, et la tâche planifiée ne fait rien.
- **BitLocker**, sur un volume déjà en XFS : clic droit sur le lecteur, puis « Activer BitLocker
  (XFS) » ([fonctionnement](#activer-bitlocker)). Les fichiers restent en place.
- **BitLocker**, sur un nouveau volume : le chiffrer d'abord en NTFS, le déverrouiller, puis le formater en XFS
  avec VolFormat. BitLocker garde ses clés à trois endroits du volume, où rien ne peut être
  écrit : ils sont réservés dans le fichier `.bitlocker-reserved`, qui ne peut être ni modifié ni
  supprimé. Un volume formaté là par un outil qui ne le fait pas, comme `mkfs.xfs` sous Linux, est
  en lecture seule : XFS pourrait perdre des fichiers à ces endroits. Copiez ses fichiers, puis
  formatez-le à nouveau.
  BitLocker peut aussi les déplacer dans ses propres fichiers, `FVE2.*` dans `System Volume
  Information` : seul Windows peut les modifier. Windows peut désactiver BitLocker : les fichiers
  restent, et le volume devient un volume XFS ordinaire.

### Activer BitLocker

Windows ne propose BitLocker que sur ses propres systèmes de fichiers, qu'il reconnaît au premier
secteur du disque. `xfsbitlocker.exe` demande au driver de remplacer ce secteur par un autre qui
ressemble à NTFS, ouvre la fenêtre BitLocker de Windows, puis fait remettre l'en-tête XFS dès que
BitLocker a commencé, ou quand vous fermez la fenêtre. Windows Famille n'a pas cette fenêtre : l'entrée
n'y est pas affichée.

L'en-tête XFS n'est jamais perdu : le secteur de remplacement en contient une copie, et chacun est écrit
d'un seul coup. Si le disque est débranché ou si le PC s'arrête à ce moment, le driver remet l'en-tête la
prochaine fois que XFS for Windows monte le disque. **D'ici là, Linux et un PC sans XFS for Windows ne
reconnaissent pas ce disque : ne le formatez pas, rebranchez-le à un PC qui a XFS for Windows.**

Avec une commande à la place de la fenêtre : `xfsbitlocker.exe X: manage-bde -on X: -pw`.

**Problèmes connus.** Observés dans une machine virtuelle avec Windows Server 2022, quand le courant est
coupé *pendant que BitLocker chiffre* :

- Windows peut rester bloqué sur son logo au démarrage suivant (3 fois sur 7). Après un redémarrage forcé
  du PC, Windows démarre, le disque est reconnu et aucun fichier n'a été abîmé.
- Une fois, activer à nouveau BitLocker juste après une telle coupure a échoué, et le volume ne pouvait
  plus être ouvert à la fin de l'essai. La cause n'est pas encore connue.

Gardez donc une sauvegarde, branchez un PC portable au secteur, et ne coupez pas le courant avant la fin
du chiffrement. Débrancher le disque à ce moment n'a pas provoqué ce problème dans nos essais.

### LUKS

XFS for Windows déverrouille lui-même les volumes LUKS et lit le XFS qu'ils contiennent. **Ils sont
en lecture seule** : rien n'est jamais écrit sur un volume LUKS.

Un programme est nécessaire : un driver n'a pas de fenêtre pour demander un mot de passe.
`xfsunlock.exe` est une pièce du driver, installée et retirée avec lui. Il n'a pas d'interface à lui
ni d'entrée dans le menu Démarrer : il montre seulement la fenêtre de mot de passe de Windows et de
courts messages. Il fait trois choses : calculer la clé du volume à partir du mot de passe, vérifier
qu'il contient du XFS et donner la clé au driver. Il demande les droits d'administrateur.

- **Déverrouiller** : clic droit sur le lecteur dans l'Explorateur, puis « Déverrouiller avec XFS ».
  Windows ne donne pas de lettre à une partition créée par Linux : clic droit sur « Ce PC », puis
  « Volumes LUKS (XFS) », qui les montre tous, avec ou sans lettre. La lettre donnée à ce moment
  dure jusqu'au débranchement ou au verrouillage. Sous Windows 11, ces entrées sont dans « Afficher
  plus d'options ».
- **Verrouiller** : « Verrouiller avec XFS », aux mêmes endroits. Débrancher le disque ou redémarrer
  le verrouille aussi.
- Un volume LUKS verrouillé n'est jamais monté ni modifié. S'il ne contient pas de XFS, le programme
  dit ce qu'il a vu, quand il le reconnaît, efface la clé et laisse le volume comme il était.
- `chkdsk X:` vérifie un volume déverrouillé. `chkdsk X: /f`, la défragmentation et TRIM sont refusés.
- Pris en charge : LUKS1 et LUKS2, sur une partition, avec AES-XTS ou AES-CBC (`plain`, `plain64`, `essiv:sha256`),
  et des mots de passe de 255 caractères au plus (PBKDF2, Argon2i ou Argon2id). Refusés, avec un
  message : Serpent, Twofish et les autres chiffrements, un en-tête séparé, dm-integrity, un
  rechiffrement pas terminé. Les fichiers de clé et les jetons ne sont pas pris en charge.
- **LVM dans LUKS**, comme le font les installateurs de Linux : le XFS est trouvé dans les volumes
  logiques. Si plusieurs en contiennent, le programme demande lequel ouvrir ; un seul est ouvert à la
  fois. Pris en charge : les volumes ordinaires (linéaires), en 128 morceaux au plus, sur un seul disque.
  Refusés, avec leur nom et la raison : volumes minces (thin), miroirs et RAID, bandes, caches, volumes
  sur plusieurs disques, et un volume dont la copie instantanée est en cours de fusion. LVM sans LUKS
  n'est pas pris en charge.

Le mot de passe et la clé ne sont jamais écrits dans un fichier ni dans un journal. La clé reste
seulement dans une mémoire que Windows n'écrit pas dans son fichier d'échange ; elle est effacée au
verrouillage, au retrait du disque et à l'arrêt de Windows. Deux limites :

- **Veille et hibernation** : l'hibernation écrit la mémoire du PC sur le disque. Avant chaque mise
  en veille, hibernation ou arrêt, le driver verrouille tous les volumes LUKS et efface leurs clés ;
  Windows ne lui dit pas si le PC va en veille ou en hibernation, il le fait donc dans les deux cas.
  Il faut ensuite les déverrouiller de nouveau, et un programme qui y lisait un fichier reçoit une
  erreur. Dans nos essais, la clé n'était plus en mémoire quand Windows a écrit son fichier
  d'hibernation ; le réveil n'a pas encore pu être essayé.
- Ce que les programmes lisent sur le volume est dans la mémoire de Windows, comme pour tout fichier :
  une partie peut se retrouver dans le fichier d'échange, le fichier d'hibernation ou un vidage après un
  écran bleu. Un vidage complet, ou du noyau, contient aussi la clé si un volume était déverrouillé.
  Pour l'éviter, chiffrez le disque de Windows ou choisissez l'image mémoire partielle.

## Liens

Les liens symboliques, les jonctions, les liens physiques et les raccourcis fonctionnent comme
sur NTFS. `mklink /J` et `mklink /H` n'acceptent qu'un volume nommé NTFS : le driver donne ce
nom à `cmd.exe`, et XFS à tous les autres programmes. `fsutil hardlink list` ne fonctionne pas.

## Outils pour fichiers image

    fsutil file createnew essai.img 1073741824
    mkfs.xfs.exe essai.img
    xfs_repair.exe -n essai.img

    xfs_replay.exe -n copie.img     (indique si le journal doit être rejoué)
    xfs_replay.exe copie.img

`essai-windows.cmd` crée et vérifie une image dans `%TEMP%`, puis rejoue le journal
de `journal-a-rejouer.img`, une image coupée en pleine écriture sous Linux.

- Seuls des **fichiers image** sont acceptés. Tout disque, volume ou périphérique
  Windows est refusé (`win/src/win_image.c`).
- `xfs_repair` refuse une image dont le journal n'est pas vide : lancer d'abord
  `xfs_replay`. L'option `-L` de `xfs_repair` **efface** le journal, donc les
  dernières opérations qu'il contient.
- `xfs_replay` travaille directement sur l'image : **en faire une copie avant**. S'il
  est interrompu pendant la dernière phase (opérations inachevées, fichiers
  supprimés), l'image peut rester incohérente. Un driver journalisera cette phase,
  comme Linux.
- `xfs_replay` refuse, avant d'écrire : le format v4, les quotas, la section temps
  réel, le journal externe et les attributs étendus journalisés.
- `mkfs.xfs -p` n'accepte que des identifiants numériques d'utilisateur et de groupe.

## Compilation

    make            # Linux : gcc-mingw-w64-x86-64-posix
    make driver     # clang, lld et llvm
    make setup      # programme d'installation : nsis, osslsigncode et openssl
    make CROSS=     # Windows, MSYS2 MINGW64 (prévu, non essayé)

## Tests

`tests/run.sh`, en root sous Linux avec xfsprogs, wine et le module xfs. Les images
produites sont comparées à celles du mkfs Linux, relues par `xfs_repair` et montées
par le noyau Linux.

`tests/journal.sh` provoque des arrêts brutaux sous Linux pendant une charge aléatoire
(`tests/journal_workload.py`), puis compare le rejeu de `xfs_replay` à celui du noyau :
noms, contenus, attributs, dates, taille occupée, espace libre et avis de `xfs_repair`.
Chaque cas est repris avec la dernière écriture du journal abîmée. `SEED=n` change la
charge.

`tests/volformat.sh` appelle `xfsfmt.dll` comme VolFormat, sur des volumes simulés par
des fichiers image : formatage, anciens contenus, refus, annulations et pannes.

`tests/fsd.sh` et `tests/fsd_write.sh` chargent le driver dans un programme ordinaire qui
tient le rôle du noyau Windows, et comparent ce qu'il lit et écrit à Linux, y compris après
des coupures simulées. `tests/vm/run.sh` l'installe et l'essaie dans une machine virtuelle
Windows Server 2022, sous Driver Verifier.

`tests/luks.sh` ouvre des en-têtes LUKS faits par cryptsetup, et `tests/lvm.sh` retrouve les volumes
logiques de disques faits par les outils LVM.

Ces tests ne remplacent pas un essai sur Windows 10 ou 11.

## Contenu

- `third_party/xfsprogs` : xfsprogs 6.6.0. Le premier commit contient la version
  d'origine, `git log -p` montre donc toutes les modifications.
- `third_party/inih` : inih 55 (BSD 3 clauses).
- `third_party/linux` : code de rejeu de Linux 6.6 ; même principe, les commits
  « Import » contiennent les fichiers d'origine.
- `core/` : accès à un volume XFS, utilisé par le driver ; `driver/` : la partie Windows.
- `replay/` : `xfs_replay` et la couche qui relie ce code à libxfs.
- `third_party/volformat` : interface de VolFormat (MIT), sans modification.
- `luks/` : en-têtes LUKS, clés et déchiffrement, description de LVM ; `win/luks` : `xfsunlock.exe`.
- `win/alert` : `xfsalert.exe` ; `win/bitlocker` : `xfsbitlocker.exe` ; `win/menu` : `xfsmenu.dll`.
- `win/volformat` : `xfsfmt.dll` ; `setup/` : programme d'installation.
- `win/` : couche d'adaptation Windows.

## Contribuer

Ce projet est open source. Vous pouvez le reprendre, le modifier et le partager. Si possible,
proposez vos changements ici, par une issue ou une pull request, pour que tout le monde en
profite.

## Licence et auteurs

XFS for Windows n'a pas d'auteur unique.

- **Le code XFS** vient de Linux (noyau et xfsprogs). Silicon Graphics, Inc. a créé XFS ;
  Red Hat, Inc., Oracle, Christoph Hellwig, Dave Chinner, Christoph Lameter, Barry Naujok,
  Momchil Velikov, Jie Liu, Deepa Dinamani, NetApp, Inc., Intel Corporation, Google LLC et
  d'autres y ont ensuite travaillé. Ils gardent leurs droits ; la mention de chaque fichier
  source fait foi.
- **`inih`**, une petite bibliothèque, est de Ben Hoyt (BSD 3 clauses).
- **Le code écrit pour ce projet**, surtout la partie Windows :
  Copyright (c) 2026 XFS for Windows contributors.

L'ensemble est sous GPL-2.0 (voir `LICENSE`).
