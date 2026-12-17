#!/usr/bin/env bash
# Android APK: armeabi-v7a by default; ALBW_ANDROID_ABI=arm64-v8a for the experimental ARM64 port.
#
#   packaging/android/build_apk.sh            SDL3 for Android (once), the game library, the APK
#   ALBW_APK_SKIP_LINK=1 ...                   package the existing ABI-specific libmain.so
#
# Needs the Android SDK (ANDROID_HOME, default ~/Android/Sdk) with an NDK, build-tools and a platform,
# a JDK (javac, keytool), and the decomp objects for Android:
#   python3 tools/build_decomp.py --snapshot decomp --arch android
# No Gradle: javac + d8 + aapt2 + zipalign + apksigner, signed with a local key
# (build/android/albw-debug.keystore, made on the first run).
set -euo pipefail
cd "$(dirname "$0")/../.."
ROOT=$PWD
SDK=${ANDROID_HOME:-$HOME/Android/Sdk}
NDK=${ANDROID_NDK_HOME:-$(ls -d "$SDK"/ndk/* | sort -V | tail -1)}
BT=$(ls -d "$SDK"/build-tools/* | sort -V | tail -1)
PLATFORM=$(ls -d "$SDK"/platforms/android-* | sort -V | tail -1)
CMAKE=$(ls "$SDK"/cmake/*/bin/cmake 2>/dev/null | sort -V | tail -1); CMAKE=${CMAKE:-cmake}
NDK_HOST=linux-x86_64
[[ $(uname -s) == Darwin ]] && NDK_HOST=darwin-x86_64
ABI=${ALBW_ANDROID_ABI:-armeabi-v7a}
ARCH=android
TRIPLE=armv7a-linux-androideabi24
OUT=build/android
if [[ $ABI == arm64-v8a ]]; then
    ARCH=android-arm64
    TRIPLE=aarch64-linux-android24
    OUT=build/arm64
elif [[ $ABI != armeabi-v7a ]]; then
    echo "unsupported Android ABI: $ABI" >&2; exit 1
fi
APK=build/ALBW-native-$ABI.apk
if [[ -f VERSION ]]; then
    VERSION=$(tr -d '[:space:]' < VERSION)
else
    VERSION=0.0.0
fi
[[ -n "$VERSION" ]] || VERSION=0.0.0
export ANDROID_NDK_HOME=$NDK
mkdir -p $OUT

# ---------------------------------------------------------------- SDL3 for Android (same release as build.sh)
SDLI=build/deps/sdl3-android-$ABI
if [[ ! -f $SDLI/lib/libSDL3.so ]]; then
    [[ -d build/deps/SDL ]] || git clone --depth 1 --branch release-3.4.20 https://github.com/libsdl-org/SDL build/deps/SDL
    "$CMAKE" -S build/deps/SDL -B build/deps/SDL/build-android-$ABI -G Ninja \
        -DCMAKE_TOOLCHAIN_FILE="$NDK/build/cmake/android.toolchain.cmake" -DANDROID_ABI=$ABI -DANDROID_PLATFORM=android-24 \
        -DCMAKE_BUILD_TYPE=Release -DCMAKE_INSTALL_PREFIX="$ROOT/$SDLI" -DCMAKE_INSTALL_LIBDIR=lib \
        -DSDL_TESTS=OFF -DSDL_EXAMPLES=OFF -DSDL_STATIC=OFF
    "$CMAKE" --build build/deps/SDL/build-android-$ABI -j"${ALBW_JOBS:-2}"
    "$CMAKE" --install build/deps/SDL/build-android-$ABI
fi

# ---------------------------------------------------------------- the game library
[[ "${ALBW_APK_SKIP_LINK:-0}" == 1 ]] || ALBW_ARCH=$ARCH tools/link.sh
if [[ $ABI == arm64-v8a ]]; then
    # boot.c loads libmain.so into the game range of runtime/arm64_layout.h, which stays below ART's boot image
    span=$(sed -n 's/^#define ALBW_A64_GAME_SPAN *\(0x[0-9a-fA-F]*\)u.*/\1/p' native/runtime/arm64_layout.h)
    end=0
    while read -r type _ vaddr _ _ memsz _; do
        [[ $type == LOAD ]] && (( vaddr + memsz > end )) && end=$(( vaddr + memsz ))
    done < <("$NDK"/toolchains/llvm/prebuilt/$NDK_HOST/bin/llvm-readelf -lW $OUT/libmain.so)
    if [[ -z "$span" ]] || (( end <= 0x60000000 || end > 0x60000000 + span )); then
        printf 'libmain.so ends at %#x: it does not fit the game range 0x60000000 +%s (runtime/arm64_layout.h)\n' \
            "${end:-0}" "${span:-?}" >&2
        exit 1
    fi
    printf 'libmain.so: 0x60000000..%#x fits the game range (+%s)\n' "$end" "$span"
fi
# the loader that puts the game at its fixed address (packaging/android/boot.c)
"$NDK"/toolchains/llvm/prebuilt/$NDK_HOST/bin/clang --target=$TRIPLE -O2 -fPIC -shared \
    -Wl,-soname,libalbwboot.so -Wl,-z,max-page-size=16384 -o $OUT/libalbwboot.so packaging/android/boot.c -ldl -llog

# ---------------------------------------------------------------- Java: SDL's activity
J=$OUT/java
rm -rf $J && mkdir -p $J/classes $J/dex
javac -nowarn -source 1.8 -target 1.8 -encoding UTF-8 -bootclasspath "$BT/core-lambda-stubs.jar:$PLATFORM/android.jar" -cp "$PLATFORM/android.jar" \
    -d $J/classes $(find build/deps/SDL/android-project/app/src/main/java packaging/android/java -name '*.java')
"$BT/d8" --min-api 24 --lib "$PLATFORM/android.jar" --output $J/dex $(find $J/classes -name '*.class')

# ---------------------------------------------------------------- resources, icon, manifest
R=$OUT/res
rm -rf $R && cp -r packaging/android/res $R
for d in mdpi:48 hdpi:72 xhdpi:96 xxhdpi:144 xxxhdpi:192; do
    mkdir -p $R/mipmap-${d%%:*}
    if command -v magick >/dev/null 2>&1; then
        magick -background none -density 384 packaging/appimage/albw-port.svg -resize ${d##*:}x${d##*:} $R/mipmap-${d%%:*}/ic_launcher.png
    elif [[ $(uname -s) == Darwin ]]; then
        sips -s format png packaging/appimage/albw-port.svg --out $R/mipmap-${d%%:*}/ic_launcher.png >/dev/null
        sips -z ${d##*:} ${d##*:} $R/mipmap-${d%%:*}/ic_launcher.png >/dev/null
    else
        echo "ImageMagick (magick) is required to render the app icon" >&2; exit 1
    fi
done
# versionCode from VERSION (0.2.28 -> 228): Android installs an update only over a lower or equal code
VBASE=${VERSION%%[-+]*}
IFS=. read -r V1 V2 V3 _ <<< "$VBASE.0.0"
V1=${V1//[^0-9]/}; V2=${V2//[^0-9]/}; V3=${V3//[^0-9]/}
VCODE=$(( 10#${V1:-0} * 10000 + 10#${V2:-0} * 100 + 10#${V3:-0} ))
(( VCODE > 0 )) || VCODE=1
python3 - "$VERSION" "$VCODE" packaging/android/AndroidManifest.xml "$OUT/AndroidManifest.xml" <<'PY'
import re, sys
from xml.sax.saxutils import quoteattr
ver, vcode, src, dst = sys.argv[1:5]
txt = open(src, encoding="utf-8").read()
txt = re.sub(r'android:versionCode="[^"]*"', f'android:versionCode="{vcode}"', txt, count=1)
txt = re.sub(r'android:versionName="[^"]*"', f'android:versionName={quoteattr(ver)}', txt, count=1)
open(dst, "w", encoding="utf-8").write(txt)
PY
"$BT/aapt2" compile --dir $R -o $OUT/res.zip
# assets: the save-state map (read by native/runtime/savestate.c through SDL)
rm -rf $OUT/assets && mkdir -p $OUT/assets
[[ -f $OUT/libmain.so.ssmap ]] && cp $OUT/libmain.so.ssmap $OUT/assets/
bash packaging/copy_licenses.sh $OUT/assets/licenses
"$BT/aapt2" link -o $OUT/base.apk -I "$PLATFORM/android.jar" --manifest $OUT/AndroidManifest.xml $OUT/res.zip -A $OUT/assets \
    --min-sdk-version 24 --target-sdk-version 34 --replace-version --version-code "$VCODE" --version-name "$VERSION"

# ---------------------------------------------------------------- native libraries + dex, align, sign
P=$OUT/pkg
rm -rf $P && mkdir -p $P/lib/$ABI
cp $OUT/libmain.so $OUT/libalbwboot.so $SDLI/lib/libSDL3.so $P/lib/$ABI/
"$NDK"/toolchains/llvm/prebuilt/$NDK_HOST/bin/llvm-strip --strip-debug $P/lib/$ABI/libmain.so
cp $J/dex/classes.dex $P/
cp $OUT/base.apk $OUT/unsigned.apk
(cd $P && zip -q -r ../unsigned.apk classes.dex && zip -q -0 -r ../unsigned.apk lib)   # libraries stored: loaded in place
"$BT/zipalign" -f -P 16 4 $OUT/unsigned.apk $OUT/aligned.apk
# the signing key: every release must use the same one, or an update cannot install over the
# installed app (players would have to uninstall it, which deletes its saves). Kept outside the
# repository and the build folder (ALBW_APK_KEYSTORE overrides); back it up. Made on the first run
# (from the build folder's older key, if there is one, so installed builds keep updating).
KS=${ALBW_APK_KEYSTORE:-$HOME/.config/albw-port/android-signing.keystore}
KSPASS=${ALBW_APK_KS_PASS:-albwdebug}
if [[ ! -f $KS ]]; then
    mkdir -p "$(dirname "$KS")"
    # the older key lived in build/android (the 32-bit build folder) whichever ABI is built now:
    # both ABIs share the application ID, so they must be signed with that same key
    if [[ -f build/android/albw-debug.keystore ]]; then cp build/android/albw-debug.keystore "$KS"
    else keytool -genkeypair -keystore "$KS" -storepass "$KSPASS" -keypass "$KSPASS" -alias albw \
        -keyalg RSA -keysize 2048 -validity 10000 -dname "CN=ALBW Native" >/dev/null 2>&1; fi
    chmod 600 "$KS"
    echo "build_apk: signing key $KS (back it up: releases must keep using it)"
fi
"$BT/apksigner" sign --ks "$KS" --ks-pass pass:"$KSPASS" --key-pass pass:"$KSPASS" --out $APK $OUT/aligned.apk
echo "built $APK ($(du -h $APK | cut -f1))"
