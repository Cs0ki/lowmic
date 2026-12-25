#!/usr/bin/env bash
set -euo pipefail

# Builds a signed, ready-to-install Android APK (dist/lowmic-android.apk)
# using lightweight Android SDK command-line tools (no Android Studio required!).

ROOT_DIR="$(cd "$(dirname "$0")/.." && pwd)"
APP_DIR="$ROOT_DIR/android/app/src/main"
BUILD_DIR="$ROOT_DIR/android/build-cli"
DIST_DIR="$ROOT_DIR/dist"
OUT_APK="$DIST_DIR/lowmic-android.apk"

# Pick Java 17 or 21 automatically if installed
if [[ -z "${JAVA_HOME:-}" ]]; then
    for candidate in /usr/lib/jvm/java-17-openjdk /usr/lib/jvm/java-21-openjdk /usr/lib/jvm/default; do
        if [[ -x "$candidate/bin/javac" ]]; then
            export JAVA_HOME="$candidate"
            export PATH="$JAVA_HOME/bin:$PATH"
            break
        fi
    done
fi

echo "Using Java: $(java -version 2>&1 | head -n 1)"

# Locate or bootstrap minimal Android SDK (platform 35 + build-tools 35.0.0)
SDK_DIR="${ANDROID_HOME:-${ANDROID_SDK_ROOT:-$ROOT_DIR/.android-sdk}}"
PLATFORM_API="35"
BUILD_TOOLS_VER="35.0.0"

find_build_tools() {
    if [[ -d "$SDK_DIR/build-tools" ]]; then
        local latest
        latest="$(ls -1 "$SDK_DIR/build-tools" | sort -V | tail -n 1 || true)"
        if [[ -n "$latest" && -x "$SDK_DIR/build-tools/$latest/aapt2" ]]; then
            echo "$SDK_DIR/build-tools/$latest"
            return 0
        fi
    fi
    return 1
}

find_android_jar() {
    if [[ -d "$SDK_DIR/platforms" ]]; then
        local latest
        latest="$(ls -1 "$SDK_DIR/platforms" | sort -V | tail -n 1 || true)"
        if [[ -n "$latest" && -f "$SDK_DIR/platforms/$latest/android.jar" ]]; then
            echo "$SDK_DIR/platforms/$latest/android.jar"
            return 0
        fi
    fi
    return 1
}

if ! BT_DIR="$(find_build_tools)" || ! ANDROID_JAR="$(find_android_jar)"; then
    echo "Android SDK build-tools/platform not found in $SDK_DIR."
    echo "Downloading lightweight Android command-line tools..."
    mkdir -p "$SDK_DIR/cmdline-tools" "$SDK_DIR/tmp"
    CMDLINE_ZIP="$SDK_DIR/tmp/cmdline-tools.zip"
    if [[ ! -x "$SDK_DIR/cmdline-tools/latest/bin/sdkmanager" ]]; then
        curl -fL "https://dl.google.com/android/repository/commandlinetools-linux-11076708_latest.zip" -o "$CMDLINE_ZIP"
        rm -rf "$SDK_DIR/cmdline-tools/latest" "$SDK_DIR/tmp/unpack"
        mkdir -p "$SDK_DIR/tmp/unpack"
        if command -v unzip >/dev/null 2>&1; then
            unzip -q "$CMDLINE_ZIP" -d "$SDK_DIR/tmp/unpack"
        else
            python3 -m zipfile -e "$CMDLINE_ZIP" "$SDK_DIR/tmp/unpack"
        fi
        chmod +x "$SDK_DIR/tmp/unpack/cmdline-tools/bin/"*
        mv "$SDK_DIR/tmp/unpack/cmdline-tools" "$SDK_DIR/cmdline-tools/latest"
        rm -rf "$SDK_DIR/tmp"
    fi
    SDKMGR="$SDK_DIR/cmdline-tools/latest/bin/sdkmanager"
    yes | "$SDKMGR" --sdk_root="$SDK_DIR" --licenses >/dev/null 2>&1 || true
    "$SDKMGR" --sdk_root="$SDK_DIR" "platforms;android-${PLATFORM_API}" "build-tools;${BUILD_TOOLS_VER}"
    BT_DIR="$(find_build_tools)"
    ANDROID_JAR="$(find_android_jar)"
