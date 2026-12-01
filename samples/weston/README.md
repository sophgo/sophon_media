# Qt + dmabuf zero-copy sample

A Qt window (UI over wl_shm) with a native `zwp_linux_dmabuf_v1` subsurface for video, running on
sophon-weston: buffers are allocated from the vpp heap through bmlib and their fd is handed to weston for
zero copy.

| file | what it does |
|---|---|
| `qtdmabuf.cpp` | synthetic bars (`test_qt_dmabuf`): the program builds NV12 → `bmcv_image_vpp_convert` → RGB888 → weston. Needs no VPU/stream, so it verifies the dmabuf path quickly |
| `qtdmabuf_dec.cpp` | hardware decode (`test_qt_dmabuf_dec`): H.264 file → VPU (libbmvd) NV12 → `vpp_convert` scale → RGB888 → weston. **Must be stopped with SIGTERM** (see below) |

## Building

Same as the other samples: CMake targets `test_*` collected by `sophon_sample`, built only when
`ENABLE_WESTON` is on and the host has `wayland-scanner`:

```bash
cd <sophon_media>
cmake --build buildit --target test_qt_dmabuf test_qt_dmabuf_dec -- -j$(nproc)
bash build/build_cmake.sh            # or a full rebuild (includes --target sophon_sample) → debs
```
- Binaries go to the **sophon-sample** component's `<prefix>/bin/`; as usual the sources and
  `CMakeLists.template` are installed to `<prefix>/samples/weston/` so users can rebuild on the board.
- Qt 5.15.3 aarch64 headers/libs come from `prebuilt/include/qt5` and `prebuilt/lib1131/qt5/qtlibs`
  (**link time only**); at runtime the board's `sophon-qt` deb provides Qt (libs + plugins in
  `/usr/lib/aarch64-linux-gnu[/qt5/plugins]`, third-party libs in `/opt/sophon/sophon-qt_<ver>/lib`
  found via rpath — see the component in `prebuilt/lib1131/qt5/`) — not the distro `qtbase5`/
  `qtwayland5`, which conflict with it (deb Conflicts). bmcv/bmlib/bmjpeg/bmvd come from libsophav.
- `samples/CMakeLists.txt` applies `link_libraries(isp…)` to every sample of this directory when
  `ENABLE_ISP` is on, so this sample also needs the board's libisp family at runtime
  (`/opt/sophon/sophon-soc-libisp_1.0.0/lib`), same as the other samples.

Rebuild on the board (from the installed sources):
```bash
# (1) headers come from sophon-qt-dev (a bsp-debs deb, install it once)
sudo dpkg -i /path/to/sophon-media-soc-sophon-qt-dev_*.deb     # not distro qtbase5-dev (conflicts with sophon-qt)
# (2) build
cd /opt/sophon/sophon-sample-latest/samples/weston && mkdir -p build && cd build && cmake .. && make -j4
# (QT5_INC in the template already points at /opt/sophon/sophon-qt-latest/include/qt5)
```

## Running on the board

Needs root (`/dev/ion`, opened by bmlib) and weston's wayland socket:
```bash
sudo env XDG_RUNTIME_DIR=/run/user/0 WAYLAND_DISPLAY=wayland-1 QT_QPA_PLATFORM=wayland \
     XCURSOR_THEME=DMZ-White XCURSOR_PATH=/usr/share/icons XCURSOR_SIZE=24 \
     LD_LIBRARY_PATH=/opt/sophon/sophon-weston-latest/lib \
     /opt/sophon/sophon-sample-latest/bin/test_qt_dmabuf_dec [file.h264]
```
The decode sample reads `/data/test_pack_cvs20/elevator-30fps.h264` by default. Stop it with
`sudo pkill -TERM -x test_qt_dmabuf_dec` — **never `kill -9` a process that is decoding**: the driver
would block in `vdec_close` on a semaphore that is never posted and hold the vdec core until the
board is rebooted. (The bar sample does not use the VPU, kill it any way you like.)

## Things you have to know (pitfalls hit on the way)

- **Buffers are allocated from the vpp heap** (`bm_malloc_device_byte_heap(h, &mem, 1, bytes)`, i.e.
  `BMCV_HEAP1_ID`): heap 0 is the npu pool and trips the 2DE segment mismatch
  (`readaddr_h != cmdaddr_h` -> black screen). The fd for `zwp_linux_dmabuf` comes straight from the
  same bmlib allocation (`mem.u.device.dmabuf_fd`); weston's `bm_mem_from_device(fd)` treats it as a
  device address, so GBM/Mesa fds still show garbage and flood 2de errors.
- After attaching the subsurface you **must call `wl_subsurface_set_desync`**, otherwise the video
  freezes whenever the Qt window stops repainting.
- Offset the subsurface coordinates by the Qt window decoration margins:
  `win.windowHandle()->frameMargins()` (CSD measured `L=3 T=30 R=3 B=3`). At `(0,0)` it covers the
  titlebar; if the window gets dragged under the panel, move it back with `Super + left button`
  anywhere in the window.
- weston has to accept `DRM_FORMAT_RGB888` dmabufs (`pixman_dmabuf_formats[]` /
  `pixman_dmabuf_bm_format()` in `libweston/pixman-renderer.c`), otherwise the RGB888 buffer a client
  attaches is rejected.
- **Must be built PIE** (this directory's CMakeLists adds `POSITION_INDEPENDENT_CODE` + `-pie`): the
  board Qt is a Debian `--enable-default-pie` build while the cross toolchain defaults to non-PIE.
  In a non-PIE executable `&QTimer::timeout` resolves to the local PLT, which does not match the
  address in the moc table → `QObject::connect: signal not found in QTimer` and timers never fire.
  That shows up as no `[disp]` lines and nothing repainting; worse, the sample only checks the exit
  flag in a timer, so even **SIGTERM cannot stop it** and only `kill -9` is left — which hits the
  VPU pitfall above.
- `-Wl,--allow-shlib-undefined`: Qt/bmcv transitive deps (ICU/pcre2/harfbuzz/libGL) are resolved at
  runtime by the board or by the sophon-weston/sophon-qt private dirs, so ld must not insist on
  finding them at link time.
- No visible mouse cursor = the board has no cursor theme (copy one to `/usr/share/icons/` and start
  the app with `XCURSOR_THEME=...`).
