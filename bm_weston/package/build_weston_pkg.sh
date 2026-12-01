#!/bin/bash
# Build the self-contained sophon-weston package tree. Invoked by CMake
# (bm_weston/CMakeLists.txt) with all paths passed via env. Produces
# $WESTON_STAGE/opt/sophon/sophon-weston_$WESTON_VER ready for install()/CPack.
set -e

MESON=${MESON:-meson}
NINJA=${NINJA:-ninja}
SYSROOT=${SYSROOT:-$WESTON_SRC/../prebuilt/lib1131/weston}
LIBSRC=${LIBSRC:-$WESTON_SRC/../prebuilt/lib1131/weston}
PKGCFG=${PKGCFG:-$WESTON_SRC/../prebuilt/lib1131/pkgconfig/weston}
BMCV_DIR=${BMCV_DIR:-}
BMJPEG_DIR=${BMJPEG_DIR:-}
BMLIB_DIR=${BMLIB_DIR:-$LIBSRC}
# bmcv/bmlib headers are taken straight from the libsophav source tree (same as
# bm_gstreamer does), not vendored into prebuilt/: bmcv_api_ext_c.h lives in
# bmcv/include, bmlib_runtime.h in 3rdparty/libbmcv/include.
BMCV_INC=${BMCV_INC:-$WESTON_SRC/../libsophav/bmcv/include}
BMLIB_INC=${BMLIB_INC:-$WESTON_SRC/../libsophav/3rdparty/libbmcv/include}
PREFIX=/opt/sophon/sophon-weston_${WESTON_VER}
CROSS=${WESTON_BUILD}/cross-sophon.ini
NATIVE=${WESTON_BUILD}/native-sophon.ini

# link path: GUI sysroot first, then the fresh libsophav-built bmcv/bmjpeg and
# the pinned bmlib prebuilt (rpath-link lets the linker resolve their NEEDED).
# NOTE: ini arrays need one quoted element per flag — joining with spaces into a
# single element silently kills every -L for gcc.
EXTRA_LINK_DIRS=("${LIBSRC}" "${BMCV_DIR}" "${BMJPEG_DIR}" "${BMLIB_DIR}")
INI_LINK_ARGS=""
for d in "${EXTRA_LINK_DIRS[@]}"; do
    [ -n "$d" ] && INI_LINK_ARGS+="${INI_LINK_ARGS:+, }'-L$d', '-Wl,-rpath-link,$d'"
done

mkdir -p "${WESTON_BUILD}"
cat > "${CROSS}" <<EOF2
[binaries]
c = '${CC}'
cpp = '${CXX}'
ar = '${AR}'
strip = '${STRIP}'
pkgconfig = '${PKGCONFIG}'

[properties]
pkg_config_libdir = '${PKGCFG}'
needs_exe_wrapper = true

[built-in options]
c_args = ['-I${SYSROOT}/../../include/weston']
c_link_args = [${INI_LINK_ARGS}]

[host_machine]
system = 'linux'
cpu_family = 'aarch64'
cpu = 'aarch64'
endian = 'little'
EOF2

# Native file: build-machine tools are looked up with native: true (wayland-scanner), which
# ignores the cross file's properties, so the same .pc dir must be given to the build machine too.
cat > "${NATIVE}" <<EOF2
[binaries]
pkg-config = '${PKGCONFIG}'

[properties]
pkg_config_libdir = '${PKGCFG}'
EOF2

RECONF=""
[ -f "${WESTON_BUILD}/build.ninja" ] && RECONF="--reconfigure"

"${MESON}" setup "${WESTON_BUILD}" "${WESTON_SRC}" ${RECONF} --cross-file "${CROSS}" --native-file "${NATIVE}" \
  --prefix="${PREFIX}" --libdir=lib -Dbuildtype=release -Doptimization=3 -Dwerror=false \
    -Dbackend-drm=true -Dbackend-headless=true -Dbackend-vnc=false \
    -Dbackend-wayland=false -Dbackend-x11=false -Dbackend-rdp=false -Dbackend-pipewire=false \
    -Dbackend-drm-screencast-vaapi=false -Dsystemd=false -Dtest-junit-xml=false \
    -Dxwayland=false -Dremoting=false -Dpipewire=false \
    -Ddemo-clients=false -Dsimple-clients= -Dimage-jpeg=false -Dimage-webp=false \
    -Dtools=terminal \
    -Dsophon-incdir="${BMCV_INC},${BMLIB_INC}" -Dsophon-libdir="${BMLIB_DIR}" \
    -Dsophon-bmcv-dir="${BMCV_DIR}" -Dsophon-bmjpeg-dir="${BMJPEG_DIR}"

"${NINJA}" -C "${WESTON_BUILD}"
rm -rf "${WESTON_STAGE}"
DESTDIR="${WESTON_STAGE}" "${MESON}" install -C "${WESTON_BUILD}"

# board defaults: no-input config (this SoC has no /dev/input) + launcher
install -d "${WESTON_STAGE}${PREFIX}/share/weston"
install -m 644 "${WESTON_SRC}/package/weston.ini" \
    "${WESTON_STAGE}${PREFIX}/share/weston/weston.ini"
install -m 755 "${WESTON_SRC}/package/weston-run.sh" \
    "${WESTON_STAGE}${PREFIX}/bin/weston-run"

python3 "${WESTON_SRC}/package/bundle_rpath.py" \
    "${WESTON_STAGE}${PREFIX}" "${LIBSRC}" "${PATCHELF}" "${STRIP}"
echo "sophon-weston staged at ${WESTON_STAGE}${PREFIX}"
