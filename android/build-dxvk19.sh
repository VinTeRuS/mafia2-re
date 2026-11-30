#!/bin/bash
# DXVK 1.9.2 for GPUs whose driver only has Vulkan 1.1 (older Mali, PowerVR): DXVK 2.x needs Vulkan 1.3, so the APK
# also carries dxvk-native 1.9.2 (Joshua Ashton's native fork) with android/patches/dxvk19-native-android.patch
# (arm64, Android surface, optional GPU features) as libdxvk_d3d9_19.so; GameActivity picks it at run time.
#   android/build-dxvk19.sh  -> ~/mafia2-re-data/android-deps-vk11/arm64-v8a/lib/libdxvk_d3d9.so (then build-apk.sh)
# Needs the deps from android/build-deps.sh (SDL2).
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/.." && pwd)
NDK=${NDK:-$HOME/Android/Sdk/ndk/28.2.13676358}
DEPS=${DEPS_ROOT:-$HOME/mafia2-re-data/android-deps}/arm64-v8a
VK11=${VK11_ROOT:-$HOME/mafia2-re-data/android-deps-vk11}
SRC=${VK11_SRC:-$HOME/mafia2-re-data/dxvk19-src}
TAG=native-1.9.2b


mkdir -p "$SRC" "$VK11/arm64-v8a/lib"
if [ ! -d "$SRC/dxvk-native-$TAG" ]; then
    curl -sL -o "$SRC/dxvk-native.tar.gz" "https://github.com/Joshua-Ashton/dxvk-native/archive/refs/tags/$TAG.tar.gz"
    tar -xzf "$SRC/dxvk-native.tar.gz" -C "$SRC"
    patch -d "$SRC/dxvk-native-$TAG" -p1 < "$ROOT/android/patches/dxvk19-native-android.patch"
fi
TC=$NDK/toolchains/llvm/prebuilt/linux-x86_64/bin
cat > "$SRC/android-arm64-v8a.cross" <<EOF
[binaries]
c = '$TC/aarch64-linux-android26-clang'
cpp = '$TC/aarch64-linux-android26-clang++'
ar = '$TC/llvm-ar'
strip = '$TC/llvm-strip'
pkg-config = 'pkg-config'

[properties]
pkg_config_libdir = '$DEPS/lib/pkgconfig'
needs_exe_wrapper = true

[host_machine]
system = 'android'
cpu_family = 'aarch64'
cpu = 'armv8-a'
endian = 'little'
EOF
rm -rf "$SRC/build19"
meson setup "$SRC/build19" "$SRC/dxvk-native-$TAG" --cross-file "$SRC/android-arm64-v8a.cross" --buildtype release \
    --prefix "$VK11/arm64-v8a" -Ddxvk_native_force=true -Ddxvk_native_wsi=sdl2 -Denable_dxgi=false \
    -Denable_d3d10=false -Denable_d3d11=false \
    -Dc_args="-I$DEPS/include -I$DEPS/include/SDL2" -Dcpp_args="-I$DEPS/include -I$DEPS/include/SDL2" \
    -Dc_link_args="-L$DEPS/lib -static-libstdc++" -Dcpp_link_args="-L$DEPS/lib -static-libstdc++"
ninja -C "$SRC/build19" -j"${JOBS:-3}"
ninja -C "$SRC/build19" install

