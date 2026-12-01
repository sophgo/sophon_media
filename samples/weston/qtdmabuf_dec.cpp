// Qt window (UI over wl_shm) + native dmabuf RGB subsurface, with hardware decode:
// H.264 file --VPU (libbmvd)--> NV12 (device mem) --vpp_convert--> RGB888 (vpp heap) --fd--> weston.
#include <QApplication>
#include <QWidget>
#include <QLabel>
#include <QTimer>
#include <QEvent>
#include <QPalette>
#include <QMargins>
#include <QWindow>
#include <QGuiApplication>
#include <qpa/qplatformnativeinterface.h>

#include <cstdio>
#include <cstring>
#include <cstdint>
#include <cstdlib>
#include <atomic>
#include <thread>
#include <mutex>
#include <functional>
#include <ctime>
#include <csignal>
#include <unistd.h>
#include <sys/select.h>
#include <wayland-client.h>
#include <drm_fourcc.h>
#include "linux-dmabuf-unstable-v1-client-protocol.h"
#include "bmcv_api_ext_c.h"
#include "bmlib_runtime.h"
extern "C" {
#include "bm_vpudec_interface.h"
}

static wl_display *g_dpy;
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

/* display side: N RGB888 buffers (vpp heap) for weston zero copy; the size follows the window */
#define N 3
static int g_ow = 640, g_oh = 360;        /* current video size (aligned) */
static std::mutex g_mtx;                   /* guards g_rgb / g_ow / g_oh / g_ready / g_widx */
static int g_widx = 0;                     /* index last written */

struct RgbBuf {
	bm_device_mem_t mem;
	bm_image img; bool created; wl_buffer *wlb;
};
static RgbBuf g_rgb[N];
static bm_handle_t g_handle = NULL;
static std::atomic<int> g_ready{-1};      /* index of the newest decoded RGB buffer */
static std::atomic<bool> g_stop{false};
static std::atomic<unsigned> g_frames{0};

/* (re)allocate N RGB888 buffers on the vpp heap (1) + wl_buffer; caller holds g_mtx.
 * Heap 0 is the npu pool and trips the 2DE address mismatch (readaddr_h != cmdaddr_h). */
static bool alloc_buffers(int w, int h)
{
	int stride = w * 3;
	uint64_t bytes = (uint64_t)stride * h;
	int rgs[1] = { stride };
	for (int i = 0; i < N; i++) {
		if (bm_malloc_device_byte_heap(g_handle, &g_rgb[i].mem, 1, bytes) != BM_SUCCESS) {
			printf("!! bm_malloc_device_byte_heap(%llu) failed\n", (unsigned long long)bytes);
			return false;
		}
		bm_image_create(g_handle, h, w, FORMAT_RGB_PACKED, DATA_TYPE_EXT_1N_BYTE, &g_rgb[i].img, rgs);
		bm_device_mem_t rm[1] = { g_rgb[i].mem };
		bm_image_attach(g_rgb[i].img, rm);
		g_rgb[i].created = true;
		struct zwp_linux_buffer_params_v1 *p = zwp_linux_dmabuf_v1_create_params(g_dmabuf);
		zwp_linux_buffer_params_v1_add_listener(p, &params_listener, nullptr);
		zwp_linux_buffer_params_v1_add(p, g_rgb[i].mem.u.device.dmabuf_fd, 0, 0, stride,
			(uint32_t)(DRM_FORMAT_MOD_LINEAR >> 32), (uint32_t)DRM_FORMAT_MOD_LINEAR);
		g_rgb[i].wlb = zwp_linux_buffer_params_v1_create_immed(p, w, h, DRM_FORMAT_RGB888, 0);
		wl_buffer_add_listener(g_rgb[i].wlb, &buf_listener, nullptr);
	}
	g_ow = w; g_oh = h; g_widx = 0; g_ready.store(-1);
	return true;
}

/* free the N buffers; caller holds g_mtx (main thread). weston dup'ed the fd on import, so
 * bm_free_device closing ours does not drop the memory while it is still on screen. */
static void free_buffers(void)
{
	for (int i = 0; i < N; i++) {
		if (g_rgb[i].wlb) { wl_buffer_destroy(g_rgb[i].wlb); g_rgb[i].wlb = NULL; }
		if (g_rgb[i].created) { bm_image_destroy(&g_rgb[i].img); g_rgb[i].created = false; }
		if (g_rgb[i].mem.u.device.device_addr) {
			bm_free_device(g_handle, g_rgb[i].mem);
			g_rgb[i].mem = bm_mem_null();
		}
	}
}

