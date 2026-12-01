// Qt window (UI over wl_shm) + native dmabuf RGB subsurface: weston only takes packed
// 32-bit RGB, so NV12 -> RGB is done here with bmcv (NV12 in the vpp heap -> RGB, both bmlib).
#include <QApplication>
#include <QWidget>
#include <QLabel>
#include <QTimer>
#include <QWindow>
#include <QGuiApplication>
#include <qpa/qplatformnativeinterface.h>

#include <cstdio>
#include <cstring>
#include <cstdint>
#include <wayland-client.h>
#include <drm_fourcc.h>
#include "linux-dmabuf-unstable-v1-client-protocol.h"
#include "bmcv_api_ext_c.h"
#include "bmlib_runtime.h"

static wl_display *g_dpy; static wl_registry *g_reg;
static struct wl_event_queue *g_queue;
static wl_compositor *g_comp; static wl_subcompositor *g_subc;
static zwp_linux_dmabuf_v1 *g_dmabuf;

static void reg_global(void *, wl_registry *r, uint32_t name, const char *iface, uint32_t ver)
{
	if (!strcmp(iface, wl_compositor_interface.name))
		g_comp = (wl_compositor *)wl_registry_bind(r, name, &wl_compositor_interface, ver < 4 ? ver : 4);
	else if (!strcmp(iface, wl_subcompositor_interface.name))
		g_subc = (wl_subcompositor *)wl_registry_bind(r, name, &wl_subcompositor_interface, 1);
	else if (!strcmp(iface, zwp_linux_dmabuf_v1_interface.name))
		g_dmabuf = (zwp_linux_dmabuf_v1 *)wl_registry_bind(r, name, &zwp_linux_dmabuf_v1_interface, ver < 3 ? ver : 3);
}
static void reg_remove(void *, wl_registry *, uint32_t) {}
static const wl_registry_listener reg_listener = { reg_global, reg_remove };
static void params_failed(void *, zwp_linux_buffer_params_v1 *)
{ printf("[dmabuf] params FAILED\n"); fflush(stdout); }
static void params_created(void *, zwp_linux_buffer_params_v1 *, wl_buffer *) {}
static const zwp_linux_buffer_params_v1_listener params_listener = { params_created, params_failed };
static void buf_release(void *, wl_buffer *) {}
static const wl_buffer_listener buf_listener = { buf_release };

struct Frame {
	uint8_t *nv12_map;                        /* CPU writes NV12, so only that one is mapped */
	bm_device_mem_t nv12_mem, rgb_mem;
	bm_image nv12_img, rgb_img; wl_buffer *wlb;
};

static const uint8_t BAR_Y[8] = {235,210,170,145,106, 81, 41, 16};
static const uint8_t BAR_U[8] = {128, 16,166, 54,202, 90,240,128};
static const uint8_t BAR_V[8] = {128,146, 16, 34,222,240,110,128};

/* bmlib device memory from the vpp heap (1). Heap 0 is the npu pool and trips the 2DE
 * address mismatch (readaddr_h != cmdaddr_h) for pixel buffers, so always ask for heap 1. */
static int alloc_vpp(bm_handle_t h, uint64_t bytes, bm_device_mem_t *mem, uint8_t **map)
{
	if (bm_malloc_device_byte_heap(h, mem, 1, bytes) != BM_SUCCESS) {
		printf("!! bm_malloc_device_byte_heap(%llu) failed\n", (unsigned long long)bytes);
		return -1;
	}
	if (map) {
		unsigned long long v = 0;
		if (bm_mem_mmap_device_mem(h, mem, &v) != BM_SUCCESS) { printf("!! bm_mem_mmap_device_mem failed\n"); return -1; }
		*map = (uint8_t *)v;
	}
	return 0;
}

