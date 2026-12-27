# openXFS, étape 1 : le cœur XFS de Linux compilé pour Windows

`mkfs.xfs.exe` (formatage) et `xfs_repair.exe` (vérification et réparation) sont
compilés pour Windows x64 à partir de xfsprogs 6.6.0. `xfs_replay.exe` rejoue le
journal d'un volume coupé sans démontage, avec le code du noyau Linux 6.6. Tout s'exécute en espace
utilisateur : aucun driver n'est installé.

## Limites

- Seuls des **fichiers image** sont acceptés. Tout disque, volume ou périphérique
  Windows est refusé (`win/src/win_posix.c`).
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

## Utilisation

    fsutil file createnew essai.img 1073741824
    mkfs.xfs.exe essai.img
    xfs_repair.exe -n essai.img

    xfs_replay.exe -n copie.img     (indique si le journal doit être rejoué)
    xfs_replay.exe copie.img

`essai-windows.cmd` crée et vérifie une image dans `%TEMP%`, puis rejoue le journal
de `journal-a-rejouer.img`, une image coupée en pleine écriture sous Linux.

## Compilation

    make            # Linux, paquet gcc-mingw-w64-x86-64-posix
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

Wine n'est pas Windows : ces tests ne remplacent pas un essai
sur Windows 10 ou 11.

## Contenu

- `third_party/xfsprogs` : xfsprogs 6.6.0. Le premier commit contient la version
  d'origine, `git log -p` montre donc toutes les modifications.
- `third_party/inih` : inih 55 (BSD 3 clauses).
- `third_party/linux` : code de rejeu de Linux 6.6 ; même principe, les commits
  « Import » contiennent les fichiers d'origine.
- `replay/` : `xfs_replay` et la couche qui relie ce code à libxfs.
- `win/` : couche d'adaptation Windows.

Licence : GPL-2.0 (voir `third_party/xfsprogs/LICENSES`).
