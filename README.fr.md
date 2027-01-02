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
| `xfsfmt.dll` | ajoute XFS à [VolFormat](https://github.com/Alfly-Alyx/VolFormat-windows), l'utilitaire de formatage |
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
- Quand un disque refuse une écriture, Windows dit quel fichier est concerné. Le volume reste alors
  lisible, mais plus aucune modification n'est enregistrée jusqu'à ce que le disque soit rebranché, ou
  que Windows redémarre : un disque qui refuse une écriture peut aussi en avoir perdu d'autres. Un défaut
  à un seul endroit du disque ne concerne que le fichier qui s'y trouve.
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
- Sur un volume plein, une écriture est refusée tout de suite. Seul un programme qui projette un
  fichier en mémoire (certaines bases de données) ne peut pas être prévenu : s'il écrit dans un
  trou de ce fichier, ou dans des blocs partagés avec un autre fichier, Windows signale plus tard
  l'écriture perdue. L'autre fichier n'est pas modifié.
- Quand Windows n'a plus de mémoire, une opération est refusée avant d'avoir rien changé, et peut être
  recommencée. Pour finir ce qui est commencé, le driver garde toujours 4 Mio de mémoire.
- `mountvol /R` n'oublie pas la lettre d'un disque débranché dont la partition a été créée par Linux,
  jusqu'au redémarrage de Windows.
- Si vous retirez sa lettre à un volume dont la partition a été créée par Linux, Windows peut lui en redonner
  une au branchement suivant du disque.

## Installation

Il n'y a pas d'installateur : les fichiers se copient à la main, depuis le dossier `XFS for Windows` (fait par
`make files`, voir [Compilation](#compilation)).

1. Si openXFS ou un ancien XFS for Windows est présent, le retirer d'abord, puis redémarrer Windows : dans
   les applications installées de Windows s'il y figure, sinon comme décrit [plus bas](#désinstallation).
2. Mettre Windows en mode test, car le driver a une signature d'essai. Secure Boot doit être désactivé. Dans
   une invite de commandes (`cmd`) ouverte en administrateur, puis redémarrer :

       bcdedit /set testsigning on

3. Dans une invite de commandes ouverte en administrateur, aller dans le dossier avec `cd /d`, puis taper :

    xcopy /i . "C:\Program Files\XFS for Windows"
    copy xfsfsd.sys C:\Windows\System32\drivers
    copy uxfs.dll C:\Windows\System32
    reg import xfs-windows.reg
    schtasks /create /tn "XFS for Windows\Optimisation" /xml optimisation.xml
    schtasks /create /tn "XFS for Windows\Alert" /xml alert.xml
    sc create xfsfsd type= filesys start= system group= "File System" binPath= System32\drivers\xfsfsd.sys DisplayName= "XFS for Windows"
    "C:\Program Files\XFS for Windows\xfsunlock.exe" /menu
    sc start xfsfsd

4. Pour formater en XFS et utiliser `chkdsk` sur des disques XFS, installer
   [VolFormat](https://github.com/Alfly-Alyx/VolFormat-windows/releases) 1.1 ou plus récent, puis y ajouter XFS :

    reg import "C:\Program Files\XFS for Windows\volformat.reg"

Ce que font ces étapes : les fichiers des outils, le driver, l'outil de la fenêtre de réparation, les réglages
(événements et entrées du clic droit), les deux tâches planifiées, le driver comme service, l'entrée de
« Ce PC », et le démarrage du driver, sans redémarrer Windows.

- Si `copy` dit que `uxfs.dll` est déjà dans `System32`, un autre programme l'y a mis : répondre non. La
  fenêtre de réparation de Windows utilise alors celui-là.
- Si `sc start` échoue avec l'erreur 577, Windows n'est pas en mode test. Si `sc create` échoue avec
  l'erreur 1072, une ancienne version n'est pas complètement retirée : redémarrer Windows.
- Si Windows n'est pas sur `C:`, changer cette lettre dans les commandes et dans les fichiers `.reg`.
- Pour installer une version plus récente, désinstaller l'ancienne, redémarrer, puis installer la nouvelle.

### Désinstallation

Dans une invite de commandes ouverte en administrateur :

    reg import "C:\Program Files\XFS for Windows\remove.reg"
    schtasks /delete /f /tn "XFS for Windows\Optimisation"
    schtasks /delete /f /tn "XFS for Windows\Alert"
    sc delete xfsfsd

Windows ne peut pas décharger le driver d'un système de fichiers pendant qu'il fonctionne : le redémarrer, puis taper
ceci, sans la deuxième ligne si le `uxfs.dll` de `System32` vient d'un autre programme :

    del C:\Windows\System32\drivers\xfsfsd.sys
    del C:\Windows\System32\uxfs.dll
    rmdir /s /q "C:\Program Files\XFS for Windows"

VolFormat reste ; il se retire dans les applications installées de Windows. `bcdedit /set testsigning off`, puis un
redémarrage, met fin au mode test.

## Formatage

Dans VolFormat, choisir XFS.

- Volume de 300 Mio au minimum, étiquette de 12 octets au plus.
- Blocs proposés : 1024, 2048 et 4096 octets (4096 par défaut). Linux ne monte les
  blocs plus grands qu'à partir de la version 6.12.
- Le superbloc est écrit en dernier : un formatage interrompu laisse un volume non
  formaté, jamais un volume XFS incomplet.

## Changer la taille d'un volume

Les volumes XFS s'agrandissent et se réduisent avec les outils de Windows, pendant qu'ils sont utilisés : Gestion des
disques (Étendre le volume, Réduire le volume) et `diskpart` (`extend`, `shrink`). Pour réduire, le driver déplace
d'abord les fichiers qui se trouvent dans la partie à retirer, puis change la taille en une seule écriture. Après une
coupure de courant, le volume a l'ancienne taille ou la nouvelle, et l'opération peut être refaite.

Limites :

- Un volume ne s'agrandit que dans l'espace libre qui le suit sur le disque.
- La plus petite taille garde les fichiers, le journal, et au moins deux des groupes qui composent un volume XFS. Windows la
  propose. Si des fichiers s'ajoutent pendant ce temps et que la place manque, la demande est refusée et la taille ne
  change pas.
- Réduire change le numéro d'inode des fichiers qu'il faut déplacer. Un programme qui reconnaît les fichiers à ce numéro,
  par exemple certains programmes de sauvegarde, peut les prendre pour de nouveaux fichiers.
- BitLocker : la taille change pendant que le volume est déverrouillé, et la protection reste active. Pour agrandir, XFS
  attend d'abord que BitLocker ait déclaré chiffrée la place ajoutée, une seconde en général. Si ce n'est pas fait après
  deux minutes, XFS garde sa taille dans la partition agrandie et rien n'est perdu. Pendant cette attente, réduire le
  volume est refusé (« The requested resource is in use ») : recommencer ensuite. Après une coupure de courant,
  déverrouiller le volume : s'il a encore son ancienne taille, `extend filesystem` dans `diskpart` termine l'opération.
- PowerShell : `Resize-Partition` répond « Not Supported » et ne change rien. Utiliser la Gestion des disques ou `diskpart`.
- Les volumes LUKS sont en lecture seule : leur taille ne change pas.
- Après une coupure de courant pendant l'opération, laisser Windows monter le disque avant de le vérifier sous Linux : le
  driver met alors à jour les copies de secours du superbloc. Linux monte le disque sans elles, mais `xfs_repair` les signale.
- Les services de disques de Windows ne changent la taille que des systèmes de fichiers qu'ils connaissent. Le driver dit à
  ces services, et à VeraCrypt Expander, que le volume est en NTFS : la Gestion des disques affiche ce nom. Les autres
  programmes voient XFS, sauf ceux qui [optimisent les disques](#optimisation-trim-et-défragmentation).

## Optimisation (TRIM et défragmentation)

    xfsdefrag.exe X:        ce qui convient au disque : TRIM (SSD) ou défragmentation (disque dur)
    xfsdefrag.exe /C /O /S  tous les volumes XFS fixes, comme la tâche planifiée

La tâche `XFS for Windows\Optimisation` a les réglages de la tâche de
Windows pour NTFS : chaque semaine, quand le PC est inactif et sur secteur. Elle ne refait
le TRIM d'un SSD qu'une fois par mois au plus. Codes de retour : 0 réussi, 1 le volume n'est pas XFS, 2 arguments
incorrects, 3 accès refusé (droits d'administrateur nécessaires), 4 échec ou demande impossible
(`/L` sur un disque sans TRIM, par exemple), 5 interrompu,
6 disque déjà en cours d'optimisation
(avec `/S` : 0, la tâche repassera). Pendant une optimisation, le mutex
`Global\VolFormatOptimize-Disk<numéro du disque>` est pris, ou `Global\VolFormatOptimize-NoDisk`
si Windows ne donne pas de disque pour un volume chiffré. Avec `/C`, c'est le dernier code non nul.

La fenêtre **Optimiser les lecteurs** de Windows, sa tâche hebdomadaire et sa commande `defrag` fonctionnent
aussi sur un volume XFS. Rien de Windows n'est remplacé : à ces programmes seulement, le driver dit que le
volume est en FAT32 sur un disque dur, que Windows défragmente alors, et en NTFS sur un SSD, dont le driver
envoie la place libre au disque (TRIM) quand Windows le demande. Deux limites : sur un SSD, le rapport de
`defrag` indique « 0 octet », car Windows ne compte que ce qu'il fait lui-même ; et un volume en lecture
seule ou abîmé n'est pas optimisé.

`volformat.reg` déclare aussi `xfsdefrag.exe` à VolFormat (valeurs `Optimize...` de la clé
`Checkers\XFS`). La version de VolFormat qui suivra la 1.1 doit installer une commande `defrag` : avec
elle, `defrag X:` lance `xfsdefrag.exe`. VolFormat 1.1 ne l'a pas.

## Vérification et réparation

`uxfs.dll` exporte `ChkdskEx`, qui lance `xfs_repair` sur le volume dans un processus à
part. Elle vérifie d'abord que le volume est en XFS et n'écrit jamais sur un autre. Le chkdsk
de Windows voit un disque XFS comme RAW et charge `uraw.dll` ; celle de
VolFormat 1.1 trouve cette DLL grâce à la clé `Checkers\XFS` de `volformat.reg` :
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

La copie de `uxfs.dll` dans `System32` est pour la fenêtre de réparation de Windows, qui
y cherche l'outil d'un système de fichiers. Cette fenêtre montre seulement si la réparation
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
  Démonter le volume dans VeraCrypt avant de changer de carte mémoire : VeraCrypt ne signale le
  changement à aucun système de fichiers, pas même à NTFS.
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

**Problème connu.** Après une coupure de courant *pendant que BitLocker chiffre*, activer à nouveau
BitLocker peut échouer, et le volume ne s'ouvre alors plus avant un redémarrage de Windows. Ensuite, il a
été relu et aucun fichier n'était abîmé. Observé 2 fois sur 8 dans un essai sur une machine virtuelle avec
Windows Server 2022, et plus dans les 15 essais suivants : la cause n'est pas connue. Le blocage de Windows
au démarrage après une telle coupure, dans les premières versions, est corrigé.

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
    make files      # dossier à copier dans Windows : osslsigncode et openssl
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
des coupures simulées. `tests/vm/run.sh` l'installe avec les commandes de ce fichier et l'essaie dans une machine virtuelle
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
- `win/volformat` : `xfsfmt.dll` ; `win/registry` et `win/tasks` : entrées du registre et tâches planifiées.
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
