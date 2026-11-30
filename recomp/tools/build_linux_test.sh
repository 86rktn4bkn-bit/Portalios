#!/bin/bash
# Portalios : construction LOCALE sur Linux x86_64 d'un jeu préparé (surtout
# portal1win), pour tester sans Mac ni iPhone. Optimisation -O0 par défaut
# (OPT=1 pour plus rapide à l'exécution, plus lent à compiler). Le Steam est le
# stub iOS (runtime/ios/steam_stub.c), lié dans l'exécutable.
#   tools/build_linux_test.sh [build_dir] [program]
set -euo pipefail
cd "$(dirname "$0")/.."
BUILD=${1:-build/portal1win}
PROGRAM=${2:-launcher.dll}
OPT=${OPT:-0}
OBJ=$BUILD/obj-linux
mkdir -p "$OBJ"
FL=(-O$OPT -g0 -w -include runtime/linux/compat.h -Iruntime/linux -Iruntime -I/usr/include/SDL2 -I/usr/include/freetype2)
GEN=(-O$OPT -g0 -w -include runtime/linux/compat.h -Iruntime/linux -Iruntime -mllvm -capture-tracking-max-uses-to-explore=100000)
compile() {   # source objet flags...
  local src=$1 obj=$2; shift 2
  if [ ! -f "$obj" ] || [ "$src" -nt "$obj" ] || [ runtime/rt.h -nt "$obj" ]; then clang -c "$@" -o "$obj" "$src"; fi
}
export -f compile
jobs=$(nproc)
ls runtime/*.c | xargs -P "$jobs" -I{} bash -c 'compile {} '"$OBJ"'/rt_$(basename {} .c).o '"${FL[*]}"
compile src/main.c "$OBJ/main.o" "${FL[@]}" -DRT_GAME_PROGRAM="\"$PROGRAM\""
compile runtime/ios/steam_stub.c "$OBJ/steam_stub.o" "${FL[@]}" -DTARGET_OS_IPHONE=1
compile runtime/linux/null_d3d9.c "$OBJ/null_d3d9.o" "${FL[@]}"   # P2_NULL_D3D9=1
compile runtime/ios/steam_stub_generated.c "$OBJ/steam_stub_generated.o" "${FL[@]}" -DTARGET_OS_IPHONE=1
ls "$BUILD"/gen/src/*.c | xargs -P "$jobs" -I{} bash -c 'compile {} '"$OBJ"'/gen_$(basename {} .c).o '"${GEN[*]}"
clang -rdynamic -o "$BUILD/linux-native" "$OBJ"/*.o -lSDL2 -lfreetype -lfontconfig -lGL -lopenal -lm -lpthread -ldl
ls -la "$BUILD/linux-native"