int main(int argc, char **argv)
{
	setvbuf(stdout, NULL, _IONBF, 0);
	QApplication app(argc, argv);
	QWidget win;
	win.setWindowTitle("A-demo(C): Qt UI + dmabuf RGB (bmcv vpp_convert on decode side)");
	win.resize(960, 540);
	QLabel *lbl = new QLabel("Qt=wl_shm | NV12 -bmcv_vpp_convert-> RGB -> weston zero-copy", &win);
	lbl->setStyleSheet("color:white;background:rgba(0,0,0,150);font-size:16px;padding:6px;");
	lbl->move(16, 16); lbl->adjustSize();
	win.show(); app.processEvents();

	bm_handle_t handle = NULL;
	if (bm_dev_request(&handle, 0) != BM_SUCCESS) { printf("!! bm_dev_request failed\n"); return 1; }

	QPlatformNativeInterface *ni = QGuiApplication::platformNativeInterface();
	g_dpy = (wl_display *)ni->nativeResourceForIntegration("display");
	if (!g_dpy) g_dpy = (wl_display *)ni->nativeResourceForIntegration("wl_display");
	wl_surface *qsurf = (wl_surface *)ni->nativeResourceForWindow("surface", win.windowHandle());
	if (!qsurf) qsurf = (wl_surface *)ni->nativeResourceForWindow("wl_surface", win.windowHandle());
	if (!g_dpy || !qsurf) { printf("!! no Qt wl_display/surface\n"); return 1; }

	g_reg = wl_display_get_registry(g_dpy);
	g_queue = wl_display_create_queue(g_dpy);
	wl_proxy_set_queue((struct wl_proxy *)g_reg, g_queue);
	wl_registry_add_listener(g_reg, &reg_listener, nullptr);
	/* private queue roundtrip: dispatch only our own events, never Qt pending ones */
	wl_display_roundtrip_queue(g_dpy, g_queue);
	printf("globals: comp=%p subc=%p dmabuf=%p\n", (void *)g_comp, (void *)g_subc, (void *)g_dmabuf);
	if (!g_comp || !g_subc || !g_dmabuf) return 1;

	const int W = 640, H = 360, N = 3;
	const int NV12_STRIDE = W, RGB_STRIDE = W * 3;
	const uint64_t NV12_BYTES = (uint64_t)NV12_STRIDE * H * 3 / 2;
	const uint64_t RGB_BYTES = (uint64_t)RGB_STRIDE * H;
	struct Frame fr[N]; memset(fr, 0, sizeof(fr));
	for (int i = 0; i < N; i++) {
		if (alloc_vpp(handle, NV12_BYTES, &fr[i].nv12_mem, &fr[i].nv12_map)) return 1;  /* NV12 input */
		if (alloc_vpp(handle, RGB_BYTES, &fr[i].rgb_mem, NULL)) return 1;               /* RGB for weston */
		uint64_t np = fr[i].nv12_mem.u.device.device_addr, rp = fr[i].rgb_mem.u.device.device_addr;
		int rfd = fr[i].rgb_mem.u.device.dmabuf_fd;
		int nvs[2] = { NV12_STRIDE, NV12_STRIDE }, rgs[1] = { RGB_STRIDE };
		bm_status_t c1 = bm_image_create(handle, H, W, FORMAT_NV12, DATA_TYPE_EXT_1N_BYTE, &fr[i].nv12_img, nvs);
		bm_status_t c2 = bm_image_create(handle, H, W, FORMAT_RGB_PACKED, DATA_TYPE_EXT_1N_BYTE, &fr[i].rgb_img, rgs);
		/* NV12 has 2 planes (Y/UV): one mem each, UV right after Y (views into the same buffer) */
		bm_device_mem_t nm[2], rm[1];
		nm[0] = bm_mem_from_device(np, (uint64_t)NV12_STRIDE * H);
		nm[1] = bm_mem_from_device(np + (uint64_t)NV12_STRIDE * H, (uint64_t)NV12_STRIDE * H / 2);
		rm[0] = fr[i].rgb_mem;
		bm_status_t a1 = bm_image_attach(fr[i].nv12_img, nm);
		bm_status_t a2 = bm_image_attach(fr[i].rgb_img, rm);
		/* addr is nm[0] from the attach above, so reuse it; never read it back with
		 * bm_image_get_device_mem - it writes one mem per plane, a single one overflows the stack. */
		printf("  create=%d/%d attach=%d/%d nv12_mem.addr=0x%llx (np=0x%llx)\n",
		       c1, c2, a1, a2, (unsigned long long)nm[0].u.device.device_addr, (unsigned long long)np);
		struct zwp_linux_buffer_params_v1 *p = zwp_linux_dmabuf_v1_create_params(g_dmabuf);
		zwp_linux_buffer_params_v1_add_listener(p, &params_listener, nullptr);
		zwp_linux_buffer_params_v1_add(p, rfd, 0, 0, RGB_STRIDE,
			(uint32_t)(DRM_FORMAT_MOD_LINEAR >> 32), (uint32_t)DRM_FORMAT_MOD_LINEAR);
		fr[i].wlb = zwp_linux_buffer_params_v1_create_immed(p, W, H, DRM_FORMAT_RGB888, 0);
		wl_buffer_add_listener(fr[i].wlb, &buf_listener, nullptr);
		printf("frame[%d] NV12(paddr=0x%llx) RGB(fd=%d paddr=0x%llx)\n",
		       i, (unsigned long long)np, rfd, (unsigned long long)rp);
	}

	wl_surface *vs = wl_compositor_create_surface(g_comp);
	wl_subsurface *sub = wl_subcompositor_get_subsurface(g_subc, vs, qsurf);
	wl_subsurface_set_position(sub, 160, 120);
	wl_subsurface_set_desync(sub);

	int idx = 0; unsigned frame_no = 0;
	QTimer t;
	QObject::connect(&t, &QTimer::timeout, [&]() {
		struct Frame *f = &fr[idx % N]; idx++;
		int shift = frame_no / 30;
		/* 1) build NV12 (mimics the VDEC output) */
		{
			uint8_t *Y = (uint8_t *)f->nv12_map, *UV = Y + (uint64_t)NV12_STRIDE * H;
			for (uint32_t y = 0; y < (uint32_t)H; y++)
				for (uint32_t x = 0; x < (uint32_t)W; x++)
					Y[(uint64_t)y * NV12_STRIDE + x] = BAR_Y[((x / (W / 8)) + shift) & 7];
			for (uint32_t cy = 0; cy < (uint32_t)H / 2; cy++)
				for (uint32_t cx = 0; cx < (uint32_t)W / 2; cx++) {
					int bar = ((cx / (W / 16)) + shift) & 7;
					UV[(uint64_t)cy * NV12_STRIDE + cx * 2]     = BAR_U[bar];
					UV[(uint64_t)cy * NV12_STRIDE + cx * 2 + 1] = BAR_V[bar];
				}
		}
		/* 2) CPU wrote NV12: flush it so the VPSS sees the data, then convert to RGB888 */
		bm_mem_flush_device_mem(handle, &f->nv12_mem);
		bmcv_image_vpp_convert(handle, 1, f->nv12_img, &f->rgb_img, NULL, BMCV_INTER_LINEAR);
		/* 3) put the RGB fd on screen with zero copy */
		wl_surface_attach(vs, f->wlb, 0, 0);
		wl_surface_damage(vs, 0, 0, W, H);
		wl_surface_commit(vs);
		wl_display_flush(g_dpy);
		if ((frame_no % 60) == 0) { printf("[cvt] frame %u\n", frame_no); fflush(stdout); }
		frame_no++;
	});
	t.start(16);

	return app.exec();
}