/* wrap a decoded NV12 frame (device mem, its own stride) in a read-only bm_image, no copy */
static bool wrap_nv12(bm_handle_t h, BMVidFrame *in, bm_image *out)
{
	if (!in->buf[4] || !in->buf[5] || !in->stride[4] || !in->stride[5]) return false;
	int stride[2] = { in->stride[4], in->stride[5] };
	if (bm_image_create(h, in->height, in->width, FORMAT_NV12, DATA_TYPE_EXT_1N_BYTE, out, stride) != BM_SUCCESS)
		return false;
	bm_device_mem_t m[2];
	int ysz = in->height * stride[0];
	m[0] = bm_mem_from_device((unsigned long long)in->buf[4], ysz);        /* Y  */
	m[1] = bm_mem_from_device((unsigned long long)in->buf[5], ysz / 2);    /* UV */
	bm_image_attach(*out, m);
	return true;
}

/* throttle to ~FPS, otherwise hardware decode runs far ahead and looks like fast-forward */
#define FPS 30
static double now_sec(void) { struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts); return ts.tv_sec + ts.tv_nsec / 1e9; }

/* frame callback: fires once weston actually composes the video subsurface; the display loop
 * reads g_presented to stop nudging the parent (see main). */
static std::atomic<bool> g_presented{false};
static void frame_first_present(void *, struct wl_callback *cb, uint32_t)
{
	g_presented.store(true);
	wl_callback_destroy(cb);
}
static const struct wl_callback_listener frame_first_listener = { frame_first_present };

/* drain ready decoder output: NV12 -> VPP scale -> rotating RGB ion buffer -> publish index */
static void drain_outputs(bm_handle_t handle, BMVidCodHandle dec, BMVidFrame *fr)
{
	static double t0 = 0; static long n = 0;   /* throttle state across calls */
	while ((int)bmvpu_dec_get_output(dec, fr) == BM_SUCCESS) {
		bm_image nv12;
		bool ok = false;
		if (wrap_nv12(handle, fr, &nv12)) {
			{
				/* hold the buffer: excludes resize re-alloc and main-thread display; size = current g_ow/g_oh */
				std::lock_guard<std::mutex> lk(g_mtx);
				int w = (g_widx + 1) % N;   /* never write the buffer being displayed */
				bmcv_rect_t rect = { 0, 0, (unsigned int)fr->width, (unsigned int)fr->height };
				if (bmcv_image_vpp_convert(handle, 1, nv12, &g_rgb[w].img, &rect, BMCV_INTER_LINEAR) == BM_SUCCESS) {
					g_widx = w;
					g_ready.store(w);
					g_frames.fetch_add(1);
					ok = true;
				}
			}
			bm_image_destroy(&nv12);
		}
		if (ok) {
			/* throttle outside the lock so resize/display are not stalled: frame n is due at
			 * t0 + n/FPS; on g_stop drain the left-over frames at full speed. */
			if (!g_stop.load()) {
				if (t0 == 0) t0 = now_sec();
				double target = t0 + (double)n / FPS, d = target - now_sec();
				if (d > 0 && d < 1.0) usleep((useconds_t)(d * 1e6));
			}
			n++;
		}
		bmvpu_dec_clear_output(dec, fr);
	}
}

/* drain thread: get_output -> VPP to RGB -> publish index, concurrent with feeding/flush.
 * dec_flush() waits for the output to be consumed, so flush and drain need separate threads. */
static std::atomic<bool> g_drain_stop{false};
static void drain_thread(bm_handle_t handle, BMVidCodHandle dec)
{
	BMVidFrame fr; memset(&fr, 0, sizeof(fr));
	int devfd = bmvpu_dec_get_device_fd(dec);
	while (!g_drain_stop.load()) {
		struct timeval tv = { 0, 5000 };
		fd_set rfds; FD_ZERO(&rfds); FD_SET(devfd, &rfds);
		select(devfd + 1, &rfds, NULL, NULL, &tv);   /* drain once whether select was ready or timed out */
		drain_outputs(handle, dec, &fr);
	}
	drain_outputs(handle, dec, &fr);                 /* one last drain */
}

