#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")"
export PATH="$PREFIX/bin:$PATH"
sdk=${ANDROID_JAR:-${ANDROID_HOME:-$HOME/android-sdk}/platforms/android-36/android.jar}
out=$PWD/build/surface
mkdir -p "$out"/{classes,dex}
aapt2 link -I "$sdk" --manifest surface/AndroidManifest.xml -o "$out/viewer.apk"
javac --release 11 -classpath "$sdk" -d "$out/classes" surface/DisplayActivity.java
d8 --min-api 29 --lib "$sdk" --output "$out/dex" "$out"/classes/dev/rajab/umlviewer/*.class
(cd "$out/dex" && zip -q ../viewer.apk classes.dex)
key=$HOME/.android/debug.keystore
if [[ ! -f $key ]]; then
    key=$out/debug.keystore
    if [[ ! -f $key ]]; then
        keytool -genkeypair -keystore "$key" -storepass android -keypass android \
            -alias androiddebugkey -dname 'CN=Android Debug' -keyalg RSA -validity 10000
    fi
fi
apksigner sign --ks "$key" --ks-key-alias androiddebugkey --ks-pass pass:android \
    --out "$out/uml-display.apk" "$out/viewer.apk"
apksigner verify "$out/uml-display.apk"
echo "$out/uml-display.apk"
