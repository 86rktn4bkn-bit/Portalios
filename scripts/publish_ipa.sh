#!/bin/bash
# Verschlüsselt Portal.ipa mit PORTAL_KEY (7z, AES-256, Dateinamen verschlüsselt)
# und legt sie im Release "ipa-latest" ab (ersetzt die vorige).
set -euo pipefail
cd "$GITHUB_WORKSPACE/out"
7zz a -t7z -mx=1 -mhe=on -bso0 -bsp0 -p"$PORTAL_KEY" Portal-ipa.7z Portal.ipa
rm -f Portal.ipa
ls -la Portal-ipa.7z
notes="Portal für iPhone (unsigniert, für Sideloadly), gebaut aus Commit ${GITHUB_SHA:0:7} am $(date -u '+%Y-%m-%d %H:%M') UTC.
Mit 7-Zip und dem Passwort (Secret PORTAL_KEY) entpacken, dann Portal.ipa mit Sideloadly installieren. Anleitung: README."
if gh release view ipa-latest >/dev/null 2>&1; then
  gh release edit ipa-latest --notes "$notes"
  # Tag auf den gebauten Commit setzen (sonst bliebe er auf dem ersten Build stehen).
  gh api -X PATCH "repos/$GITHUB_REPOSITORY/git/refs/tags/ipa-latest" -f sha="$GITHUB_SHA" -F force=true >/dev/null \
    || echo "::warning::Tag ipa-latest konnte nicht verschoben werden."
else
  gh release create ipa-latest --prerelease --title "Portal iOS (neuester Build)" --notes "$notes"
fi
gh release upload ipa-latest Portal-ipa.7z --clobber
echo "Fertig: Release ipa-latest → Portal-ipa.7z"
