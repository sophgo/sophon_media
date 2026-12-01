#!/bin/bash
# Patch the rpath of the sophon-qt install tree (component: prebuilt/lib1131/qt5/CMakeLists.txt).

# usage: patch_rpath.sh <patchelf> <DESTDIR> <rpath value> [weston private lib dir]; the
#   private dir is found by the script (CPack relocates, a bare install keeps the prefix).
set -e
PATCHELF=${1:-patchelf}
STAGE=${2:-}
RPATH_VAL=${3:-}
WESTON_LIB=${4:-}
if [ -z "${STAGE}" ] || [ -z "${RPATH_VAL}" ]; then
    echo "usage: $0 <patchelf> <DESTDIR> <rpath value>" >&2
    exit 2
fi

QTLIB="${STAGE}/usr/lib/aarch64-linux-gnu"
QTPLUG="${QTLIB}/qt5/plugins"
PRIVDIR=$(find "${STAGE}" -maxdepth 12 -type d -name 'sophon-qt_*' 2>/dev/null | head -1)
if [ -n "${PRIVDIR}" ] && [ -d "${PRIVDIR}/lib" ]; then
    PRIVDIR="${PRIVDIR}/lib"
fi
echo "sophon-qt: stage=${STAGE} rpath=${RPATH_VAL} priv=${PRIVDIR:-not found}"

n_qt=0
n_tp=0
# Qt libs + QPA/integration plugins: point at the private dir (they need ICU/harfbuzz/...)
for f in "${QTLIB}"/libQt5*.so.*.* "${QTPLUG}"/*/*.so; do
    [ -f "${f}" ] || continue
    [ -L "${f}" ] && continue          # real files only; symlinks point at them and inherit the rpath
    "${PATCHELF}" --set-rpath "${RPATH_VAL}${WESTON_LIB:+:${WESTON_LIB}}" "${f}"
    n_qt=$((n_qt + 1))
done
# third-party: $ORIGIN so they find each other (no ld.so.conf, no shadowing of system libs)
for f in "${PRIVDIR}"/*; do
    [ -f "${f}" ] || continue
    [ -L "${f}" ] && continue
    "${PATCHELF}" --set-rpath "\$ORIGIN${WESTON_LIB:+:${WESTON_LIB}}" "${f}"
    n_tp=$((n_tp + 1))
done

# libQt5WaylandClient carries an empty NEEDED (libGLESv2.so.2): qmake linked -lGLESv2 but
# the lib has no GL/EGL undefined symbol (0 found). Dropped here so a re-vendor keeps it.
for f in "${QTLIB}"/libQt5WaylandClient.so.*; do
    [ -f "${f}" ] || continue
    [ -L "${f}" ] && continue
    case "$("${PATCHELF}" --print-needed "${f}" 2>/dev/null)" in
        *libGLESv2.so.2*) "${PATCHELF}" --remove-needed libGLESv2.so.2 "${f}" && echo "sophon-qt: dropped the empty NEEDED libGLESv2.so.2 of $(basename ${f})";;
    esac
done

if [ "${n_qt}" = 0 ] || [ "${n_tp}" = 0 ]; then
    echo "sophon-qt: rpath patch failed (Qt ${n_qt} / third-party ${n_tp}); check ${QTLIB} and ${PRIVDIR}" >&2
    exit 1
fi
echo "sophon-qt: patched ${n_qt} Qt/plugin files -> ${RPATH_VAL}${WESTON_LIB:+:${WESTON_LIB}}, ${n_tp} private libs -> \$ORIGIN${WESTON_LIB:+:${WESTON_LIB}}"
