#!/bin/bash
# Do disco ao .xex, dentro do WSL ou do Linux. Chamado pelo mhtri360.bat:
#   build_all.sh <disco .wbfs/.iso/.rvz> <pasta de saida> [pasta do diagnostico]
# A pasta de saida fica so com o que o console usa. Com a do diagnostico, o jogo tambem roda 90 segundos no PC, e o log
# e as imagens vao para la. Rodando de novo, pula o que ja esta pronto. SKIP_XEX=1 para antes do Xbox 360.
set -euo pipefail

DISC="${1:?uso: build_all.sh <disco> <pasta de saida>}"
OUT="${2:?uso: build_all.sh <disco> <pasta de saida>}"
DIAG="${3:-}"
SRC="$(cd "$(dirname "$0")/.." && pwd)"
WORK="${MHTRI360_WORK:-$HOME/mhtri360-build}"
XSDK="$WORK/xsdk"
DISC_ID=RMHE08
DOL_SHA1=bf4850739478caaedfe675949eb7c28595a7fde9
DECOMP_REV=fcb952e46628f753614516f8fccb991c4067aa57
XSDK_REV=6fc921789543ca47eb869419dfef9fac35912999
NOD_URL=https://github.com/encounter/nod/releases/download/v1.4.4/nodtool-linux-x86_64
NOD_SHA256=cf20828d1a437ca14ed7acfd5545e1a0e62c082f5a77240a399aa4f172119fc4
JOBS=$(nproc)

step() { printf '\n\033[1;36m==== %s\033[0m\n' "$*"; }
die() { printf '\n\033[1;31mERRO: %s\033[0m\n' "$*" >&2; exit 1; }
checkout() { # <pasta> <url> <commit>
	[ "$(git -C "$1" rev-parse HEAD 2>/dev/null || true)" = "$3" ] && return
	mkdir -p "$1"
	[ -d "$1/.git" ] || git -C "$1" init -q
	git -C "$1" fetch -q --depth 1 "$2" "$3"
	git -C "$1" checkout -q --force FETCH_HEAD
}
[ -f "$DISC" ] || die "disco nao encontrado: $DISC"
mkdir -p "$WORK" "$OUT"

step "1/6 Pacotes do Linux (pode pedir a sua senha)"
PKGS="build-essential bison flex texinfo libgmp-dev libmpfr-dev libmpc-dev curl ca-certificates xz-utils patch python3 cmake ninja-build git"
[ -z "$DIAG" ] || PKGS="$PKGS libegl-dev libgl-dev libegl1 libgl1-mesa-dri"
MISSING=$(for p in $PKGS; do dpkg-query -W -f='${Status}' "$p" 2>/dev/null | grep -q "install ok installed" || echo "$p"; done)
if [ -n "$MISSING" ]; then
	sudo apt-get update
	# shellcheck disable=SC2086
	sudo apt-get install -y $MISSING
fi

step "2/6 Extraindo o disco"
# Do disco, o console so le sys (menos o main.dol, que vira o .xex), files e tmd.bin. O resto fica na pasta de trabalho
DISC_WORK="$WORK/disco"
mkdir -p "$DISC_WORK"
HERE="$(realpath "$OUT")"
if [ -f "$OUT/.disco_ok" ] && [ -f "$OUT/sys/main.dol" ]; then   # extraido ate a v25: aproveita
	mv -f "$OUT/sys/main.dol" "$DISC_WORK/"
	echo "$HERE" >"$DISC_WORK/pronto"
fi
if [ "$(cat "$DISC_WORK/pronto" 2>/dev/null || true)" != "$HERE" ] || [ ! -f "$DISC_WORK/main.dol" ] || [ ! -f "$OUT/sys/fst.bin" ] || [ ! -d "$OUT/files" ]; then
	rm -f "$DISC_WORK/pronto"
	NOD="$WORK/nodtool"
	if ! echo "$NOD_SHA256  $NOD" | sha256sum -c --status 2>/dev/null; then
		curl -fsSL -o "$NOD" "$NOD_URL"
		echo "$NOD_SHA256  $NOD" | sha256sum -c --status || die "o nodtool baixado nao confere"
	fi
	chmod +x "$NOD"
	rm -rf "$OUT/sys" "$OUT/files"
	"$NOD" extract -q "$DISC" "$OUT" || die "nao consegui abrir o disco"
	ID=$(head -c 6 "$OUT/sys/boot.bin")
	[ "$ID" = "$DISC_ID" ] || die "este disco e $ID; so a versao americana ($DISC_ID) e suportada"
	mv -f "$OUT/sys/main.dol" "$DISC_WORK/"
	echo "$HERE" >"$DISC_WORK/pronto"
fi
rm -f "$OUT"/{.disco_ok,ticket.bin,cert.bin,h3.bin}
# O que as versoes ate a v25 deixavam aqui
rm -rf "$OUT/capturas" "$OUT/nand_teste"
rm -f "$OUT/diagnostico.txt" "$OUT/mhtri360.xex"

step "3/6 Mapa de funcoes do decomp"
checkout "$WORK/decomp" https://github.com/InusualZ/mhtri-decomp "$DECOMP_REV"

