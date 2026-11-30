#!/bin/bash
# Rekompiliert Portal aus dem Linux-Depot 404 und baut Portal.app für iPhone
# (arm64, iOS 17+), ad hoc signiert, mit prep/ und linux/ im App-Paket.
set -euo pipefail
W="$GITHUB_WORKSPACE"
U="$W/upstream"
IN="$W/inputs"
cd "$U"

python3 - "$IN" "$METAL_LIB" > config/local.json <<'EOF'
import json, os, sys
inputs, metal = sys.argv[1], sys.argv[2]
config = {
    "game": "portal1",
    "language": os.environ.get("GAME_LANGUAGE", "english"),
    "games": {"portal1": {
        "game_root": f"{inputs}/game",
        "linux_root": f"{inputs}/depot_404",
        "steam_appid": 400,
        "depot_id": 404,
        "ios_bundle_id": os.environ["BUNDLE_ID"],
    }},
}
if metal and os.path.isfile(metal):
    config["d3d9metal_ios"] = {"device": metal}
print(json.dumps(config, indent=2))
EOF
cat config/local.json

echo "::group::gameprep (Module auslegen)"
python3 tools/gameprep.py --game portal1
echo "::endgroup::"

jobs=$(sysctl -n hw.ncpu)
start=$(date +%s)
P2_IOS_EMBED_DATA=1 P2_IOS_UNSIGNED=1 \
  python3 tools/build_ios.py --game portal1 --target device --release \
    --deps "$W/ios-deps/device" --jobs "$jobs"
echo "Build: $(( ($(date +%s) - start) / 60 )) min"

app="$U/build/portal1/ios/device/Portal.app"
echo "launch.args:"; cat "$app/launch.args"
du -sh "$app" "$app/prep" "$app/linux"
mkdir -p "$W/out/Payload"
cp -R "$app" "$W/out/Payload/"
(cd "$W/out" && zip -qry Portal.ipa Payload && rm -rf Payload)
ls -la "$W/out/Portal.ipa"