/* feed thread: read the H.264 file into the VPU, looping at EOF; never touches wayland */
static void decode_thread(bm_handle_t handle, const char *path)
{
	BMVidDecParam param; memset(&param, 0, sizeof(param));
	param.streamFormat    = BMDEC_AVC;                 /* H.264 */
	param.wtlFormat       = BMDEC_OUTPUT_UNMAP;        /* linear NV12 */
	param.pixel_format    = BM_VPU_DEC_PIX_FORMAT_NV12;
	param.bsMode          = BMDEC_BS_MODE_INTERRUPT;   /* feed blocks; the decoder finds frame boundaries */
	param.streamBufferSize = 0x500000;
	param.core_idx        = 0;

	BMVidCodHandle dec = NULL;
	if (bmvpu_dec_create(&dec, param) != (BMVidDecRetStatus)BM_SUCCESS) {
		printf("!! bmvpu_dec_create failed\n"); return;
	}
	FILE *fp = fopen(path, "rb");
	if (!fp) { printf("!! open %s failed\n", path); bmvpu_dec_delete(dec); return; }

	std::thread drainer(drain_thread, handle, dec);   /* consume output concurrently */

	const int BLK = 0x20000;                          /* 128KB per feed */
	unsigned char *inbuf = (unsigned char *)malloc(BLK);
	BMVidStream vs; memset(&vs, 0, sizeof(vs));
	vs.buf = inbuf;
	while (!g_stop.load()) {
		size_t n = fread(inbuf, 1, BLK, fp);
		if (n == 0) { fseek(fp, 0, SEEK_SET); continue; }   /* loop the stream */
		vs.length = (unsigned)n; vs.end_of_stream = 0;
		int r;
		while ((r = bmvpu_dec_decode(dec, vs)) != BM_SUCCESS && !g_stop.load()) {
			if (r == BM_ERR_VDEC_ILLEGAL_PARAM) { printf("!! decode illegal param\n"); break; }
			usleep(1000);   /* internal buffer full; leaving the draining to drain_thread, just wait */
		}
	}

	/* clean shutdown: flush (drain_thread keeps consuming, so it returns) -> wait for BMDEC_STOP
	 * -> stop the drainer -> delete. SIGKILL skips this and wedges vdec_close: use SIGTERM. */
	bmvpu_dec_flush(dec);
	for (int guard = 0; guard < 3000; guard++) {       /* wait up to ~3s for STOP */
		if (bmvpu_dec_get_status(dec) == BMDEC_STOP) break;
		usleep(1000);
	}
	g_drain_stop.store(true);
	drainer.join();
	bmvpu_dec_delete(dec);
	free(inbuf); fclose(fp);
	printf("[dec] clean shutdown done\n");
}

static void on_signal(int) { g_stop.store(true); }   /* just sets the flag; the display timer polls it */

/* watches Qt resize events; the real re-alloc is done by the debounce timer (see main) */
struct ResizeFilter : public QObject {
	std::function<void()> cb;
	bool eventFilter(QObject *o, QEvent *e) override {
		if (e->type() == QEvent::Resize && cb) cb();
		return QObject::eventFilter(o, e);
	}
};

