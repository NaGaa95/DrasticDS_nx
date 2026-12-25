#!/usr/bin/env bash
set -euo pipefail

export DEVKITPRO=${DEVKITPRO:-/opt/devkitpro}
export DEVKITA64=$DEVKITPRO/devkitA64
JOBS=${JOBS:-$(getconf _NPROCESSORS_ONLN 2>/dev/null || echo 4)}
[[ "$JOBS" =~ ^[1-9][0-9]*$ ]] || {
  echo "JOBS must be a positive integer." >&2
  exit 1
}

APP="$(cd "$(dirname "$0")" && pwd)"
ROOT="$(dirname "$APP")"
APK_DIR=${DRASTIC_APK_DIR:-"$ROOT/com.dsemu.drastic_r2.6.0.4a-109_minAPI14(arm64-v8a)(nodpi)_drasticds.com"}
BUILD_CACHE=${DRASTIC_BUILD_CACHE_DIR:-"$APP/.drasticds-nx-cache"}
# mesa-nx's newest SDK, unless MESA_SDK_DIR names an extracted one
MESA_SDK=${MESA_SDK_DIR:-"$BUILD_CACHE/mesa-sdk"}
if [[ -z "${MESA_SDK_DIR:-}" ]]; then
  MESA_SDK_ZIP=${MESA_SDK_ZIP:-$(printf '%s\n' "$ROOT"/mesa-nx/dist/mesa-*-switch-unified-horizon-sdk.zip | sort -V | tail -n 1)}
  MESA_SDK_ZIP=$(realpath -e "$MESA_SDK_ZIP")
  MESA_SDK_SHA256=$(sha256sum < "$MESA_SDK_ZIP")
  if [[ "$(cat "$MESA_SDK/.sha256" 2>/dev/null)" != "$MESA_SDK_SHA256" ]]; then
    rm -rf "$MESA_SDK"
    mkdir -p "$MESA_SDK"
    (cd "$MESA_SDK" && cmake -E tar xf "$MESA_SDK_ZIP" --touch)
    echo "$MESA_SDK_SHA256" > "$MESA_SDK/.sha256"
  fi
fi
# The installed Switch prefix itself, or an extracted zip.
if [[ -d "$MESA_SDK/opt/devkitpro/portlibs/switch" ]]; then
  MESA_SDK="$MESA_SDK/opt/devkitpro/portlibs/switch"
fi
CORE="$APK_DIR/lib/arm64-v8a/libdrastic_arm64.so"
ASSETS="$APK_DIR/assets"
VULKAN_HEADERS="$MESA_SDK/include/vulkan"
DFX_SOURCE="$ASSETS/shaders"
BUNDLED_SHADER_SOURCE="$APP/third_party/drastic-ds-shaders"
BUNDLED_CHEAT_SOURCE=${DRASTIC_USRCHEAT_DATABASE:-"$APP/third_party/nds-i-cheat-databases/usrcheat.dat"}
BUNDLED_CHEAT_LICENSE="$APP/third_party/nds-i-cheat-databases"