step "4/6 Recompilando o jogo para C"
GEN="$WORK/gen"
STAMP=$(cat "$SRC"/recomp/*.py "$SRC"/config/*.txt | sha256sum | cut -c1-16)-$DECOMP_REV
if [ "$(cat "$GEN/.stamp" 2>/dev/null || true)" != "$STAMP" ]; then
	rm -rf "$GEN"
	python3 "$SRC/recomp/recomp.py" --dol "$DISC_WORK/main.dol" --sha1 "$DOL_SHA1" --out "$GEN" \
		--symbols "$WORK/decomp/config/$DISC_ID/symbols.txt" --replace "$SRC/config/replace.txt" \
		--hardware "$SRC/config/hardware.txt" --modules "$OUT/files"
	echo "$STAMP" >"$GEN/.stamp"
fi
cp "$GEN/image.bin" "$OUT/"
echo "Desenhos dos botoes:"
python3 "$SRC/tools/icones.py" "$SRC/botoes" "$SRC/botoes/xelu" "$WORK/icones/icones.h"

if [ -n "$DIAG" ]; then
	step "Diagnostico: 90 segundos do jogo no PC -> $DIAG"
	cmake -S "$SRC" -B "$WORK/pc" -G Ninja -DGEN="$GEN" -DICONS="$WORK/icones" >/dev/null
	cmake --build "$WORK/pc" -j "$JOBS"
	# O jogo roda em uma pasta so de atalhos, para o save do teste nao ir parar na do Xbox
	rm -rf "$WORK/pc_disco"
	mkdir -p "$WORK/pc_disco" "$DIAG/capturas"
	for f in sys files tmd.bin image.bin; do [ ! -e "$OUT/$f" ] || ln -s "$(realpath "$OUT/$f")" "$WORK/pc_disco/$f"; done
	rm -f "$DIAG"/capturas/{quadro_,folha_}*.{png,bmp} "$DIAG"/capturas/{som.wav,folhas.txt}
	{
		echo "== report.json"; cat "$GEN/report.json"
		echo; echo "== execucao no PC"
		# Desenha com o OpenGL do Mesa, aperta A sozinho a cada 4 segundos e salva o que aparece
		LIBGL_ALWAYS_SOFTWARE=1 MHTRI360_SHOTS="$DIAG/capturas" MHTRI360_PRESS=4 timeout 110 "$WORK/pc/mhtri360" "$WORK/pc_disco" 90 2>&1 | head -c 2000000 || true
	} >"$DIAG/diagnostico.txt"
	python3 "$SRC/tools/capturas.py" "$DIAG/capturas"
	tail -n 15 "$DIAG/diagnostico.txt"
fi
[ -z "${SKIP_XEX:-}" ] || { echo "SKIP_XEX: paro aqui"; exit 0; }

step "5/6 SDK do Xbox 360 (na primeira vez compila o GCC: 30 a 90 minutos)"
checkout "$XSDK" https://github.com/xenosworks/xsdk "$XSDK_REV"
# Uma toolchain por versao da receita do xsdk: ele recusa as antigas, e a do gow360 fica como esta
RECIPE=$(cat "$XSDK"/tools/toolchain/* | sha256sum | cut -c1-12)
XGCC="$WORK/xsdk-gcc-$RECIPE"
if [ ! -x "$XGCC/bin/powerpc-xsdk-elf-g++" ]; then
	TW="$WORK/xsdk-gcc-work-$RECIPE"
	rm -rf "$TW/build/gcc"   # uma etapa interrompida no meio nao recomeca limpa
	# Os fontes antes, com novas tentativas: o script do xsdk para na primeira queda de conexao (e confere os SHA-256)
	mkdir -p "$TW/src"
	grep -oE 'https://[^ ]+\.tar\.(xz|gz)' <(sed -e "$(sed -nE 's/^(BINUTILS|GCC|NEWLIB)=(.*)/s|\\$\1|\2|g/p' "$XSDK/tools/toolchain/build.sh")" "$XSDK/tools/toolchain/build.sh") |
		xargs -P 3 -I{} sh -c 'f="$1/${2##*/}"; [ -f "$f" ] || { curl -fsSL --retry 8 --retry-all-errors --retry-delay 5 -C - -o "$f.part" "$2" && mv "$f.part" "$f"; }' _ "$TW/src" {} ||
		die "nao consegui baixar os fontes da toolchain; rode de novo"
	MEMJ=$(awk '/MemAvailable/ {printf "%d", $2 / 1500000}' /proc/meminfo)   # ~1,5 GB por processo
	TJOBS=$JOBS
	if [ "$MEMJ" -ge 1 ] && [ "$MEMJ" -lt "$TJOBS" ]; then TJOBS=$MEMJ; fi
	(cd "$XSDK" && PREFIX="$XGCC" WORK="$TW" JOBS=$TJOBS bash tools/toolchain/build.sh) || {
		LOG=$(ls -t "$TW"/logs/*.log 2>/dev/null | head -n1 || true)
		[ -n "$LOG" ] && tail -n 40 "$LOG"
		die "a toolchain nao compilou"
	}
	rm -rf "$TW"
fi
make -C "$XSDK" -j "$JOBS" TOOLCHAIN="$XGCC/bin/powerpc-xsdk-elf-" build/libxsdk.a

step "6/6 Compilando o .xex"
cmake -S "$SRC" -B "$WORK/x360" -G Ninja -DGEN="$GEN" -DICONS="$WORK/icones" -DCMAKE_TOOLCHAIN_FILE="$XSDK/cmake/xsdk.cmake" -DXSDK_TOOLCHAIN="$XGCC" >/dev/null
cmake --build "$WORK/x360" -j "$JOBS" || {
	echo "Parou; tentando de novo o que faltou, um arquivo por vez"
	cmake --build "$WORK/x360" -j 1
}
cp "$WORK/x360/mhtri360.xex" "$OUT/default.xex"

printf '\n\033[1;32mPRONTO: %s\033[0m\n' "$OUT"
echo "Copie a pasta inteira para o HDD do Xbox 360 (RGH/JTAG) e abra o default.xex."
echo "Ela tem arquivos do seu jogo: nao distribua."