int main(int argc, char **argv)
{
	setvbuf(stdout, NULL, _IONBF, 0);
	const char *stream = (argc > 1) ? argv[1] : "/opt/sophon/sophon-sample-latest/samples/weston/input.264";

	QApplication app(argc, argv);
	signal(SIGINT, on_signal);
	signal(SIGTERM, on_signal);
	QWidget win;
	win.setWindowTitle("A-demo(dec): Qt UI + VPU H264 decode -> bmcv -> dmabuf RGB");
	win.resize(960, 540);
	win.setAutoFillBackground(true);                      /* black background: alignment leftovers show as black, not gray */
	{ QPalette p = win.palette(); p.setColor(QPalette::Window, Qt::black); win.setPalette(p); }
	QLabel *lbl = new QLabel(QString("Qt=wl_shm | %1\nVPU NV12 -vpp_convert-> RGB888 -> weston zero-copy").arg(stream), &win);
	lbl->setStyleSheet("color:white;background:rgba(0,0,0,150);font-size:15px;padding:6px;");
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

	wl_registry *reg = wl_display_get_registry(g_dpy);
	g_queue = wl_display_create_queue(g_dpy);
	wl_proxy_set_queue((struct wl_proxy *)reg, g_queue);
	wl_registry_add_listener(reg, &reg_listener, nullptr);
	wl_display_roundtrip_queue(g_dpy, g_queue);
	printf("globals: comp=%p subc=%p dmabuf=%p\n", (void *)g_comp, (void *)g_subc, (void *)g_dmabuf);
	if (!g_comp || !g_subc || !g_dmabuf) return 1;

	/* display-side RGB888 ion buffers + wl_buffer (the main thread owns every wayland call).
	 * The video size follows the window: computed once here, re-allocated on resize debounce. */
	g_handle = handle;
	/* the subsurface coordinates are relative to the decorated surface, so offset by the Qt
	 * window decoration margins (titlebar/border); at (0,0) the video covers the titlebar. */
	QMargins fm = win.windowHandle() ? win.windowHandle()->frameMargins() : QMargins();
	int VID_LEFT = fm.left(), VID_TOP = fm.top();   /* 0 when undecorated, L=3/T=30 with CSD */
	printf("frame margins L=%d T=%d R=%d B=%d -> video origin (%d,%d)\n",
		fm.left(), fm.top(), fm.right(), fm.bottom(), VID_LEFT, VID_TOP);
	auto calc = [&](int &vw, int &vh) {   /* video = client area: width aligned to 16 (stride), height to 2 */
		vw = win.width() & ~15;
		vh = win.height() & ~1;
		if (vw < 64) vw = 64;
		if (vh < 64) vh = 64;
	};
	{
		int vw, vh; calc(vw, vh);
		std::lock_guard<std::mutex> lk(g_mtx);
		if (!alloc_buffers(vw, vh)) return 1;
		printf("init video %dx%d (win %dx%d)\n", vw, vh, win.width(), win.height());
	}

	wl_surface *vs = wl_compositor_create_surface(g_comp);
	wl_subsurface *sub = wl_subcompositor_get_subsurface(g_subc, vs, qsurf);
	wl_subsurface_set_position(sub, VID_LEFT, VID_TOP);
	wl_subsurface_set_desync(sub);

	/* start the decode thread: VPU decoding + bmcv only, never touches wayland */
	std::thread dec(decode_thread, handle, stream);

	int last = -1;
	bool fcbArmed = false;   /* frame callback armed on the first subsurface commit */

	/* resize: the event only restarts the debounce timer; 120ms after the drag stops the
	 * buffers are re-allocated for the new window size, so the video size follows. */
	QTimer resizeTimer; resizeTimer.setSingleShot(true);
	ResizeFilter rf; rf.cb = [&]() { resizeTimer.start(120); };
	win.installEventFilter(&rf);
	QObject::connect(&resizeTimer, &QTimer::timeout, [&]() {
		int nw, nh; calc(nw, nh);
		std::lock_guard<std::mutex> lk(g_mtx);
		if (nw != g_ow || nh != g_oh) {
			free_buffers();
			alloc_buffers(nw, nh);
			last = -1;
			printf("[resize] video -> %dx%d (win %dx%d)\n", nw, nh, win.width(), win.height());
		}
	});

	QTimer t;
	QObject::connect(&t, &QTimer::timeout, [&]() {
		if (g_stop.load()) { app.quit(); return; }    /* SIGINT/SIGTERM: quit so the decoder shuts down cleanly */
		std::lock_guard<std::mutex> lk(g_mtx);         /* excludes decode/drain and resize re-alloc */
		int r = g_ready.load();
		if (r >= 0 && r != last) {                 /* attach only when a new frame arrived */
			last = r;
			if (!fcbArmed) {                       /* arm a frame callback on the very first commit */
				fcbArmed = true;
				struct wl_callback *fcb = wl_surface_frame(vs);
				wl_callback_add_listener(fcb, &frame_first_listener, NULL);
			}
			wl_surface_attach(vs, g_rgb[r].wlb, 0, 0);
			wl_surface_damage(vs, 0, 0, g_ow, g_oh);
			wl_surface_commit(vs);
			wl_display_flush(g_dpy);
			wl_display_dispatch_queue_pending(g_dpy, g_queue);   /* deliver the frame callback (on g_queue) */
		}
		/* A freshly created subsurface has output_mask==0, so its own commit cannot schedule a
		 * repaint; weston only maps it while recomposing the parent. Qt commits the parent only on
		 * its own damage, so nudge the parent to repaint until the subsurface is actually composed
		 * (frame callback fired) -- otherwise the video area stays black for a random few seconds. */
		if (fcbArmed && !g_presented.load())
			win.update();
		static unsigned tick = 0;
		if ((tick++ % 60) == 0) { printf("[disp] decoded=%u shown_idx=%d %dx%d\n", g_frames.load(), r, g_ow, g_oh); fflush(stdout); }
	});
	t.start(16);

	int rc = app.exec();
	g_stop.store(true);
	dec.join();
	return rc;
}