required=(
  "$CORE"
  "$ASSETS/game_database.xml"
  "$BUNDLED_CHEAT_SOURCE"
  "$BUNDLED_CHEAT_LICENSE/NOTICE.md"
  "$BUNDLED_CHEAT_LICENSE/COPYING"
  "$DFX_SOURCE/None.dfx"
  "$DFX_SOURCE/Linear.dfx"
  "$DFX_SOURCE/Quilez.dfx"
  "$DFX_SOURCE/Scanline.dfx"
  "$DFX_SOURCE/Scale2X.dfx"
  "$DFX_SOURCE/HQ2X.dfx"
  "$DFX_SOURCE/FXAA.dfx"
  "$DFX_SOURCE/FXAA HQ.dfx"
  "$DFX_SOURCE/SMAA.dfx"
  "$DFX_SOURCE/linear.dsd"
  "$DFX_SOURCE/quilez.dsd"
  "$DFX_SOURCE/scanline.dsd"
  "$DFX_SOURCE/scale2x.dsd"
  "$DFX_SOURCE/hq2x.dsd"
  "$DFX_SOURCE/fxaa.dsd"
  "$DFX_SOURCE/fxaa/fxaa_luma.dsd"
  "$DFX_SOURCE/fxaa/fxaa.dsd"
  "$DFX_SOURCE/smaa/smaa_edge.dsd"
  "$DFX_SOURCE/smaa/smaa_weight.dsd"
  "$DFX_SOURCE/smaa/smaa_blend.dsd"
  "$DFX_SOURCE/smaa/SMAA.hlsl"
  "$DFX_SOURCE/smaa/AreaTexRGB.raw"
  "$DFX_SOURCE/smaa/SearchTexRGB.raw"
  "$BUNDLED_SHADER_SOURCE/README.md"
  "$BUNDLED_SHADER_SOURCE/NOTICE.md"
  "$BUNDLED_SHADER_SOURCE/COPYING"
  "$VULKAN_HEADERS/vk_layer.h"
  "$VULKAN_HEADERS/vk_platform.h"
  "$VULKAN_HEADERS/vulkan.h"
  "$VULKAN_HEADERS/vulkan_core.h"
  "$VULKAN_HEADERS/vulkan_vi.h"
  "$MESA_SDK/include/vk_video/vulkan_video_codecs_common.h"
  "$MESA_SDK/include/vk_video/vulkan_video_codec_av1std.h"
  "$MESA_SDK/include/vk_video/vulkan_video_codec_av1std_decode.h"
  "$MESA_SDK/include/vk_video/vulkan_video_codec_av1std_encode.h"
  "$MESA_SDK/include/vk_video/vulkan_video_codec_h264std.h"
  "$MESA_SDK/include/vk_video/vulkan_video_codec_h264std_decode.h"
  "$MESA_SDK/include/vk_video/vulkan_video_codec_h264std_encode.h"
  "$MESA_SDK/include/vk_video/vulkan_video_codec_h265std.h"
  "$MESA_SDK/include/vk_video/vulkan_video_codec_h265std_decode.h"
  "$MESA_SDK/include/vk_video/vulkan_video_codec_h265std_encode.h"
  "$MESA_SDK/include/vk_video/vulkan_video_codec_vp9std.h"
  "$MESA_SDK/include/vk_video/vulkan_video_codec_vp9std_decode.h"
  "$MESA_SDK/lib/libEGL.a"
  "$MESA_SDK/lib/libGLESv2.a"
  "$MESA_SDK/lib/libglapi.a"
  "$MESA_SDK/lib/libvulkan.a"
  "$MESA_SDK/lib/libmesa_util.a"
  "$MESA_SDK/lib/libmesa_util_c11.a"
  "$MESA_SDK/lib/libmesa_util_simd.a"
  "$MESA_SDK/lib/libblake3.a"
  "$MESA_SDK/lib/libxmlconfig.a"
  "$MESA_SDK/share/drirc.d/00-zink-defaults.conf"
)
for file in "${required[@]}"; do
  [[ -f "$file" ]] || {
    echo "Missing build input: $file" >&2
    exit 1
  }
done
for command_name in cmake ninja make find wc; do
  command -v "$command_name" >/dev/null || {
    echo "$command_name is required." >&2
    exit 1
  }
done
BUNDLED_SHADER_COUNT="$(find "$BUNDLED_SHADER_SOURCE" -type f -iname '*.dfx' | wc -l)"
if (( BUNDLED_SHADER_COUNT < 1 )); then
  echo "No bundled custom shader manifests were found in $BUNDLED_SHADER_SOURCE" >&2
  exit 1
fi
PYTHON3=${PYTHON3:-$(command -v python3 || true)}
[[ -n "$PYTHON3" && -x "$PYTHON3" ]] || {
  echo "python3 is required to generate the Drastic filter programs." >&2
  exit 1
}
echo "==== DraStic launcher localization gate ===="
"$PYTHON3" "$APP/tools/check_launcher_localization.py"
GLSLANG=${GLSLANG_VALIDATOR:-$(command -v glslangValidator || true)}
if [[ -z "$GLSLANG" && -x /ucrt64/bin/glslangValidator.exe ]]; then
  GLSLANG=/ucrt64/bin/glslangValidator.exe
fi
[[ -n "$GLSLANG" && -x "$GLSLANG" ]] || {
  echo "glslangValidator is required to compile the Vulkan filters." >&2
  exit 1
}
for command_name in meson bison flex; do
  command -v "$command_name" >/dev/null || {
    echo "$command_name is required to build uam, which compiles the native Deko3D shaders." >&2
    exit 1
  }
