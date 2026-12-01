cmake_minimum_required(VERSION 3.16)
cmake_policy(SET CMP0046 NEW)

PROJECT(qt_dmabuf)

# Qt window (UI over wl_shm) + native dmabuf video subsurface on sophon-weston: qtdmabuf.cpp
# = synthetic bars (no VPU/stream); qtdmabuf_dec.cpp = H.264 -> VPU (libbmvd) -> RGB888.

set(WESTON_PREBUILT ${CMAKE_CURRENT_SOURCE_DIR}/../../prebuilt)
set(QT5_INC_DIR ${WESTON_PREBUILT}/include/qt5)
set(QT5_LIB_DIR ${WESTON_PREBUILT}/lib1131/qt5/qtlibs)
set(QT5_VER_DIR 5.15.3)

include_directories(
    ${CMAKE_CURRENT_BINARY_DIR}
    ${QT5_INC_DIR} ${QT5_INC_DIR}/QtCore ${QT5_INC_DIR}/QtGui ${QT5_INC_DIR}/QtWidgets
    ${QT5_INC_DIR}/QtCore/${QT5_VER_DIR} ${QT5_INC_DIR}/QtCore/${QT5_VER_DIR}/QtCore
    ${QT5_INC_DIR}/QtGui/${QT5_VER_DIR}  ${QT5_INC_DIR}/QtGui/${QT5_VER_DIR}/QtGui
    ${WESTON_PREBUILT}/include/weston
    ${WESTON_PREBUILT}/include/weston/libdrm
    ${CMAKE_CURRENT_SOURCE_DIR}/../../libsophav/bmcv/include
    ${CMAKE_CURRENT_SOURCE_DIR}/../../libsophav/3rdparty/libbmcv/include
    ${CMAKE_CURRENT_SOURCE_DIR}/../../libsophav/video/dec/inc)

link_directories(
    ${QT5_LIB_DIR}
    ${WESTON_PREBUILT}/lib1131/weston
    ${CMAKE_BINARY_DIR}/libsophav/bmcv
    ${CMAKE_BINARY_DIR}/libsophav/jpeg
    ${CMAKE_BINARY_DIR}/libsophav/video/dec
    # bmcv's interface deps pull in -lturbojpeg, so point at the jpeg-turbo dir as well
    ${CMAKE_CURRENT_SOURCE_DIR}/../../libsophav/3rdparty/libjpeg-turbo/lib/${PLATFORM})

# bmlib comes from libsophav 3rdparty (the same pin weston itself uses)
if("${GCC_VERSION}" STREQUAL "930")
    link_directories(${CMAKE_CURRENT_SOURCE_DIR}/../../libsophav/3rdparty/libbmcv/lib930/${PLATFORM})
else()
    link_directories(${CMAKE_CURRENT_SOURCE_DIR}/../../libsophav/3rdparty/libbmcv/lib1131/${PLATFORM})
endif()

# linux-dmabuf protocol: generated from the repo XML with the host wayland-scanner
set(DMABUF_XML ${WESTON_PREBUILT}/lib1131/weston/share/wayland-protocols/unstable/linux-dmabuf/linux-dmabuf-unstable-v1.xml)
add_custom_command(
    OUTPUT ${CMAKE_CURRENT_BINARY_DIR}/linux-dmabuf-unstable-v1-client-protocol.h
           ${CMAKE_CURRENT_BINARY_DIR}/linux-dmabuf-unstable-v1-protocol.c
    COMMAND ${WESTON_SAMPLE_WAYLAND_SCANNER} client-header ${DMABUF_XML}
            ${CMAKE_CURRENT_BINARY_DIR}/linux-dmabuf-unstable-v1-client-protocol.h
    COMMAND ${WESTON_SAMPLE_WAYLAND_SCANNER} private-code ${DMABUF_XML}
            ${CMAKE_CURRENT_BINARY_DIR}/linux-dmabuf-unstable-v1-protocol.c
    DEPENDS ${DMABUF_XML}
    COMMENT "wayland-scanner: linux-dmabuf-unstable-v1 (qt_dmabuf)")

set(PROTO_C ${CMAKE_CURRENT_BINARY_DIR}/linux-dmabuf-unstable-v1-protocol.c)
set(SYSTEM_LIB pthread stdc++ m)

add_executable(test_qt_dmabuf EXCLUDE_FROM_ALL qtdmabuf.cpp ${PROTO_C})
target_link_libraries(test_qt_dmabuf Qt5Widgets Qt5Gui Qt5Core wayland-client bmcv bmjpeg bmlib ${SYSTEM_LIB})

add_executable(test_qt_dmabuf_dec EXCLUDE_FROM_ALL qtdmabuf_dec.cpp ${PROTO_C})
target_link_libraries(test_qt_dmabuf_dec Qt5Widgets Qt5Gui Qt5Core wayland-client bmcv bmjpeg bmlib bmvd ${SYSTEM_LIB})

# Installed samples carry no rpath (the top level sets CMAKE_SKIP_INSTALL_RPATH) and the libs
# they NEED directly (libwayland-client) come from sophon-weston: run with LD_LIBRARY_PATH set.
foreach(t test_qt_dmabuf test_qt_dmabuf_dec)
    # PIE is mandatory: with a non-PIE executable &QTimer::timeout resolves to the local PLT,
    # which does not match the moc table ("signal not found in QTimer", timers never fire).

    # --allow-shlib-undefined: Qt/bmcv transitive deps (ICU/pcre2/harfbuzz/libGL) are resolved
    # at runtime by the board or by the sophon-weston/sophon-qt private dirs.
    set_target_properties(${t} PROPERTIES POSITION_INDEPENDENT_CODE TRUE)
    target_link_options(${t} PRIVATE -pie -Wl,--allow-shlib-undefined -Wl,--as-needed)
endforeach()

if(TARGET bmcv)
    add_dependencies(test_qt_dmabuf bmcv)
    add_dependencies(test_qt_dmabuf_dec bmcv)
endif()
if(TARGET bmvd)
    add_dependencies(test_qt_dmabuf_dec bmvd)
endif()
