# Remplit $T/mnt ; commun a core.sh et fsd.sh
fill()	# remplit mnt avec toutes les formes de dossiers et de fichiers
{
	cd "$T/mnt" || exit 1
	local n i
	for n in 0 3 40 400 6000 $1; do
		mkdir "dossier$n"
		python3 -I - "dossier$n" "$n" <<-'P'
		import os, sys
		d, n = sys.argv[1], int(sys.argv[2])
		for i in range(n):
		    open(f"{d}/{'nom-assez-long-' * (i % 9)}{i}", "w").close()
		for i in range(0, n, 3):
		    os.unlink(f"{d}/{'nom-assez-long-' * (i % 9)}{i}")
		P
	done
	mkdir -p "é à/日本/..x"; echo bonjour >"é à/日本/Ünï.txt"; ln "é à/日本/Ünï.txt" lien-dur
	touch "$(printf 'n%.0s' {1..255})" 'CON' 'a:b*c?' 'point.' 'A' 'a'
	ln -s court lien; ln -s "$(printf 'x/%.0s' {1..500})" lien-long
	mkfifo tube; mknod nul c 1 3; mknod bloc b 8 1
	head -c 5000000 /dev/urandom >donnees; cp --reflink=always donnees reflink 2>/dev/null
	printf x | dd of=reflink bs=1 seek=1000000 conv=notrunc status=none
	truncate -s 300M creux; printf fin | dd of=creux bs=1 seek=299999997 conv=notrunc status=none
	fallocate -l 3M reserve; printf abc | dd of=reserve bs=1 seek=1000000 conv=notrunc status=none
	: >vide; printf 1 >un; printf 2 >apres-la-fin; fallocate -n -l 1M apres-la-fin
	python3 -I - <<-'P'
	import os
	f = open("fragments", "wb")
	for i in range(3000):
	    f.seek(i * 16384); f.write(bytes([i % 251]) * 4096)
	P
	for i in {1..40}; do setfattr -n "user.a$i" -v "$(printf 'v%.0s' {1..200})" donnees 2>/dev/null; done
	touch -d '1901-12-14' vieux; touch -d '2100-01-01 12:34:56.789' futur
	chown 1234:5678 un; chmod 4711 un
	cd "$T" || exit 1
}
