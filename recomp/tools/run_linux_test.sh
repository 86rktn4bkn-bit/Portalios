#!/bin/bash
# Portalios : lance le jeu Windows (portal1win) construit par build_linux_test.sh,
# sans fenêtre ni son (SDL factice), avec le stub Steam lié dans l'exécutable.
#   tools/run_linux_test.sh <dossier du jeu Windows> [arguments du jeu...]
set -uo pipefail
cd "$(dirname "$0")/.."
GAME=${1:?dossier du jeu}; shift
BIN=$PWD/build/portal1win/linux-native${BIN_SUFFIX:-}
USER_DIR=${USER_DIR:-$PWD/build/portal1win/user}
mkdir -p "$USER_DIR"
export SDL_VIDEODRIVER=${SDL_VIDEODRIVER:-dummy} SDL_AUDIODRIVER=${SDL_AUDIODRIVER:-dummy}
export P2_STEAM_API_DYLIB=$BIN SteamAppId=400 SteamGameId=400
exec timeout -k 10 ${TIMEOUT:-120} "$BIN" --images "$PWD/build/portal1win/prep" --game-dir "$GAME" --user-dir "$USER_DIR" \
    -- -game portal -novid -console "$@"