done

# mesa-nx's newest deko3d goes over devkitPro's
DEKO3D_SDK_ZIP="$(printf '%s\n' "$ROOT"/mesa-nx/dist/deko3d-*-switch-horizon-sdk.zip | sort -V | tail -n 1)"
if [[ -f "$DEKO3D_SDK_ZIP" ]] &&
   ! bsdtar -xOf "$DEKO3D_SDK_ZIP" opt/devkitpro/libnx/deko3d.sha256 | (cd "$DEVKITPRO" && sha256sum --check --status 2>/dev/null); then
  echo "Installing ${DEKO3D_SDK_ZIP##*/}"
  bsdtar -xmf "$DEKO3D_SDK_ZIP" -C "$DEVKITPRO" --strip-components 2
fi

WORK="$(mktemp -d "${TMPDIR:-/tmp}/drasticds-nx.XXXXXX")"
cleanup() {
  rm -rf "$WORK"
}
trap cleanup EXIT

ROMFS_STAGE="$WORK/romfs"
DFX_STAGE="$WORK/dfx"
mkdir -p "$ROMFS_STAGE" "$DFX_STAGE"
cp -f "$APP/launcher/romfs/logo.png" "$ROMFS_STAGE/logo.png"
cp -f "$APP/launcher/icon.jpg" "$ROMFS_STAGE/forwarder-icon.jpg"

echo "==== clean previous outputs ===="
make -C "$APP" clean >/dev/null
make -C "$APP/launcher" clean >/dev/null
make -C "$APP/launcher/fwd" clean >/dev/null

DEKO_DEPS="$BUILD_CACHE/deko-deps"
echo "==== native Deko3D LSFG dependencies ===="
cmake -S "$APP/source/deko_compiler" -B "$DEKO_DEPS" -G Ninja \
  -DCMAKE_TOOLCHAIN_FILE="$DEVKITPRO/cmake/Switch.cmake" -DCMAKE_BUILD_TYPE=Release
cmake --build "$DEKO_DEPS" --parallel "$JOBS"

# devkitPro's uam lacks the fixes of source/deko_compiler/uam.
echo "==== shader compiler for this PC ===="
UAM_BUILD="$BUILD_CACHE/uam-$(cat "$APP"/source/deko_compiler/uam/*.patch | sha256sum | cut -c1-8)"
bash "$APP/tools/build_uam.sh" "$DEKO_DEPS/_deps/dolphin_uam-src" "$UAM_BUILD"
UAM="$UAM_BUILD/uam"
if [[ -f "$UAM.exe" ]]; then UAM="$UAM.exe"; fi

echo "==== Drastic Android post-FX programs ===="
"$PYTHON3" "$APP/tools/build_dfx.py" \
  --source "$DFX_SOURCE" --output "$DFX_STAGE" --glslang "$GLSLANG"
"$PYTHON3" "$APP/tools/build_deko3d.py" \
  --source "$DFX_SOURCE" --output "$DFX_STAGE" --uam "$UAM"
"$PYTHON3" "$APP/tools/build_gpu3d.py" \
  --output "$DFX_STAGE/include/gpu3d_shaders.h" --glslang "$GLSLANG" --uam "$UAM"
"$PYTHON3" "$APP/tools/build_mako_post.py" \
  --output "$DFX_STAGE/include/mako_deko_shaders.h" --uam "$UAM"
dfx_args=(DFX_GENERATED="$DFX_STAGE")

DEPS_BUILD="$BUILD_CACHE/storage"
if [[ -f "$DEPS_BUILD/CMakeCache.txt" ]]; then
  if ! grep -q '^CMAKE_GENERATOR:INTERNAL=Ninja$' "$DEPS_BUILD/CMakeCache.txt" ||
     ! grep -Fqx "CMAKE_HOME_DIRECTORY:INTERNAL=$APP/launcher/dependencies" \
       "$DEPS_BUILD/CMakeCache.txt"; then
    cmake -E rm -rf "$DEPS_BUILD"
  fi
fi

