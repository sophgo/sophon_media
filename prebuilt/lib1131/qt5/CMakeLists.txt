# sophon-qt: Qt 5.15.3 runtime, replacing the image-built qt5.15.3-base (Maintainer: sophgo,
# 2023, no wayland QPA). The material here is the very build the samples link against.

# Layout matches the deb: Qt libs + QPA plugins on the standard path (SophUI hardcodes the
# plugin path there), third-party libs in /opt/sophon/sophon-qt_<ver>/lib via rpath, no ld.so.conf.
set(QT_COMPONENT        sophon-qt)
set(QT_LOCATION_PREFIX  ${QT_COMPONENT}_${PROJECT_VERSION})
set(QT_RT               ${CMAKE_CURRENT_SOURCE_DIR})
# the packaging prefix is only defined later (MW_linux_packages.cmake), so hardcode it here
set(QT_LIB_INSTALL      /opt/sophon/${QT_LOCATION_PREFIX}/lib)

# patchelf is not installed on the build host: found under prebuilt/lib1131 (CMAKE_PROGRAM_PATH).
find_program(PATCHELF_EXE patchelf)
if(NOT PATCHELF_EXE)
    message(WARNING "sophon-qt: need patchelf on the build host; skipping sophon-qt (no deb).")
    return()
endif()
if(NOT EXISTS ${QT_RT}/qtlibs/libQt5Core.so.5)
    message(WARNING "sophon-qt: ${QT_RT} material missing; skipping sophon-qt (no deb).")
    return()
endif()

# An absolute DESTINATION only lands correctly inside a DESTDIR tree (deb pass sets it, the TGZ
# pass does not and would write to the build machine's real /usr/lib): gate both on DESTDIR.
install(CODE "
    if(\"\$ENV{DESTDIR}\" STREQUAL \"\")
        message(STATUS \"sophon-qt: no DESTDIR (TGZ pass), skipping the /usr/lib install\")
    else()
        file(INSTALL DESTINATION \"/usr/lib/aarch64-linux-gnu/\" TYPE DIRECTORY FILES \"${QT_RT}/qtlibs/\")
        file(INSTALL DESTINATION \"/usr/lib/aarch64-linux-gnu/qt5/plugins/\" TYPE DIRECTORY FILES \"${QT_RT}/plugins/\")
    endif()
" COMPONENT ${QT_COMPONENT})
# Runtime third-party libs, classified in qt5-runtime.list from the NEEDED closure of the Qt
# libs + plugins: [system] -> Depends, [weston] (sophon-weston) -> RPATH, [qt] -> shipped here.
set(QT_WS_SYSROOT ${CMAKE_CURRENT_SOURCE_DIR}/../weston)
set(QT_LIST      ${CMAKE_CURRENT_SOURCE_DIR}/qt5-runtime.list)
if(NOT EXISTS ${QT_LIST})
    message(FATAL_ERROR "sophon-qt: missing ${QT_LIST}")
endif()
file(STRINGS ${QT_LIST} _qt_lines)
set(_qt_files "")
foreach(_l IN LISTS _qt_lines)
    if(_l MATCHES "^qt[ \t]+([^ \t]+)[ \t]+([^ \t]+)")
        list(APPEND _qt_files ${QT_WS_SYSROOT}/${CMAKE_MATCH_1} ${QT_WS_SYSROOT}/${CMAKE_MATCH_2})
    endif()
endforeach()
list(REMOVE_DUPLICATES _qt_files)
list(LENGTH _qt_files _qt_n)
if(_qt_n LESS 20)
    message(FATAL_ERROR "sophon-qt: ${QT_LIST} is malformed (got only ${_qt_n} files)")
endif()
install(FILES ${_qt_files}
    DESTINATION ${QT_LOCATION_PREFIX}/lib
    COMPONENT ${QT_COMPONENT})

# dev component: headers only, under the main prefix (same as the ffmpeg/opencv -dev debs);
# shipped in bsp-debs, not in the image (conflicts with qtbase5-dev, see the deb Conflicts).
set(QT_DEV_COMPONENT  sophon-qt-dev)
# [weston] group: Qt libs, plugins and private libs all get its private lib dir in RPATH
set(QT_WESTON_LIB    /opt/sophon/sophon-weston-latest/lib)
set(QT_HEADERS        ${CMAKE_CURRENT_SOURCE_DIR}/../../include/qt5)
if(EXISTS ${QT_HEADERS}/QtCore/qglobal.h)
    install(DIRECTORY ${QT_HEADERS}/
        DESTINATION ${QT_LOCATION_PREFIX}/include/qt5
        COMPONENT ${QT_DEV_COMPONENT})
else()
    message(WARNING "sophon-qt: ${QT_HEADERS} missing; not building sophon-qt-dev (headers)")
endif()

# Patching rpath has to happen in the install tree (keep the source material untouched), hence
# install(CODE); the script finds the private dir itself (CPack relocates, bare install does not).
install(CODE "
    if(NOT \"\$ENV{DESTDIR}\" STREQUAL \"\")
    execute_process(COMMAND bash \"${CMAKE_CURRENT_SOURCE_DIR}/patch_rpath.sh\"
                            \"${PATCHELF_EXE}\" \"\$ENV{DESTDIR}\" \"${QT_LIB_INSTALL}\" \"${QT_WESTON_LIB}\"
                    RESULT_VARIABLE _qt_rc)
    if(NOT _qt_rc EQUAL 0)
        message(FATAL_ERROR \"sophon-qt: patch_rpath.sh failed (rc=\${_qt_rc})\")
    endif()
    endif()
"
    COMPONENT ${QT_COMPONENT})
