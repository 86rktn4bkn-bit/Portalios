#!/bin/bash
# Baut libd3d9metal (mtld3d, gepinnter Commit) als statische iOS-Bibliothek.
# Schlägt das fehl, nutzt die App OpenGL (gl4es) – nur im Linux-Weg (portal1);
# der Windows-Weg (portal1win) braucht Metal. Ohne BC-Texturen (A13) meldet
# mtld3d mit patches/mtld3d-*.patch DXT als nicht verfügbar.
set -euo pipefail
cd "$GITHUB_WORKSPACE"
rustup update stable --no-self-update >/dev/null
rustup default stable >/dev/null
rustup target add aarch64-apple-ios >/dev/null
rustc --version
git init -q mtld3d
git -C mtld3d fetch -q --depth 1 "$MTLD3D_REPO" "$MTLD3D_REV"
git -C mtld3d checkout -q FETCH_HEAD
# Portalios: BC-Formate (DXT) nur melden, wenn die GPU sie kann (A13: nein);
# Source entpackt sie dann selbst auf der CPU.
for p in patches/mtld3d-*.patch; do git -C mtld3d apply --verbose "$GITHUB_WORKSPACE/$p"; done
(cd mtld3d/native && cargo build -q --profile production --target aarch64-apple-ios)
lib="$GITHUB_WORKSPACE/mtld3d/native/target/aarch64-apple-ios/production/libd3d9metal.a"
ls -la "$lib"
echo "lib=$lib" >> "$GITHUB_OUTPUT"
