#!/bin/bash
# Baut libd3d9metal (mtld3d, gepinnter Commit) als statische iOS-Bibliothek.
# Schlägt das fehl, nutzt die App OpenGL (gl4es); die App prüft außerdem beim
# Start, ob die GPU BC-Texturen kann, und fällt sonst ebenfalls auf OpenGL zurück.
set -euo pipefail
cd "$GITHUB_WORKSPACE"
rustup update stable --no-self-update >/dev/null
rustup default stable >/dev/null
rustup target add aarch64-apple-ios >/dev/null
rustc --version
git init -q mtld3d
git -C mtld3d fetch -q --depth 1 "$MTLD3D_REPO" "$MTLD3D_REV"
git -C mtld3d checkout -q FETCH_HEAD
(cd mtld3d/native && cargo build -q --profile production --target aarch64-apple-ios)
lib="$GITHUB_WORKSPACE/mtld3d/native/target/aarch64-apple-ios/production/libd3d9metal.a"
ls -la "$lib"
echo "lib=$lib" >> "$GITHUB_OUTPUT"
