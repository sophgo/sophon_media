# sophon-weston: Weston 12 with OpenGL removed (pixman + bmcv/TDE, RGB888
# scanout, zero-copy dmabuf import). Built out-of-tree with meson against the
# prebuilt/lib1131/weston cross sysroot, bundled self-contained (private GUI
# libs under its own lib/ with $ORIGIN rpath) and shipped as the sophon-weston
# deb component. Build-time deps: python3 on the build host; meson and patchelf come from
# prebuilt/lib1131, ninja from the build host.

set(WESTON_COMPONENT        sophon-weston)
set(WESTON_LOCATION_PREFIX  ${WESTON_COMPONENT}_${PROJECT_VERSION})
set(WESTON_SRC              ${CMAKE_CURRENT_SOURCE_DIR})
set(WESTON_BUILD            ${CMAKE_CURRENT_BINARY_DIR}/weston-build)
set(WESTON_STAGE            ${CMAKE_CURRENT_BINARY_DIR}/weston-stage)

find_program(MESON_EXE    meson)
find_program(NINJA_EXE    ninja)
find_program(PATCHELF_EXE patchelf)
find_program(PKGCONFIG_EXE NAMES pkg-config pkgconfig)
# report each missing tool by name: the warning is the only trace of a silently skipped deb
foreach(_tool MESON NINJA PATCHELF PKGCONFIG)
    if(NOT ${_tool}_EXE)
        message(WARNING "sophon-weston: ${_tool} not found on the build host; skipping weston (no deb).")
    endif()
endforeach()
if(NOT MESON_EXE OR NOT NINJA_EXE OR NOT PATCHELF_EXE OR NOT PKGCONFIG_EXE)
    return()
endif()

# strip/ar from the same toolchain as the C compiler (aarch64-none-linux-gnu-*)
get_filename_component(WESTON_TC_DIR ${CMAKE_C_COMPILER} DIRECTORY)
set(WESTON_STRIP ${WESTON_TC_DIR}/aarch64-none-linux-gnu-strip)
set(WESTON_AR    ${WESTON_TC_DIR}/aarch64-none-linux-gnu-ar)

# bmcv/bmjpeg come from the libsophav build tree (always fresh), bmlib from the
# libsophav 3rdparty prebuilt; weston links them at build time only (runtime
# resolves via the on-board libsophon package). Order the bmcv/bmjpeg targets
# first so their .so exist before the meson build greps for them.
if(NOT TARGET bmcv OR NOT TARGET bmjpeg)
    message(WARNING "sophon-weston: libsophav bmcv/bmjpeg targets missing; weston deb will be skipped.")
    return()
endif()
set(WESTON_BMCV_DIR ${LIBSOPHAV_OUT_PATH}/bmcv)
set(WESTON_BMJPEG_DIR ${LIBSOPHAV_OUT_PATH}/jpeg)
# bmlib stays a pinned prebuilt; pick the same GCC-versioned dir libsophav uses
if("${CMAKE_C_COMPILER}" MATCHES "aarch64-none-linux-gnu-gcc$")
    set(WESTON_BMCV_LIBVER lib1131)
else()
    set(WESTON_BMCV_LIBVER lib930)
endif()
set(WESTON_BMLIB_DIR ${WESTON_SRC}/../libsophav/3rdparty/libbmcv/${WESTON_BMCV_LIBVER}/${PLATFORM})

add_custom_target(bm_weston ALL
    COMMAND ${CMAKE_COMMAND} -E env
        WESTON_SRC=${WESTON_SRC}
        WESTON_BUILD=${WESTON_BUILD}
        WESTON_STAGE=${WESTON_STAGE}
        WESTON_VER=${PROJECT_VERSION}
        CC=${CMAKE_C_COMPILER}
        CXX=${CMAKE_CXX_COMPILER}
        AR=${WESTON_AR}
        STRIP=${WESTON_STRIP}
        PKGCONFIG=${PKGCONFIG_EXE}
        PATCHELF=${PATCHELF_EXE}
        MESON=${MESON_EXE}
        NINJA=${NINJA_EXE}
        SYSROOT=${WESTON_SRC}/../prebuilt/lib1131/weston
        BMCV_DIR=${WESTON_BMCV_DIR}
        BMJPEG_DIR=${WESTON_BMJPEG_DIR}
        BMLIB_DIR=${WESTON_BMLIB_DIR}
        BMCV_INC=${LIBSOPHAV_TOP}/bmcv/include
        BMLIB_INC=${LIBSOPHAV_TOP}/3rdparty/libbmcv/include
        bash ${WESTON_SRC}/package/build_weston_pkg.sh
    COMMENT "Building self-contained sophon-weston (meson + bundle + rpath)"
    VERBATIM)
add_dependencies(bm_weston bmcv bmjpeg)

# data: optional environment helper (mirrors sophon-opencv/gstreamer convention)
install(FILES ${CMAKE_CURRENT_SOURCE_DIR}/../cmake/debian_script/sophon-weston-autoconf.sh
    DESTINATION ${WESTON_LOCATION_PREFIX}/data
    COMPONENT ${WESTON_COMPONENT})

# the staged, bundled tree -> packaged under /opt/sophon/sophon-weston_<ver>
install(DIRECTORY ${WESTON_STAGE}/opt/sophon/${WESTON_LOCATION_PREFIX}/
    DESTINATION ${WESTON_LOCATION_PREFIX}
    COMPONENT ${WESTON_COMPONENT}
    USE_SOURCE_PERMISSIONS)