echo "==== launcher storage dependencies ===="
deps_args=(
  -S "$APP/launcher/dependencies"
  -B "$DEPS_BUILD"
  -G Ninja
  -DCMAKE_TOOLCHAIN_FILE="$DEVKITPRO/cmake/Switch.cmake"
  -DCMAKE_BUILD_TYPE=Release
  -DCMAKE_INTERPROCEDURAL_OPTIMIZATION=ON
)
if [[ -n "${LIBSMB2_SOURCE:-}" ]]; then
  deps_args+=( -DFETCHCONTENT_SOURCE_DIR_LIBSMB2="$LIBSMB2_SOURCE" )
else
  deps_args+=( -DFETCHCONTENT_SOURCE_DIR_LIBSMB2= )
fi
if [[ -n "${LIBUSBHSFS_SOURCE:-}" ]]; then
  deps_args+=( -DFETCHCONTENT_SOURCE_DIR_LIBUSBHSFS="$LIBUSBHSFS_SOURCE" )
else
  deps_args+=( -DFETCHCONTENT_SOURCE_DIR_LIBUSBHSFS= )
fi
cmake "${deps_args[@]}"
cmake --build "$DEPS_BUILD" --parallel "$JOBS"

LIBSMB2_INCLUDE_DIR="${LIBSMB2_SOURCE:-$DEPS_BUILD/_deps/libsmb2-src}/include"
LIBUSBHSFS_INCLUDE_DIR="${LIBUSBHSFS_SOURCE:-$DEPS_BUILD/_deps/libusbhsfs-src}/include"
[[ -f "$LIBSMB2_INCLUDE_DIR/smb2/libsmb2.h" ]] || {
  echo "Missing libsmb2 headers: $LIBSMB2_INCLUDE_DIR" >&2
  exit 1
}
[[ -f "$LIBUSBHSFS_INCLUDE_DIR/usbhsfs.h" ]] || {
  echo "Missing libusbhsfs headers: $LIBUSBHSFS_INCLUDE_DIR" >&2
  exit 1
}
storage_include_args=(
  STORAGE_BUILD="$DEPS_BUILD"
  LIBSMB2_INCLUDE="$LIBSMB2_INCLUDE_DIR"
  LIBUSBHSFS_INCLUDE="$LIBUSBHSFS_INCLUDE_DIR"
)

echo "==== unified DraStic host: Deko3D + Vulkan + NVC0 + Zink ===="
make -C "$APP" -j"$JOBS" "${storage_include_args[@]}" \
  "${dfx_args[@]}" MESA_SDK="$MESA_SDK" DEKO_DEPS="$DEKO_DEPS"

echo "==== assemble temporary ROMFS ===="
mkdir -p "$ROMFS_STAGE/cores" "$ROMFS_STAGE/emu" "$ROMFS_STAGE/res"
cp -f "$CORE" "$ROMFS_STAGE/cores/libdrastic_arm64.so"
cp -f "$APP/DrasticDS_nx.nro" "$ROMFS_STAGE/emu/DrasticDS_nx.nro"
make -C "$APP" clean >/dev/null
"$PYTHON3" "$APP/tools/patch_game_database.py" \
  --input "$ASSETS/game_database.xml" \
  --output "$ROMFS_STAGE/res/game_database.xml"
cp -f "$BUNDLED_CHEAT_SOURCE" "$ROMFS_STAGE/res/usrcheat.dat"
mkdir -p "$ROMFS_STAGE/licenses/nds-i-cheat-databases" "$ROMFS_STAGE/licenses/rcheevos"
cp -f "$APP/third_party/rcheevos/LICENSE" "$ROMFS_STAGE/licenses/rcheevos/LICENSE"
cp -f "$BUNDLED_CHEAT_LICENSE/NOTICE.md" \
  "$ROMFS_STAGE/licenses/nds-i-cheat-databases/NOTICE.md"
cp -f "$BUNDLED_CHEAT_LICENSE/COPYING" \
  "$ROMFS_STAGE/licenses/nds-i-cheat-databases/COPYING"

