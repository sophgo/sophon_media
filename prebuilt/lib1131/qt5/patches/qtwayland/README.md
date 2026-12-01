# qtwayland source changes for bm1688/a2 (chip 0x1686a200)

Our source-level modifications to **QtWayland 5.15.3** (`qt-everywhere-src-5.15.3`), kept as a
patch series so they survive outside the Qt build tree and can be rebuilt into
`libQt5WaylandClient.so`. They target the no-GPU sophon-weston (gl-renderer removed) on bm1688/a2.

**Status: built and verified on board (2026-11-23)** — the resulting
`libQt5WaylandClient.so.5.15.3` runs the sample with `frame margins L=3 T=30 R=3 B=3` (titlebar
restored), stable, all NEEDED deps present on the board. See the build recipe below.

## Layout

Patches are organised by module under `qt5/patches/` (so other modules can add their own later):

```
qt5/patches/
└── qtwayland/
    ├── 0001-supportsWindowDecoration-allow-without-buffer-integration.patch   # decoration gate
    ├── 0002-zerocopy-shm-backingstore-bmlib-device-buffer.patch               # zero-copy backing store
    └── README.md                                                              # this file
```

Apply against a pristine `qt-everywhere-src-5.15.3/qtwayland`:

    cd qt-everywhere-src-5.15.3
    git apply -p1 .../prebuilt/lib1131/qt5/patches/qtwayland/0001-*.patch
    git apply -p1 .../prebuilt/lib1131/qt5/patches/qtwayland/0002-*.patch

(both verified to apply cleanly with `git apply --check`).

## 0001 — window-decoration gate (`src/client/qwaylanddisplay.cpp`)

`QWaylandDisplay::supportsWindowDecoration()` originally required a client buffer integration
(EGL). With gl-renderer gone there is no EGL, so Qt drew no titlebar. The patch makes it return
true when there is **no** buffer integration (SHM-based bradient CSD needs no EGL). After this,
`clientBufferIntegration()` stays null → `hasCapability(OpenGL)` false → top-level widgets are not
routed to `createEglWindow`, so a plain `QWaylandShmWindow` is used and bradient paints the
titlebar.

## 0002 — zero-copy SHM backing store (`src/client/qwaylandshmbackingstore*`)

`QWaylandShmBuffer` allocates the Qt UI surface from a **bmlib vpp device buffer**
(`bm_image_create` + `bm_image_alloc_dev_mem(..., BMCV_HEAP1_ID)`), maps it to the CPU
(`bm_mem_mmap_device_mem`), and backs the `QImage` with that device memory. The `wl_shm` pool
carries the `bm_image_format_info_t` struct (device addresses), and the buffer is tagged
`info->plane_data[3].flags.rawflags = 0x1686a200` so sophon-weston's pixman renderer treats it
as a device buffer and composites it without a CPU copy (same idea as the dmabuf video path,
see skill `bm-weston`). This is the chip-magic "1686a200" change.

Build dependency: **libsophav** — header `bmcv_api_ext.h` and `libbmcv`/`libbmlib` at link time.
Upstream `client.pro` does not add these; add them (see recipe).

## Build recipe (verified 2026-11-23)

Toolchain = **arm-gnu-toolchain-11.3** (`aarch64-none-linux-gnu-g++`), sysroot = `/data/qt/qt-sys`,
Qt source = `/data/qt/qt-everywhere-src-5.15.3`. Apply both patches, then build only qtbase,
then qtwayland.

1. **mkspec** `qtbase/mkspecs/linux-aarch64-gnu-g++/qmake.conf` — the toolchain tuple is
   `aarch64-none-linux-gnu` but the Debian sysroot is multiarch `aarch64-linux-gnu`, so:
   - `QMAKE_INCDIR += /data/qt/qt-sys/usr/include/aarch64-linux-gnu`
   - `QMAKE_CXXFLAGS += -include limits -I/data/qt/qt-sys/usr/include/aarch64-linux-gnu`
     (`-include limits` fixes Qt 5.15.3 + gcc-11 `std::numeric_limits`; it must be in CXXFLAGS so
     the `.moc/moc_predefs.h` command also gets the `-I`, else `features.h`→`bits/wordsize.h` fails)
   - `QMAKE_LIBDIR += /data/qt/qt-sys/usr/lib/aarch64-linux-gnu`
   - dbus headers: `QMAKE_INCDIR += .../include/dbus-1.0 .../lib/dbus-1.0/include`
2. **sysroot tuple bridge** (make the multiarch dirs visible to the `aarch64-none-` toolchain):
   `ln -s aarch64-linux-gnu /data/qt/qt-sys/usr/lib/aarch64-none-linux-gnu` (needed for pkg-config;
   `lib`/`lib64` similarly).
3. **qtbase configure** (shadow build):
   `configure -prefix /data/qt/qt515-install -extprefix /data/qt/qt515-install \
    -xplatform linux-aarch64-gnu-g++ -sysroot /data/qt/qt-sys \
    -opensource -confirm-license -release -nomake examples -nomake tests \
    -opengl desktop -xkbcommon -no-xcb -fontconfig -system-freetype \
    -qt-zlib -qt-libpng -qt-libjpeg`  → `make -j && make install`
   - **`-opengl desktop`, not `es2`**: the board's QtGui is built with GL; a `-no-opengl` qtwayland
     crashes at runtime (config mismatch) and `es2` adds a `libGLESv2.so.2` dep the board lacks.
     `desktop` links `libGL.so.1`, which the board has.
   - `-extprefix` stops the prefix from nesting under the sysroot.
4. **qtwayland**: add bmcv to `qtwayland/src/client/client.pro`:
   ```
   LIBSOPHAV = <...>/sophon_media/libsophav
   INCLUDEPATH += $$LIBSOPHAV/install/include $$LIBSOPHAV/3rdparty/libbmcv/include
   LIBS += -L$$LIBSOPHAV/install/lib -lbmcv -L$$LIBSOPHAV/diag/boardlib -lbmlib
   QMAKE_LFLAGS += -Wl,-rpath-link,$$LIBSOPHAV/install/lib -Wl,-rpath-link,$$LIBSOPHAV/diag/boardlib
   ```
   then `mkdir qtwayland-build && cd qtwayland-build && \
     /data/qt/qt515-install/bin/qmake .../qtwayland/qtwayland.pro && make -j`
   → `lib/libQt5WaylandClient.so.5.15.3`.

## Runtime workaround (removed)

An earlier, no-rebuild workaround lived in `qt5/decoration-gate/` (a fake `wayland-egl` client
buffer integration plugin + `AA_ForceRasterWidgets`) — it opened the same gate at runtime. It has
been **deleted**: the canonical fix is this patch series, now built and verified.
