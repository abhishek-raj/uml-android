#!/usr/bin/env bash
# Sign an APK: sign-app.sh UNSIGNED SIGNED
# Uses the release key in $RELEASE_KEY (~/.android/release) if there is one, and
# otherwise a debug key, which cannot update an app signed with the release key.
set -euo pipefail
release=${RELEASE_KEY:-$HOME/.android/release}
if [[ -f $release/release.p12 ]]; then
    # lineage.bin lets this key update apps that were signed with the old debug key.
    # Only signature scheme 3 supports that, and every phone we support has it.
    apksigner sign --ks "$release/release.p12" --ks-key-alias release \
        --ks-pass "file:$release/password" --lineage "$release/lineage.bin" \
        --rotation-min-sdk-version 28 --v1-signing-enabled false --v2-signing-enabled false \
        --v3-signing-enabled true --v4-signing-enabled false --min-sdk-version 29 --out "$2" "$1"
else
    key=$HOME/.android/debug.keystore
    if [[ ! -f $key ]]; then
        mkdir -p "$HOME/.android"
        keytool -genkeypair -keystore "$key" -storepass android -keypass android \
            -alias androiddebugkey -dname 'CN=Android Debug' -keyalg RSA -validity 10000
    fi
    apksigner sign --ks "$key" --ks-key-alias androiddebugkey --ks-pass pass:android \
        --v4-signing-enabled false --out "$2" "$1"
fi
apksigner verify --min-sdk-version 29 --print-certs "$2" | grep -m1 'SHA-256'
echo "$2"