echo "==== bundled custom shaders: $BUNDLED_SHADER_COUNT (OpenGL + Vulkan + Deko3D) ===="
mkdir -p "$ROMFS_STAGE/shaders"
cp -a "$BUNDLED_SHADER_SOURCE/." "$ROMFS_STAGE/shaders/"
mkdir -p "$ROMFS_STAGE/backgrounds/licenses/pocketarch"
cp -f "$APP/third_party/backgrounds/pngkey-ds/Nintendo-DS.png" "$ROMFS_STAGE/backgrounds/Nintendo DS.png"
cp -f "$APP/third_party/backgrounds/pngkey-ds/Nintendo-DS.png.layout" "$ROMFS_STAGE/backgrounds/Nintendo DS.png.layout"
cp -f "$APP/third_party/backgrounds/pngkey-ds/NOTICE.md" "$ROMFS_STAGE/backgrounds/licenses/PNGkey-DS-NOTICE.md"
mkdir -p "$ROMFS_STAGE/backgrounds/lnkd"
cp -f "$APP/third_party/backgrounds/lnkd/"*.png "$APP/third_party/backgrounds/lnkd/"*.layout "$ROMFS_STAGE/backgrounds/lnkd/"
cp -f "$APP/third_party/backgrounds/lnkd/NOTICE.md" "$ROMFS_STAGE/backgrounds/licenses/lnkd-NOTICE.md"
cp -f "$APP/third_party/backgrounds/NOTICE.md" "$ROMFS_STAGE/backgrounds/NOTICE.md"
cp -f "$APP/third_party/backgrounds/pocketarch/LICENSE" "$ROMFS_STAGE/backgrounds/licenses/pocketarch/LICENSE"
"$PYTHON3" "$APP/tools/compile_custom_shader.py" \
  "$ROMFS_STAGE/shaders" --glslang "$GLSLANG" --uam "$UAM"

echo "==== forwarder stub ===="
make -C "$APP/launcher/fwd" clean OUT="$ROMFS_STAGE/fwd" >/dev/null
make -C "$APP/launcher/fwd" -j"$JOBS" OUT="$ROMFS_STAGE/fwd"

echo "==== SDL2 launcher ===="
# devkitPro's SDL2 is built against stock switch-mesa 20.1.0, which a unified Mesa SDK installed over portlibs/switch
# replaces: the launcher links the package from the pacman cache instead.
MESA20_STAGE="$BUILD_CACHE/launcher_mesa20"
MESA20_ROOT="$MESA20_STAGE/opt/devkitpro/portlibs/switch"
MESA20_PACKAGE="${LAUNCHER_MESA20_PACKAGE:-}"
if [[ -z "$MESA20_PACKAGE" ]]; then
  shopt -s nullglob
  mesa20_packages=(/var/cache/pacman/pkg/switch-mesa-20.1.0-*.pkg.tar.zst)
  shopt -u nullglob
  if ((${#mesa20_packages[@]})); then
    MESA20_PACKAGE="${mesa20_packages[${#mesa20_packages[@]}-1]}"
  fi
fi
if [[ -n "$MESA20_PACKAGE" && -f "$MESA20_PACKAGE" ]]; then
  mkdir -p "$MESA20_STAGE"
  tar -xf "$MESA20_PACKAGE" -C "$MESA20_STAGE"
elif grep -q '^Version: 20\.1\.0' "$DEVKITPRO/portlibs/switch/lib/pkgconfig/glesv2.pc" 2>/dev/null; then
  MESA20_ROOT="$DEVKITPRO/portlibs/switch"
else
  echo "Stock switch-mesa 20.1.0 is required for the SDL launcher." >&2
  echo "Cache it with: dkp-pacman -Sw switch-mesa" >&2
  exit 1
fi
make -C "$APP/launcher" -j"$JOBS" "${storage_include_args[@]}" \
  ROMFS_DIR="$ROMFS_STAGE" LAUNCHER_MESA20_ROOT="$MESA20_ROOT"
mv -f "$APP/launcher/DrasticDS.nro" "$WORK/DrasticDS.nro"
make -C "$APP/launcher" clean >/dev/null
make -C "$APP/launcher/fwd" clean OUT="$ROMFS_STAGE/fwd" >/dev/null
mv -f "$WORK/DrasticDS.nro" "$APP/DrasticDS.nro"

trap - EXIT
rm -rf "$WORK"

echo
echo "Done. Copy this one file to the SD card:"
ls -la "$APP/DrasticDS.nro"
echo
echo "The launcher creates sdmc:/switch/drastic/, extracts one unified host on demand,"
echo "and selects Deko3D, Vulkan, native OpenGL or Zink at runtime."