fi

echo "Using build-tools : $BT_DIR"
echo "Using android.jar : $ANDROID_JAR"

rm -rf "$BUILD_DIR"
mkdir -p "$BUILD_DIR/res_flat" "$BUILD_DIR/gen" "$BUILD_DIR/classes" "$BUILD_DIR/dex" "$DIST_DIR"

echo "[1/5] Compiling Android resources with aapt2..."
"$BT_DIR/aapt2" compile --dir "$APP_DIR/res" -o "$BUILD_DIR/res_flat/resources.zip"

echo "[2/5] Linking resources & generating R.java..."
sed 's/<manifest /<manifest package="com.lowmic.app" /' "$APP_DIR/AndroidManifest.xml" > "$BUILD_DIR/AndroidManifest.xml"
"$BT_DIR/aapt2" link \
    -o "$BUILD_DIR/unaligned.apk" \
    -I "$ANDROID_JAR" \
    --manifest "$BUILD_DIR/AndroidManifest.xml" \
    --java "$BUILD_DIR/gen" \
    --min-sdk-version 26 \
    --target-sdk-version 35 \
    --version-code 2 \
    --version-name "1.1.0" \
    "$BUILD_DIR/res_flat/resources.zip"

echo "[3/5] Compiling Java sources..."
mapfile -t JAVA_FILES < <(find "$APP_DIR/java" "$BUILD_DIR/gen" -name '*.java')
javac -source 11 -target 11 -classpath "$ANDROID_JAR" -d "$BUILD_DIR/classes" "${JAVA_FILES[@]}"

echo "[4/5] Converting bytecode to DEX with d8..."
mapfile -t CLASS_FILES < <(find "$BUILD_DIR/classes" -name '*.class')
"$BT_DIR/d8" --lib "$ANDROID_JAR" --min-api 26 --output "$BUILD_DIR/dex" "${CLASS_FILES[@]}"

echo "[5/5] Packaging, zipaligning, and signing APK..."
cp "$BUILD_DIR/unaligned.apk" "$BUILD_DIR/with_dex.apk"
(cd "$BUILD_DIR/dex" && zip -q -u "$BUILD_DIR/with_dex.apk" classes.dex)

"$BT_DIR/zipalign" -f -p 4 "$BUILD_DIR/with_dex.apk" "$BUILD_DIR/aligned.apk"

KEYSTORE="${LOWMIC_KEYSTORE:-$ROOT_DIR/.debug.keystore}"
mkdir -p "$(dirname "$KEYSTORE")"
if [[ ! -f "$KEYSTORE" ]]; then
    keytool -genkeypair -v \
        -keystore "$KEYSTORE" \
        -storepass android -keypass android \
        -alias lowmic -keyalg RSA -keysize 2048 -validity 10000 \
        -dname "CN=LowMic, OU=Dev, O=LowMic, L=Linux, S=Arch, C=US" >/dev/null 2>&1
fi

"$BT_DIR/apksigner" sign \
    --ks "$KEYSTORE" \
    --ks-key-alias lowmic \
    --ks-pass pass:android \
    --key-pass pass:android \
    --out "$OUT_APK" \
    "$BUILD_DIR/aligned.apk"

"$BT_DIR/apksigner" verify "$OUT_APK"

echo ""
echo "SUCCESS! Built Android APK: $OUT_APK ($(du -h "$OUT_APK" | cut -f1))"
echo "Install via USB : adb install -r \"$OUT_APK\""
echo "Install via WiFi: start ./lowmic and scan the QR code on your phone!"
