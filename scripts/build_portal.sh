#!/bin/bash
# Rekompiliert Portal (Windows-DLLs: portal1win, oder Linux-Depot 404: portal1) und baut Portal.app für iPhone
# (arm64, iOS 17+), ad hoc signiert, mit prep/ und linux/ im App-Paket.
set -euo pipefail
W="$GITHUB_WORKSPACE"
U="$W/recomp"
IN="$W/inputs"
PROFILE="${PROFILE:-portal1win}"
cd "$U"
if [ "$PROFILE" = portal1win ] && [ ! -f "${METAL_LIB:-}" ]; then
  echo "::error::portal1win braucht libd3d9metal (kein OpenGL-Weg in den Windows-DLLs); Schritt 'Metal-Renderer' prüfen."
  exit 1
fi

python3 - "$IN" "$METAL_LIB" "$PROFILE" > config/local.json <<'EOF'
import json, os, sys
inputs, metal, profile = sys.argv[1], sys.argv[2], sys.argv[3]
game = {"game_root": f"{inputs}/game", "steam_appid": 400, "ios_bundle_id": os.environ["BUNDLE_ID"]}
if profile == "portal1":
    game.update(linux_root=f"{inputs}/depot_404", depot_id=404)
config = {"game": profile, "language": os.environ.get("GAME_LANGUAGE", "english"), "games": {profile: game}}
if metal and os.path.isfile(metal):
    config["d3d9metal_ios"] = {"device": metal}
print(json.dumps(config, indent=2))
EOF
cat config/local.json

echo "::group::gameprep (Module auslegen)"
python3 tools/gameprep.py --game "$PROFILE"
echo "::endgroup::"

jobs=$(sysctl -n hw.ncpu)
start=$(date +%s)
P2_IOS_EMBED_DATA=1 P2_IOS_UNSIGNED=1 \
  python3 tools/build_ios.py --game "$PROFILE" --target device --release \
    --deps "$W/ios-deps/device" --jobs "$jobs"
echo "Build: $(( ($(date +%s) - start) / 60 )) min"

app="$U/build/$PROFILE/ios/device/Portal.app"
echo "launch.args:"; cat "$app/launch.args"
du -sh "$app" "$app/prep"; [ -d "$app/linux" ] && du -sh "$app/linux"
mkdir -p "$W/out/Payload"
cp -R "$app" "$W/out/Payload/"
(cd "$W/out" && zip -qry Portal.ipa Payload && rm -rf Payload)
ls -la "$W/out/Portal.ipa"
