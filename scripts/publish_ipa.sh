#!/bin/bash
# Legt Portal.ipa im Release "ipa-latest" ab (ersetzt die vorige). Das Repo ist
# privat, daher ohne Passwort. Nur wenn das Secret PORTAL_KEY gesetzt ist, wird
# wie früher verschlüsselt als Portal-ipa.7z abgelegt.
set -euo pipefail
cd "$GITHUB_WORKSPACE/out"
if [ -n "${PORTAL_KEY:-}" ]; then
  7zz a -t7z -mx=1 -mhe=on -bso0 -bsp0 -p"$PORTAL_KEY" Portal-ipa.7z Portal.ipa
  rm -f Portal.ipa
  asset=Portal-ipa.7z
  how="Mit 7-Zip und dem Passwort (Secret PORTAL_KEY) entpacken, dann Portal.ipa mit Sideloadly installieren."
else
  asset=Portal.ipa
  how="Portal.ipa herunterladen und mit Sideloadly installieren."
fi
ls -la "$asset"
notes="Portal für iPhone (unsigniert, für Sideloadly), gebaut aus Commit ${GITHUB_SHA:0:7} am $(date -u '+%Y-%m-%d %H:%M') UTC.
$how Anleitung: README."
if gh release view ipa-latest >/dev/null 2>&1; then
  gh release edit ipa-latest --notes "$notes"
  # Tag auf den gebauten Commit setzen (sonst bliebe er auf dem ersten Build stehen).
  gh api -X PATCH "repos/$GITHUB_REPOSITORY/git/refs/tags/ipa-latest" -f sha="$GITHUB_SHA" -F force=true >/dev/null \
    || echo "::warning::Tag ipa-latest konnte nicht verschoben werden."
else
  gh release create ipa-latest --prerelease --title "Portal iOS (neuester Build)" --notes "$notes"
fi
# Alte Datei der jeweils anderen Art entfernen, damit nur die aktuelle dort liegt.
for old in Portal-ipa.7z Portal.ipa; do
  [ "$old" = "$asset" ] || gh release delete-asset ipa-latest "$old" -y 2>/dev/null || true
done
gh release upload ipa-latest "$asset" --clobber
echo "Fertig: Release ipa-latest → $asset"
