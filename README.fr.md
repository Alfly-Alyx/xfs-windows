[English](README.md)

# openXFS : XFS pour Windows

`mkfs.xfs.exe` (formatage) et `xfs_repair.exe` (vérification et réparation) sont
compilés pour Windows x64 à partir de xfsprogs 6.6.0. `xfs_replay.exe` rejoue le
journal d'un volume coupé sans démontage, avec le code du noyau Linux 6.6. Tout s'exécute en espace
utilisateur : aucun driver n'est installé. Le driver noyau est en développement sur la
branche `driver`. Il n'a jamais été chargé dans un vrai Windows : ne pas l'installer.

## Limites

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

- `xfsfmt.dll` est la seule partie qui écrit sur un vrai volume : celui que
  VolFormat lui désigne, après confirmation. Elle n'ouvre rien d'autre.

## Formatage de disques avec VolFormat

[VolFormat](https://github.com/Alfly-Alyx/VolFormat) est l'utilitaire de formatage.
`openXFS-setup.exe` y ajoute XFS (`xfsfmt.dll` et une clé de registre). Si VolFormat
manque, `get_volformat.exe` télécharge la version 1.0 depuis GitHub, vérifie son
empreinte SHA-256 et l'installe sans fenêtre. L'entrée XFS n'est ajoutée qu'une
fois VolFormat présent : s'il ne peut pas être installé (sans connexion par exemple),
openXFS s'installe quand même, sans entrée XFS ; il suffit de relancer l'installation
plus tard. `/S` installe openXFS sans fenêtre.

- Volume de 300 Mio au minimum, étiquette de 12 octets au plus.
- Blocs proposés : 1024, 2048 et 4096 octets (4096 par défaut). Linux ne monte les
  blocs plus grands qu'à partir de la version 6.12.
- Le superbloc est écrit en dernier : un formatage interrompu laisse un volume non
  formaté, jamais un volume XFS incomplet.

## Utilisation

    fsutil file createnew essai.img 1073741824
    mkfs.xfs.exe essai.img
    xfs_repair.exe -n essai.img

    xfs_replay.exe -n copie.img     (indique si le journal doit être rejoué)
    xfs_replay.exe copie.img

`essai-windows.cmd` crée et vérifie une image dans `%TEMP%`, puis rejoue le journal
de `journal-a-rejouer.img`, une image coupée en pleine écriture sous Linux.

## Optimisation (TRIM et défragmentation)

    xfsdefrag.exe X:        ce qui convient au disque : TRIM (SSD) ou défragmentation (disque dur)
    xfsdefrag.exe /C /O /S  tous les volumes XFS fixes, comme la tâche planifiée

L'installation crée la tâche `openXFS\Optimisation`, avec les réglages de la tâche de
Windows pour NTFS. Codes de retour : 0 réussi, 1 le volume n'est pas XFS, 2 arguments
incorrects, 3 accès refusé (droits d'administrateur nécessaires), 4 échec, 5 interrompu,
6 disque déjà en cours d'optimisation
(avec `/S` : 0, la tâche repassera). Pendant une optimisation, le mutex
`Global\VolFormatOptimize-Disk<numéro du disque>` est pris. Avec `/C`, c'est le dernier code non nul.

## Compilation

    make            # Linux, paquet gcc-mingw-w64-x86-64-posix
    make setup      # programme d'installation, paquet nsis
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

Wine n'est pas Windows : ces tests ne remplacent pas un essai
sur Windows 10 ou 11.

## Contenu

- `third_party/xfsprogs` : xfsprogs 6.6.0. Le premier commit contient la version
  d'origine, `git log -p` montre donc toutes les modifications.
- `third_party/inih` : inih 55 (BSD 3 clauses).
- `third_party/linux` : code de rejeu de Linux 6.6 ; même principe, les commits
  « Import » contiennent les fichiers d'origine.
- `replay/` : `xfs_replay` et la couche qui relie ce code à libxfs.
- `third_party/volformat` : interface de VolFormat (MIT), sans modification.
- `win/volformat` : `xfsfmt.dll` ; `setup/` : programme d'installation.
- `win/` : couche d'adaptation Windows.

Licence : GPL-2.0 (voir `LICENSE`).
