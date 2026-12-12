#!/usr/bin/env bash
# Build QuarkLink APK (aapt2 + javac + d8 + zipalign + apksigner, no Gradle)
set -euo pipefail

SDK="$HOME/android/sdk"
BT="$SDK/build-tools/34.0.0"
PLATFORM_JAR="$SDK/platforms/android-34/android.jar"

PROJ="$(cd "$(dirname "$0")" && pwd)"
BUILD="$PROJ/build"

echo "==> [0/7] Clean"
rm -rf "$BUILD"
mkdir -p "$BUILD/gen" "$BUILD/classes"

echo "==> [1/7] aapt2 compile"
"$BT/aapt2" compile --dir "$PROJ/res" -o "$BUILD/res.zip"

echo "==> [2/7] aapt2 link"
"$BT/aapt2" link \
    -o "$BUILD/resources.ap_" \
    -I "$PLATFORM_JAR" \
    --manifest "$PROJ/AndroidManifest.xml" \
    --java "$BUILD/gen" \
    "$BUILD/res.zip"

echo "==> [3/7] javac (source 8, bootclasspath android.jar)"
javac -encoding UTF-8 -source 8 -target 8 \
    -bootclasspath "$PLATFORM_JAR" \
    -d "$BUILD/classes" \
    "$BUILD/gen/com/quarklink/R.java" \
    "$PROJ/java/com/quarklink/MainActivity.java"

echo "==> [4/7] d8 -> classes.dex (min-api 24)"
mapfile -t CLASSFILES < <(find "$BUILD/classes" -name "*.class")
"$BT/d8" --release --min-api 24 --lib "$PLATFORM_JAR" \
    --output "$BUILD" \
    "${CLASSFILES[@]}"

echo "==> [5/7] Assemble APK"
cp "$BUILD/resources.ap_" "$BUILD/app-unsigned.apk"
(cd "$BUILD" && zip -q "$BUILD/app-unsigned.apk" classes.dex)
(cd "$PROJ"  && zip -q -r "$BUILD/app-unsigned.apk" assets)

echo "==> [6/7] zipalign 4"
"$BT/zipalign" -f 4 "$BUILD/app-unsigned.apk" "$BUILD/app-aligned.apk"

echo "==> [7/7] keystore + apksigner"
KS="$PROJ/debug.keystore"
if [ ! -f "$KS" ]; then
    keytool -genkeypair \
        -keystore "$KS" -storepass quarklink123 -keypass quarklink123 \
        -alias quarklink -keyalg RSA -keysize 2048 -validity 10000 \
        -dname "CN=QuarkLink Debug,O=QuarkLink,C=CN"
fi

"$BT/apksigner" sign \
    --ks "$KS" \
    --ks-key-alias quarklink \
    --ks-pass pass:quarklink123 \
    --key-pass pass:quarklink123 \
    --out "$PROJ/QuarkLink-debug.apk" \
    "$BUILD/app-aligned.apk"

"$BT/apksigner" verify --print-certs "$PROJ/QuarkLink-debug.apk" | head -5

echo ""
echo "OK: $PROJ/QuarkLink-debug.apk"
