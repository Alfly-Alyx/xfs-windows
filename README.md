# openXFS, étape 1 : le cœur XFS de Linux compilé pour Windows

`mkfs.xfs.exe` (formatage) et `xfs_repair.exe` (vérification et réparation) sont
compilés pour Windows x64 à partir de xfsprogs 6.6.0. Tout s'exécute en espace
utilisateur : aucun driver n'est installé.

## Limites

- Seuls des **fichiers image** sont acceptés. Tout disque, volume ou périphérique
  Windows est refusé (`win/src/win_posix.c`).
- Le rejeu du journal n'est pas inclus : il se trouve dans le noyau Linux, pas dans
  xfsprogs. `xfs_repair` refuse donc une image dont le journal n'est pas vide.
  L'option `-L` force la réparation en **effaçant** ce journal, donc les dernières
  opérations qu'il contient.
- `mkfs.xfs -p` n'accepte que des identifiants numériques d'utilisateur et de groupe.

## Utilisation

    fsutil file createnew essai.img 1073741824
    mkfs.xfs.exe essai.img
    xfs_repair.exe -n essai.img

`essai-windows.cmd` enchaîne la création et la vérification d'une image dans `%TEMP%`.

## Compilation

    make            # Linux, paquet gcc-mingw-w64-x86-64-posix
    make CROSS=     # Windows, MSYS2 MINGW64 (prévu, non essayé)

## Tests

`tests/run.sh`, en root sous Linux avec xfsprogs, wine et le module xfs. Les images
produites sont comparées à celles du mkfs Linux, relues par `xfs_repair` et montées
par le noyau Linux. Wine n'est pas Windows : ces tests ne remplacent pas un essai
sur Windows 10 ou 11.

## Contenu

- `third_party/xfsprogs` : xfsprogs 6.6.0. Le premier commit contient la version
  d'origine, `git log -p` montre donc toutes les modifications.
- `third_party/inih` : inih 55 (BSD 3 clauses).
- `win/` : couche d'adaptation Windows.

Licence : GPL-2.0 (voir `third_party/xfsprogs/LICENSES`).
