/*
 * MiniIOMobileFramebuffer: a stand-in for Apple's display driver family, as seen by
 * IOMobileFramebuffer.framework (and through it by CoreAnimation's window server).
 *
 * The display is the framebuffer the boot loader left us (the one the kernel's text console
 * draws on). There is no hardware behind it that we drive: a "swap" copies the pixels of the
 * surfaces of its layers into that memory, and "vsync" is a timer.
 *
 * The protocol (selectors and the layout of the swap request) was worked out from the
 * user-space side of Darwin userland 16.5. Everything not implemented is logged once.
 */

#include <IOKit/IOLib.h>
#include <IOKit/IOLocks.h>
#include <IOKit/IOKitKeys.h>
#include <IOKit/IOService.h>
#include <IOKit/IOUserClient.h>
#include <IOKit/IODeviceTreeSupport.h>
#include <libkern/c++/OSData.h>
#include <libkern/c++/OSNumber.h>
#include <libkern/c++/OSDictionary.h>
#include <libkern/c++/OSArray.h>
#include <libkern/c++/OSBoolean.h>
#include <kern/thread_call.h>
#include <kern/thread.h>
#include <kern/clock.h>
#include <pexpert/pexpert.h>
#include <libkern/c++/OSCollectionIterator.h>
#include <libkern/c++/OSSymbol.h>
#include <libkern/c++/OSString.h>
#include <sys/systm.h>
#include <sys/proc.h>

extern "C" {
#include <console/video_console.h>
extern struct vc_info vinfo;            /* the boot framebuffer, as the text console knows it */
}

#include <IOKit/IOBufferMemoryDescriptor.h>
#include <machine/machine_routines.h>
#include <os/atomic_private.h>
#include <kern/cpu_number.h>

/*
 * The clock of the processor this runs on, in MHz: a chain of dependent adds, one cycle each
 * on the A55 and the A75 alike, against the generic timer, interrupts off. (The PMU's cycle
 * counter is no help, and CNTFRQ_EL0 reads 0 on this SoC, so the time is XNU's own
 * mach_absolute_time, which it calibrated from the device tree.) Nothing under XNU sets
 * the MT6768's frequencies, so the cores run at whatever LK left them at -- which this tells.
 */
static uint32_t
hakios_core_mhz(int *cpu)
{
	uint64_t v0, v1, ns, x = 0;
	const uint64_t rounds = 20000;          /* of 50 adds: a million cycles */
	boolean_t on = ml_set_interrupts_enabled(FALSE);

	*cpu = cpu_number();
	v0 = mach_absolute_time();
	for (uint64_t i = 0; i < rounds; i++) {
		__asm__ volatile (
		    ".rept 50\n\tadd %0, %0, #1\n\t.endr" : "+r"(x));
	}
	v1 = mach_absolute_time();
	ml_set_interrupts_enabled(on);
	absolutetime_to_nanoseconds(v1 - v0, &ns);
	return ns ? (uint32_t)(rounds * 50 * 1000 / ns) : 0;
}

#include "MiniIOSurface.h"

extern "C" void hakios_tl(const char * format, ...) __printflike(1, 2);
extern "C" void hakios_keep(const char * format, ...) __printflike(1, 2);

/* IOConnectCallMethod selectors of the framebuffer user client (Darwin userland 16.5) */
enum {
	kFBMethodGetLayerDefaultSurface = 3,
	kFBMethodSwapBegin              = 4,
	kFBMethodSwapEnd                = 5,
	kFBMethodSwapWait               = 6,
	kFBMethodGetID                  = 7,
	kFBMethodGetDisplaySize         = 8,
	kFBMethodRequestPowerChange     = 12,
	kFBMethodSwapSignal             = 20,
	kFBMethodGetDigitalOutState     = 25,
	kFBMethodGetDotPitch            = 28,
	kFBMethodGetDisplayArea         = 29,
	kFBMethodSwapCancel             = 52,
	kFBMethodGetColorRemapMode      = 57,
	kFBMethodNotifications          = 72,
	kFBMethodChangeFrameInfo        = 73,
	kFBMethodSupportedFrameInfo     = 74,
	kFBMethodGetCurrentAbsoluteTime = 77,
	kFBMethodGetBlock               = 79,
	kFBMethodSwapCancelAll          = 81,
	kFBMethodGetProtectionOptions   = 82,
};

/* The swap request (IOMobileFramebufferSwapEnd): 0x46c bytes, of which we read these. */
#define SWAP_SIZE               0x46c
#define SWAP_ID                 0x50
#define SWAP_SURFACE(layer)     (0x54 + 4 * (layer))    /* surface number, 0 = none */
#define SWAP_SOURCE(layer)      (0x64 + 16 * (layer))   /* x, y, width, height in the surface */
#define SWAP_ENABLED(layer)     (0xa4 + 4 * (layer))
#define SWAP_DEST(layer)        (0xc4 + 16 * (layer))   /* x, y, width, height on the display */
#define SWAP_LAYERS_SET         0x104                   /* bit per layer given in this swap */
#define SWAP_LAYERS_CLEARED     0x108
#define SWAP_LAYERS             4

#define kFBNotifyVSync          5
#define kFBNotifyTypes          8
#define kFBRefreshHz            60                      /* unless boot-arg fb_hz says otherwise */

#define FRAME_TIMES             64                      /* milliseconds told apart between two frames */
#define FRAME_PAUSE             90                      /* from so many on, nothing was moving: not a slow frame */
#define SWAP_GPU_MS             500                     /* a frame the GPU has not drawn by then is shown as it is */
#define SWAP_HELD_MS            700                     /* a swap that cannot be taken by then is not shown at all */

#define FOURCC(a, b, c, d) ((uint32_t)(a) << 24 | (uint32_t)(b) << 16 | (uint32_t)(c) << 8 | (uint32_t)(d))

static uint64_t gFBLogged[2];           /* selectors already reported */
static uint8_t  gFBCalls[128];          /* how many calls of each selector were traced */

/*
 * The display user space is told about. The system carries the identity of the iPhone X
 * (see the loader), and Darwin knows what screen that phone has: with any other size
 * MobileGestalt reports an unknown screen class and the user interface has no layout for it.
 * So the display is always the iPhone's, and a swap scales the picture to the panel that is
 * really there (in QEMU the loader makes the panel exactly this size and nothing is scaled).
 * Boot-args fbwidth= and fbheight= change the size reported.
 */
#define kFBDefaultWidth         1125
#define kFBDefaultHeight        2436
#define kFBDotsPerInch          458

static TUNABLE(uint32_t, gFBWidth, "fbwidth", kFBDefaultWidth);
static TUNABLE(uint32_t, gFBHeight, "fbheight", kFBDefaultHeight);
/*
 * Boot-arg fbscale=2: the same 375 x 812 points drawn at two pixels a point instead of three.
 * Everything that is drawn is drawn by the processor, and this is 2.25 times fewer pixels to
 * draw; the picture is then enlarged to the panel and is that much less sharp.
 */
#define kFBPointsWide           375
#define kFBPointsHigh           812
#define kFBDefaultScale         3
static TUNABLE(uint32_t, gFBScale, "fbscale", 0);
/*
 * Boot-arg fbxr=1 (with fbscale=2): the iPhone XR's screen instead, 414 x 896 points at two pixels a
 * point. Darwin userland 16.5 has a status bar for that one; for the iPhone X's 375 points at two it has none and puts
 * up a red bar that says so ("Please see rdar://45025538"). It is also more room: 414 points across
 * instead of 375, so less of everything is too large on a big panel.
 */
static TUNABLE(uint32_t, gFBXR, "fbxr", 0);
#define kFBXRPointsWide         414
#define kFBXRPointsHigh         896
#define kFBXRSubtype            1792
/* Boot-arg fbtrace=N: log the first N calls of every selector (default 3). */
static TUNABLE(uint32_t, gFBTrace, "fbtrace", 3);
/*
 * Boot-arg fbfit=1: keep the iPhone's proportions on a taller panel, black bands above and below.
 * fbfit=2: keep them by filling the panel's height instead, and cutting the sides: no bands, and
 * 18 pixels lost at each edge of the X6826B's 720.
 */
static TUNABLE(uint32_t, gFBFit, "fbfit", 0);

/*
 * A recording of the screen, for a machine one cannot look at while it runs (the phone is
 * reached only through the boot loader, before and after the kernel).
 * Boot-args rec_secs=N [rec_start=S] [rec_mb=M]: from S seconds after the first frame, for N
 * seconds, every frame that is shown is also kept -- one pixel of every REC_STEP in each
 * direction, three bytes a pixel -- in a piece of memory of M megabytes (default 480, which
 * is 520 frames) that is left in place when the kernel returns to the loader. The loader
 * hands it to the host ("xl recording"), where tools/recording.py makes a video of it.
 *
 *   struct rec_header, then per frame: struct rec_frame, width * height pixels (R, G, B)
 *
 * Boot-arg rec_ring=1: when the memory is full the recording does not stop but goes on over its
 * oldest frames, so that what it holds at the end is the last of the run: for something that
 * happens once in a long session, the run is ended right after it (five fingers) and the frames
 * before it are there. The header ("RWREC003") says where the oldest frame is (frames are all
 * the same size, one after the other) and when the recording began, in the kernel's time, for the
 * frames to be matched with what the window server's per-frame lines (glframes=1,
 * userland/src/eagl.c) say. rec_step=N (2 to 8, default 3) keeps one pixel of every N instead of 3:
 * N = 4 holds 1.8 times as many frames, 6 four times. The memory is taken from the system's for the
 * whole run: 640 MB of it under a long session of applications had Darwin killing processes for
 * memory, SpringBoard and the window server among them (two respring in one run); 256 did not.
 */
static TUNABLE(uint32_t, gRecSeconds, "rec_secs", 0);
static TUNABLE(uint32_t, gShot, "fbshot", 0);      /* a small picture of the frame in the log, every minute from this many seconds of frames on */
static TUNABLE(uint32_t, gShotWidth, "fbshot_w", 0);      /* the picture's width (60 when not given) */
static TUNABLE(uint32_t, gShotBand, "fbshot_band", 0);    /* 1, 2 or 3: only that third of the height (0: all of it; 4: each third in turn) */
static TUNABLE(uint32_t, gShotEvery, "fbshot_every", 60);  /* seconds between pictures (a multiple of 5) */
static TUNABLE(uint32_t, gShotPanel, "fbshot_panel", 0);    /* 1: direct GPU Show, 2: top third of the composed framebuffer */
static TUNABLE(uint32_t, gRecStart, "rec_start", 0);
static TUNABLE(uint32_t, gRecMegabytes, "rec_mb", 480);
static TUNABLE(uint32_t, gRecRing, "rec_ring", 0);
static TUNABLE(uint32_t, gRecStep, "rec_step", 3);
static TUNABLE(uint32_t, gDiff, "fb_diff", 0);
/*
 * Boot-arg fb_flicker=1: every frame a picture 40 pixels wide is kept, and a part of the screen that
 * is one way in a frame, another in the next and the first way again in the one after is counted as
 * flicker (in the five-second lines); once a minute at most such a frame, the odd one and the one
 * before it, is put in the log as fbshot pictures, for a run nobody watches.
 */
static TUNABLE(uint32_t, gFlicker, "fb_flicker", 0);
/*
 * Boot-arg fb_filter=0: the picture is scaled to the panel nearest neighbour, as it once was. The
 * iPhone's 1125 x 2436 on this panel's 1080 x 2400 is 45 columns and 36 rows fewer: nearest
 * neighbour leaves out every 25th column and every 67th row, and where one of them goes through a
 * letter or a slanting line, that is a step in it or a stroke a pixel thinner -- text and lines a
 * little crooked, here and there and never in the same places twice. By default every pixel of the
 * panel is worked out from the four of the picture around where it falls (bilinear).
 */
static TUNABLE(uint32_t, gFilter, "fb_filter", 1);
static TUNABLE_WRITEABLE(uint32_t, gRefreshHz, "fb_hz", kFBRefreshHz);
static TUNABLE(uint32_t, gOnTheBeat, "fb_beat", 1);
/*
 * Boot-arg fb_threads=N (1 to 8): so many processors scale a frame onto the panel together (see
 * drawRows()). Three by default: a frame is in the panel's memory 3 ms after its turn instead of 9
 * to 10 (the phone, 15 October; fb_threads=1 is how it was).
 */
static TUNABLE(uint32_t, gThreads, "fb_threads", 3);
/*
 * Boot-arg fb_dirty=1: keep a cached RAM shadow copy of the panel framebuffer and only write
 * rows that changed to fBase (reduces uncached WC DRAM contention with OVL scanout).
 * fb_dirty=2: same plus force fb_threads=1 (single sequential writer to fBase).
 */
static TUNABLE(uint32_t, gDirty, "fb_dirty", 0);
/*
 * Three since 26 October: a swap comes in as soon as its command buffer is committed, before the GPU
 * has begun it, and waits here some 8 ms for the GPU and then for its beat -- 20 ms a frame. With two
 * places CoreAnimation's next swap found them both taken and waited (46 of 125 swaps, run 149), and the
 * frames came every other refresh; with three, one frame's GPU work overlaps the one before's beat.
 */
#define SWAP_QUEUE              3                       /* frames that may wait for the panel at most (fb_queue) */
static TUNABLE(uint32_t, gQueue, "fb_queue", 2);         /* (2 by default, as on the POCO; the X6826B's configuration gives its own) */
/*
 * Boot-arg fb_inuse=1: a swap's surfaces are counted in use while they wait for the panel, as on an iPhone: CoreAnimation took a surface still waiting here for the next
 * frame and drew it over, and the panel showed a frame from before or after its turn -- part of the
 * screen flickering in every page swipe (fb_flicker=1, 24 October).
 */
static TUNABLE(uint32_t, gSwapInUse, "fb_inuse", 0);   /* (seen on the X6826B, whose configuration turns it on; the POCO keeps what it had) */
static inline unsigned
swapQueue(void)
{
	return gQueue >= 1 && gQueue <= SWAP_QUEUE ? gQueue : 1;
}
/*
 * Boot-arg touch_lat=1: a line for every swap handed over ("tl: s ID at US") and for every frame
 * put on the panel ("tl: v ID ready US shown US done US": the GPU done with it, its beat come, the
 * pixels in the panel's memory), in microseconds of mach_absolute_time, for measuring how long a
 * touch takes to show (tools/latency.py; the touch's own lines: drivers/input/hakios.input.c).
 */
static TUNABLE(uint32_t, gTouchLat, "touch_lat", 0);

static inline uint64_t
micros(uint64_t absolute)
{
	uint64_t ns;

	absolutetime_to_nanoseconds(absolute, &ns);
	return ns / 1000;
}

/*
 * Boot-arg fb_measure=1: how often the panel is really refreshed. The boot loader leaves the display controller running
 * and this driver only writes into the memory it scans, so fb_hz says how often frames are made, not how often the
 * panel shows one. The frame counter of the controller's DSI interface (SM7325's DPU: INTF_1 at 0x0ae36000,
 * INTF_FRAME_COUNT at 0xac, as Linux's catalogue for sc7280 has them) is read twice, a second apart, and the
 * difference printed. Reads only, once, a minute after the driver starts (what the kernel says in its first minute
 * does not come back with the phone's log), in a thread of its own; off by default.
 */
static TUNABLE(uint32_t, gMeasure, "fb_measure", 0);
#define DPU_INTF1_PAGE          0x0ae34000UL            /* the 16 KB page INTF_1 is in */
#define DPU_INTF1_OFFSET        0x2000
#define INTF_TIMING_ENGINE_EN   0x000
#define INTF_FRAME_COUNT        0x0ac
extern "C" vm_offset_t ml_io_map(vm_offset_t phys_addr, vm_size_t size);
static inline uint32_t refreshHz(void);

static void
measurePanel(__unused void * arg, __unused wait_result_t wr)
{
	vm_offset_t intf;
	uint32_t on, first, second;

	IOSleep(60000);
	intf = ml_io_map(DPU_INTF1_PAGE, 0x4000) + DPU_INTF1_OFFSET;
	on = *(volatile uint32_t *)(intf + INTF_TIMING_ENGINE_EN);
	first = *(volatile uint32_t *)(intf + INTF_FRAME_COUNT);
	IOSleep(1000);
	second = *(volatile uint32_t *)(intf + INTF_FRAME_COUNT);
	IOLog("MiniIOMobileFramebuffer: the panel: DSI interface's timing engine %s, %u refreshes in one second "
	    "(frames are made at %u a second: fb_hz)\n", (on & 1) ? "on" : "OFF", second - first, refreshHz());
}

static inline uint32_t
refreshHz(void)
{
	uint32_t hz = os_atomic_load(&gRefreshHz, relaxed);
	return hz >= 1 && hz <= 240 ? hz : kFBRefreshHz;
}
static inline uint32_t
recStep(void)
{
	return gRecStep >= 2 && gRecStep <= 8 ? gRecStep : 3;
}
#define REC_STEP        recStep()

struct rec_header {
	char     magic[8];              /* "RWREC003" */
	uint32_t width, height;
	uint32_t frames;
	uint32_t oldest;                /* the place of the oldest frame (rec_ring; 0 until the memory has once been full) */
	uint64_t began;                 /* when the first frame was recorded, in nanoseconds of the kernel's time */
};
struct rec_frame {
	uint64_t nanoseconds;           /* since the first frame of the recording */
};

extern "C" uint64_t loader_recording[3];        /* { physical address, bytes, kernel address }: osfmk/arm64/loader_return.c */

static uint32_t
swapWord(const uint8_t * swap, unsigned offset)
{
	uint32_t value;

	memcpy(&value, swap + offset, sizeof(value));
	return value;
}

/* * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * */

struct RowJob;

class IOMobileFramebuffer : public IOService
{
	OSDeclareDefaultStructors(IOMobileFramebuffer);

public:
	IOLock *        fLock;
	uint8_t *       fBase;                  /* where the current composition starts */
	size_t          fDrawOffset;            /* composition origin relative to the full picture */
	/* where the display engine says it is scanning, and with what row length; read back in
	 * start() and preferred over the loader's constants -- see the note there */
	uint32_t        fScannedBase;
	uint32_t        fScannedPitch;
	/* boot-arg fb_flip=1: two of the boot framebuffer's pictures, drawn in turn, the panel's
	 * scanout (OVL0 layer 0) pointed at the finished one -- see flipStart() */
	bool            fFlip;
	unsigned        fFront;                 /* which of the two the panel shows */
	uint8_t *       fFlipVA[2];             /* start of each full picture */
	uint32_t        fFlipPA[2];             /* each, the address OVL0 is given */
	volatile uint32_t * fOvl;
	void flipStart(void);
	void finishFlip(void);                   /* with fLock held, after all writers finish */
	void showAndFlip(const uint8_t * pixels, uint32_t width, uint32_t height, uint32_t rowBytes);
	uint32_t        fDirectShows;
	uint64_t        fDirectHoldUntil;
	uint32_t        fDirectW, fDirectH;
	bool            fDirectNeedsRestore;
	void dispDump(void);
	void dispReport(void);
	/* point the block that is scanning out at a different picture: one plane-address write */
	bool ovlPointAt(uint64_t target);
	uint32_t        fPanelWidth, fPanelHeight, fRowBytes;
	uint32_t        fFillWidth, fCropX;         /* fbfit=2: the picture's width on the panel, and how much of it is cut off at each side */
	uint32_t        fWidth, fHeight;        /* the display as user space sees it */
	MiniIOSurface * fDefaultSurface;
	uint32_t        fSwapID;
	uint32_t        fSwapsShown;
	uint32_t        fLayersShown;           /* which layers the last swap had a surface in */
	bool            fGraphics;              /* the text console has been told to stop */
	/*
	 * A frame goes to the panel when the GPU is done with it: a thread of ours waits for that
	 * and copies it there, and whoever made the frame is back at the next one meanwhile. One
	 * frame waits at a time: the swap after it is held, in SwapEnd, until this one is being
	 * copied to the panel. Whoever draws is so at most two frames ahead of the panel, and
	 * needs a third surface to be that: CoreAnimation makes itself a new one for every frame.
	 * By default two frames may wait (boot-arg fb_queue=1: one, as before): CoreAnimation draws on a
	 * clock of its own, and a SwapEnd held past its next tick makes that tick late, the clock going
	 * on from there (rc.jobs.fps: 28% of the frames over 16.7 ms with two, 33% with one).
	 */
	IOLock *        fSwapLock;              /* protects the queue and its submission count */
	uint8_t         fSwap[SWAP_QUEUE][SWAP_SIZE];   /* the swaps on their way to the panel (fb_queue), from fSwapFirst on */
	MiniIOSurface * fSwapSurfaces[SWAP_QUEUE][SWAP_LAYERS]; /* ... their surfaces, held from SwapEnd on: their maker may let go of them */
	struct minisurf_mali_snap fSwapSnaps[SWAP_QUEUE][SWAP_LAYERS]; /* Mali fence snapshots captured at SwapEnd before next surface submits */
	unsigned        fSwapFirst, fSwapsWaiting;
	uint32_t        fSwapsReceived;
	/*
	 * ... and not whenever the GPU happens to be done, but on a beat of the refresh rate
	 * (boot-arg fb_beat=0: at once): frames then follow each other at an even pace whatever
	 * each took to draw, as long as there is one for every beat. The beat is this driver's own.
	 * (CoreAnimation does not go by the refresh notifications of this driver -- it never asks
	 * for them -- but by a clock of its own at the rate it reads here; and where the panel's
	 * scan is nobody can read: the display block's register clock is off.) It starts with a
	 * frame that comes later than a beat and a half after the one before -- the first after a
	 * pause, or every one of a renderer that does not keep up, the software one: such a frame
	 * is shown at once, a beat would only make it later still -- and gives way by an eighth of
	 * what a frame is early or late, so that frames are ready some six milliseconds before
	 * their beat: neither a slow one nor a quick one then lands on the wrong side of it.
	 */
	uint64_t        fBeat;                  /* the beat the last frame was shown on */
	uint64_t        fReady;                 /* when the last frame was ready to be shown */
	uint32_t        fStatOnBeat;            /* frames that waited for a refresh, and for how long together */
	uint64_t        fStatBeatWait;
	uint32_t        fStatSurfaces[8];       /* the first different surfaces the bottom layer was given */
	uint32_t        fStatHeld, fStatLost;   /* swaps that waited for the one before; that gave up waiting */
	uint64_t        fSwapTime;              /* when the last swap was handed over */
	uint32_t        fStatSwapsLate;         /* swaps that came more than a refresh and a quarter after the one before (and no pause) */
	uint64_t        fStatWaiting;           /* how long frames waited for the GPU here */
	/* how the display is doing: frames and time spent drawing them here since fStatSince */
	uint32_t        fStatFrames;
	uint64_t        fStatSince, fStatDrawing;
	/* ... and how evenly: the time from each frame to the next, counted by the millisecond (the last count: longer) */
	uint64_t        fLastFrame;
	uint32_t        fFrameTimes[FRAME_TIMES + 1], fFramePauses, fFrameLongest;
	/* boot-arg fb_diff=1: which pixels of the panel each frame changed (it costs: the panel's memory is slow to read) */
	bool            fDiff;
	uint64_t        fDiffPixels;
	uint32_t        fDiffLeft, fDiffTop, fDiffRight, fDiffBottom;
	/* the screen recording, if one was asked for */
	uint32_t *      fColumn;                /* drawLayer(): source column for every panel column */
	uint16_t *      fColumnWeight;          /* ... with fb_filter: how much of the column after it, of 256 */
	uint32_t *      fBlendRow;              /* ... and a row of the picture blended from two (fBlendRowSize pixels) */
	uint32_t        fBlendRowSize;
	uint8_t *       fRecBase;
	uint64_t        fRecSize, fRecUsed;
	uint64_t        fFirstFrame, fRecFirst; /* when the first frame was shown, and the first recorded */
	bool            fRecDone;
	bool            fRecWrapped;            /* (rec_ring) the memory has been full once: frames go over the oldest */
	uint64_t        fRecCost, fRecCostMax;  /* what copying the recorded frames took (mach_absolute_time), and the worst */
	uint32_t        fRecCosted;             /* ... of how many frames: a line every 120 */

	virtual bool start(IOService * provider) APPLE_KEXT_OVERRIDE;
	void publishModes(void);
	MiniIOSurface * defaultSurface(void);
	void present(const uint8_t * swap);
	void shot(MiniIOSurface * s);
	uint32_t        fShotStats;
	void show(const uint8_t * swap, MiniIOSurface ** surfaces, struct minisurf_mali_snap * snaps);
	void presenter(void);
	static void presenterMain(void * self, wait_result_t result);
	void reportFrameTimes(void);
	void drawLayer(MiniIOSurface * s, const int32_t * src, const int32_t * dst);
	void drawRows(const struct RowJob * job, int32_t y0, int32_t y1, uint32_t * blendRow, uint32_t * rowTmp);
	static void helperMain(void * self, wait_result_t result);
	/* the scaling shared out (fb_threads): fThreads drawers, the presenter and fThreads - 1 helpers */
	unsigned        fThreads;
	IOLock *        fHelperLock;
	const struct RowJob * fHelperJob;
	uint64_t        fHelperGeneration;
	unsigned        fHelpersBusy, fHelpersStarted;
	uint32_t *      fHelperBlend[7];
	uint32_t *      fShadow;                /* cached RAM copy of last pixels written to fBase (fb_dirty) */
	bool            fShadowValid;
	uint32_t *      fSrcShadow;             /* cached RAM copy of last source frame for pre-blend dirty skip */
	uint8_t *       fSrcRowDirty;           /* per-source-row dirty flags set during parallel drawRows() */
	uint32_t        fSrcShadowW, fSrcShadowH;
	bool            fSrcShadowValid;
	uint64_t        fSrcRowFastSkip;
	uint32_t *      fRowTmp;
	uint32_t *      fHelperRowTmp[7];
	uint64_t        fDirtyWritten;
	uint64_t        fDirtySkipped;
	uint32_t        fBadRectSwaps;
	/* Read-only display flicker / queue telemetry (queried via kern.hakios.fb_diag) */
	struct FbDiagEntry {
		uint32_t swapId, sid, waiting, dupSid;
		uint32_t gpuWaitUs, drawUs, dirtyRows;
		uint16_t y0, y1, x0, x1;
		uint32_t tlHash, trHash;
	};
	FbDiagEntry     fDiagRing[16];
	uint32_t        fDiagCount, fDiagDupSid, fDiagTLPingPong, fDiagTRPingPong;
	uint32_t        fDiagLastTL[2], fDiagLastTR[2];
	uint32_t        fSwapDirtyRows, fSwapDirtyY0, fSwapDirtyY1, fSwapDirtyX0, fSwapDirtyX1;
	void record(MiniIOSurface * s);
};

static IOMobileFramebuffer * gPrimaryFB;

OSDefineMetaClassAndStructors(IOMobileFramebuffer, IOService);

static void
setNumber(OSDictionary * dict, const char * key, uint64_t value)
{
	OSNumber * n = OSNumber::withNumber(value, 32);

	if (n != NULL) {
		dict->setObject(key, n);
		n->release();
	}
}

/*
 * The modes of the display, the way CoreAnimation reads them (the properties TimingElements
 * and ColorElements; without a mode it draws nothing). One timing, the panel's size at
 * 60 Hz (boot-arg fb_hz=N: at N), with one colour mode, 8-bit RGB. The identifiers are what "the current mode"
 * (block 0x40) answers with.
 */
#define kFBTimingID     1
#define kFBColorID      1

void
IOMobileFramebuffer::publishModes(void)
{
	OSDictionary * timing = OSDictionary::withCapacity(8);
	OSDictionary * horizontal = OSDictionary::withCapacity(4);
	OSDictionary * vertical = OSDictionary::withCapacity(4);
	OSDictionary * color = OSDictionary::withCapacity(8);
	OSArray * timings = OSArray::withCapacity(1);
	OSArray * colors = OSArray::withCapacity(1);
	const uint32_t rate = refreshHz() << 16;                /* 16.16 fixed point */

	if (timing == NULL || horizontal == NULL || vertical == NULL || color == NULL || timings == NULL || colors == NULL) {
		return;
	}
	setNumber(color, "ID", kFBColorID);
	setNumber(color, "PixelEncoding", 0);                   /* RGB 4:4:4 */
	setNumber(color, "Depth", 8);
	setNumber(color, "Colorimetry", 1);
	setNumber(color, "EOTF", 1);
	setNumber(color, "DynamicRange", 0);
	setNumber(color, "Score", 1);
	color->setObject("IsVirtual", kOSBooleanFalse);
	colors->setObject(color);

	setNumber(horizontal, "Active", fWidth);
	setNumber(horizontal, "Total", fWidth);
	setNumber(horizontal, "SyncRate", rate);
	setNumber(horizontal, "PreciseSyncRate", rate);
	setNumber(vertical, "Active", fHeight);
	setNumber(vertical, "Total", fHeight);
	setNumber(vertical, "SyncRate", rate);
	setNumber(vertical, "PreciseSyncRate", rate);
	setNumber(timing, "ID", kFBTimingID);
	setNumber(timing, "Score", 1);
	timing->setObject("IsVirtual", kOSBooleanFalse);
	timing->setObject("IsOverscanned", kOSBooleanFalse);
	timing->setObject("HorizontalAttributes", horizontal);
	timing->setObject("VerticalAttributes", vertical);
	timing->setObject("ColorModes", colors);
	timings->setObject(timing);

	setProperty("TimingElements", timings);
	setProperty("ColorElements", colors);
	OSSafeReleaseNULL(timings);
	OSSafeReleaseNULL(colors);
	OSSafeReleaseNULL(timing);
	OSSafeReleaseNULL(horizontal);
	OSSafeReleaseNULL(vertical);
	OSSafeReleaseNULL(color);
}

/*
 * Boot-arg fb_flip=1: legacy MT6768 OVL0 path. The panel is the framebuffer LK left,
 * which the display engine reads continuously (OVL0 layer 0, video mode); a
 * frame copied into it while it is read shows on the panel as part this frame, part the last -- in
 * bands, the copy being split between fb_threads processors -- the strips of the slow-motion video
 * of 27 October. LK's framebuffer holds three pictures and a half (0x1050000 bytes at 0x787b0000,
 * mtkloader/mtkdbg.h): the second one is drawn while the first is shown, and then OVL0 is pointed at
 * it. Only when OVL0 reads where the console's framebuffer is and the second picture fits.
 */
#define FLIP_OVL0               0x1400b000ULL           /* MT6768 only: on MT6895 this is CCORR */
#define FLIP_OVL_L0_ADDR        0xf40
#define FLIP_LK_FB_BASE         0x787b0000ULL
#define FLIP_LK_FB_SIZE         0x1050000ULL
extern "C" vm_offset_t ml_io_map(vm_offset_t phys_addr, vm_size_t size);
extern "C" vm_offset_t ml_io_map_wcomb(vm_offset_t phys_addr, vm_size_t size);
static TUNABLE(uint32_t, gFlipOn, "fb_flip", 0);

static void shot_pixels(const uint8_t * base, uint32_t full_width, uint32_t full_height,
    uint32_t row_bytes, uint32_t across, uint32_t band, uint32_t bands);

/*
 * Boot-arg fb_disp=1: read back the display pipe's own registers, once, into the log. The panel is
 * driven by OVL0 layer 0 feeding the DSI host, and the picture arrives on it shifted sideways by a
 * constant amount -- the same shift with the software renderer and with no GPU at all, so it is not
 * where the compositor writes. What is left are the two blocks that read the picture: how wide OVL0
 * believes a line is, where it starts it, and where the DSI host puts its sync words. The loader
 * cannot answer this -- its reads are device accesses with the MMU off, and this block's power domain
 * is off at that point, which is why display_find() skips it -- so the question is asked here.
 */
#define DISP_OVL0_BASE          0x14002000ULL
#define DISP_DSI0_BASE          0x14017000ULL
/* the display's carve-out, from iomem: 0xfe14e000-0xffffefff, 30.7 MiB */
#define DISP_CARVE_LO           0xfe14e000u
#define DISP_CARVE_HI           0xfffff000u
/*
 * What the loader puts into boot_args video.v_baseAddr: the bottom of the display carve-out, as
 * board.h's LK_FB_BASE names it. The engine scans one page above this (ovl4 l0 reads 0xfe14f000 at
 * pitch 4352), and that page of difference shifts every line by a thousand and twenty-four pixels.
 * Rather than drag the kernel's writes up to the engine, the engine is brought down to the writes
 * -- see ovlPointAt() and the note in start(). Kept here so a drifting loader shows up in the log.
 */
#define DISP_LOADER_FB_PHYS     0xfe14e000u

/*
 * OVL0 came back with layer 0 unconfigured -- size, offset, pitch and address all zero -- yet its
 * src_con and datapath registers were live, so it is initialised but it is not the block scanning
 * the picture out. The device tree lists six of them, and the one driving the panel has to be among
 * them, so all six are read rather than assuming the first.
 */
static const struct {
	const char * name;
	uint64_t     base;
} gOvlBlocks[] = {
	{ "ovl0", 0x14002000ULL },
	{ "ovl1", 0x14402000ULL },
	{ "ovl3", 0x14003000ULL },
	{ "ovl4", 0x14004000ULL },
	{ "ovl5", 0x14403000ULL },
	{ "ovl6", 0x14404000ULL },
};
static TUNABLE(uint32_t, gDispDump, "fb_disp", 0);
/*
 * Boot-arg fb_move=1: where the display engine reads the picture from is moved to where the kernel
 * writes it, instead of the other way round. Only engages when the probe actually found a mismatch,
 * so an image whose addresses already agree is left alone.
 */
static TUNABLE(uint32_t, gScanMove, "fb_move", 1);

void
IOMobileFramebuffer::dispDump(void)
{
	static const struct {
		const char * what;
		uint64_t     where;
	} rows[] = {
		{ "dsi start       ", DISP_DSI0_BASE + 0x000ULL },
		{ "dsi size_con    ", DISP_DSI0_BASE + 0x038ULL },
		{ "dsi vact_nl     ", DISP_DSI0_BASE + 0x02cULL },
		{ "dsi hsa_wc      ", DISP_DSI0_BASE + 0x050ULL },
		{ "dsi hbp_wc      ", DISP_DSI0_BASE + 0x054ULL },
		{ "dsi hfp_wc      ", DISP_DSI0_BASE + 0x058ULL },
	};
	if (gDispDump == 0) {
		return;
	}

	/*
	 * Which of the six OVL blocks is live is the question, and a block that is powered down would
	 * fault on the first read, so src_con is read first and every block is reported. Layer zero is
	 * not the one to assume either: on this board OVL0 came back with src_con 0x2, which enables
	 * layer one, while every layer zero register read zero. The picture was on a layer the dump
	 * never looked at, which is why it showed nothing. So src_con decides which layers are read,
	 * and the layer's own offsets are used -- con 0x30, size 0x38, offset 0x3c, pitch 0x44, each
	 * spaced 0x20 apart, with the plane addresses at 0xf40 and DISP_REG_OVL_ADDR(ovl, n) = 0xf40 + 0x20 * n.
	 */
	for (size_t i = 0; i < sizeof(gOvlBlocks) / sizeof(gOvlBlocks[0]); i++) {
		vm_offset_t window = ml_io_map((vm_offset_t) gOvlBlocks[i].base, PAGE_SIZE);
		uint32_t src;

		if (window == 0) {
			IOLog("MiniIOMobileFramebuffer: fb_disp: %s could not be mapped\n", gOvlBlocks[i].name);
			continue;
		}
		src = ((volatile uint32_t *) window)[0x02c / 4];
		IOLog("MiniIOMobileFramebuffer: fb_disp: %s src_con %#x datapath %#x\n", gOvlBlocks[i].name,
		    src, ((volatile uint32_t *) window)[0x024 / 4]);

		for (unsigned layer = 0; layer < 4; layer++) {
			uint32_t at = 0x030 + 0x20 * layer;

			if ((src & (1u << layer)) == 0) {
				continue;
			}
			IOLog("MiniIOMobileFramebuffer: fb_disp:   %s l%u con %#x size %#x offset %#x "
			    "pitch %#x addr %#x\n", gOvlBlocks[i].name, layer,
			    ((volatile uint32_t *) window)[at / 4],
			    ((volatile uint32_t *) window)[(at + 0x08) / 4],
			    ((volatile uint32_t *) window)[(at + 0x0c) / 4],
			    ((volatile uint32_t *) window)[(at + 0x14) / 4],
			    ((volatile uint32_t *) window)[(0x0f40 + 0x20 * layer) / 4]);
		}
	}
	for (size_t i = 0; i < sizeof(rows) / sizeof(rows[0]); i++) {
		vm_offset_t window = ml_io_map((vm_offset_t) (rows[i].where & ~(uint64_t) (PAGE_SIZE - 1)), PAGE_SIZE);

		if (window == 0) {
			IOLog("MiniIOMobileFramebuffer: fb_disp: %s could not be mapped\n", rows[i].what);
			continue;
		}
		IOLog("MiniIOMobileFramebuffer: fb_disp: %s %#x\n", rows[i].what,
		    ((volatile uint32_t *) window)[(rows[i].where & (PAGE_SIZE - 1)) / 4]);
	}
}

void
IOMobileFramebuffer::dispReport(void)
{
	if (gDispDump == 0) {
		return;
	}
	IOLockLock(fSwapLock);
	uint32_t received = fSwapsReceived;
	unsigned waiting = fSwapsWaiting;
	IOLockUnlock(fSwapLock);

	IOLog("MiniIOMobileFramebuffer: fb_disp: panel %ux%u pitch %u (OVL %u, loader %u), "
	    "scanout base %#x, boot PA %#llx, draw offset %zu\n", fPanelWidth, fPanelHeight, fRowBytes,
	    fScannedPitch, vinfo.v_rowbytes, fScannedBase, (unsigned long long) vinfo.v_physaddr, fDrawOffset);
	IOLog("MiniIOMobileFramebuffer: fb_disp: picture %ux%u crop %u fill %u, flip requested %u active %u "
	    "front %u PA %#x/%#x, swaps received %u shown %u waiting %u, direct %u\n",
	    fWidth, fHeight, fCropX, fFillWidth, gFlipOn, (unsigned) fFlip, fFront, fFlipPA[0], fFlipPA[1],
	    received, fSwapsShown, waiting, fDirectShows);
	if (fGraphics && fBase != NULL && fPanelWidth >= 520 && fPanelHeight >= 140) {
		const uint32_t * refRow = (const uint32_t *) (fBase + (size_t) 20 * fRowBytes);
		uint32_t rp = refRow[500];
		int rr = (int) (rp >> 16 & 0xff), rg = (int) (rp >> 8 & 0xff), rb = (int) (rp & 0xff);
		uint32_t ghostMax = 0, ghostHi = 0, clkHi = 0;

		for (uint32_t y = 70; y < 130; y++) {
			const uint32_t * row = (const uint32_t *) (fBase + (size_t) y * fRowBytes);

			for (uint32_t x = 240; x < 440; x++) {
				uint32_t p = row[x];
				int dr = (int) (p >> 16 & 0xff) - rr;
				int dg = (int) (p >> 8 & 0xff) - rg;
				int db = (int) (p & 0xff) - rb;
				uint32_t d;

				if (dr < 0) dr = -dr;
				if (dg < 0) dg = -dg;
				if (db < 0) db = -db;
				d = (uint32_t) (dr + dg + db);
				if (d > ghostMax) ghostMax = d;
				if (d > 30) ghostHi++;
			}
		}
		for (uint32_t y = 45; y < 95; y++) {
			const uint32_t * row = (const uint32_t *) (fBase + (size_t) y * fRowBytes);

			for (uint32_t x = 70; x < 200; x++) {
				uint32_t p = row[x];

				if (((p >> 16) & 0xff) + ((p >> 8) & 0xff) + (p & 0xff) > 120) {
					clkHi++;
				}
			}
		}
		uint64_t dw = os_atomic_load(&fDirtyWritten, relaxed);
		uint64_t ds = os_atomic_load(&fDirtySkipped, relaxed);
		uint64_t tot = dw + ds;

		IOLog("MiniIOMobileFramebuffer: fb_peek: fBase ghost_max_d=%u ghost_hi=%u clk_hi=%u bad_rects=%u "
		    "dirty=%llu/%llu (skip %llu%%)\n", ghostMax, ghostHi, clkHi, fBadRectSwaps,
		    (unsigned long long) dw, (unsigned long long) tot,
		    (unsigned long long) (tot ? ds * 100 / tot : 0));
	}
}

/*
 * Write the plane address of whichever OVL layer is scanning a panel-sized picture, so that the
 * engine reads from `target` instead of wherever it was pointed. The block chosen is the same one
 * the probe in start() looks for: src_con names the live layers, and the layer has to describe
 * exactly this panel. Only the address register is touched -- con, size, offset and pitch are left
 * as they are -- so the geometry the engine reports on the next fb_disp stays comparable.
 */
bool
IOMobileFramebuffer::ovlPointAt(uint64_t target)
{
	const uint32_t geometry = 0x99c021c;      /* 2460 rows over 1080 columns, as OVL4 reads */
	uint32_t lowest = 0;
	int64_t delta;

	/*
	 * Find the plane that starts earliest; that is the picture's own base.
	 *
	 * The panel is described with two DSC slices (panel-l16-42-02-0a: DSC_SLICE_WIDTH 540, half of
	 * 1080), and ovl6 l0 sits 0x870 bytes -- two thousand one hundred and sixty, five hundred and
	 * forty pixels at four bytes each, one slice exactly -- above ovl4 l0. That distance is the
	 * slice routing the engine was configured with, and it has to survive: two live planes reading
	 * the same address is what put the frame out in bands, and moving only one of them is what
	 * left the left half of the picture right and the right half wrong.
	 */
	for (size_t i = 0; i < sizeof(gOvlBlocks) / sizeof(gOvlBlocks[0]); i++) {
		vm_offset_t window = ml_io_map((vm_offset_t) gOvlBlocks[i].base, PAGE_SIZE);
		uint32_t src;

		if (window == 0) {
			continue;
		}
		src = ((volatile uint32_t *) window)[0x02c / 4];
		for (unsigned layer = 0; layer < 4; layer++) {
			uint32_t at = 0x030 + 0x20 * layer, addr;

			if ((src & (1u << layer)) == 0) {
				continue;
			}
			if (((volatile uint32_t *) window)[(at + 0x08) / 4] != geometry) {
				continue;
			}
			addr = ((volatile uint32_t *) window)[(0x0f40 + 0x20 * layer) / 4];
			if (addr < DISP_CARVE_LO || addr >= DISP_CARVE_HI) {
				continue;
			}
			if (lowest == 0 || addr < lowest) {
				lowest = addr;
			}
		}
	}
	if (lowest == 0) {
		return false;
	}
	delta = (int64_t) (uint32_t) target - (int64_t) lowest;
	if (delta == 0) {
		return false;
	}
	/*
	 * Slide every plane by the same amount, so the slice spacing inside the picture is unchanged
	 * and only the picture's own origin moves.
	 */
	for (size_t i = 0; i < sizeof(gOvlBlocks) / sizeof(gOvlBlocks[0]); i++) {
		vm_offset_t window = ml_io_map((vm_offset_t) gOvlBlocks[i].base, PAGE_SIZE);
		uint32_t src;

		if (window == 0) {
			continue;
		}
		src = ((volatile uint32_t *) window)[0x02c / 4];
		for (unsigned layer = 0; layer < 4; layer++) {
			uint32_t at = 0x030 + 0x20 * layer, addr, moved_to;

			if ((src & (1u << layer)) == 0) {
				continue;
			}
			if (((volatile uint32_t *) window)[(at + 0x08) / 4] != geometry) {
				continue;
			}
			addr = ((volatile uint32_t *) window)[(0x0f40 + 0x20 * layer) / 4];
			if (addr < DISP_CARVE_LO || addr >= DISP_CARVE_HI) {
				continue;
			}
			moved_to = (uint32_t) ((int64_t) addr + delta);
			if (moved_to < DISP_CARVE_LO || moved_to >= DISP_CARVE_HI) {
				continue;
			}
			((volatile uint32_t *) window)[(0x0f40 + 0x20 * layer) / 4] = moved_to;
			IOLog("MiniIOMobileFramebuffer: %s l%u pointed at %#x, was %#x\n",
			    gOvlBlocks[i].name, layer, moved_to, addr);
		}
	}
	return true;
}

void
IOMobileFramebuffer::flipStart(void)
{
	const uint64_t phys = vinfo.v_physaddr;
	const uint64_t end = FLIP_LK_FB_BASE + FLIP_LK_FB_SIZE;
	const uint64_t picture = round_page((uint64_t) fRowBytes * fPanelHeight);
	const uint64_t mapped = round_page((uint64_t) vinfo.v_rowbytes * vinfo.v_height);

	if (!gFlipOn) {
		return;
	}
	/* Check the legacy carve-out before touching its SoC-specific registers. */
	if (phys < FLIP_LK_FB_BASE || phys >= end || picture > (end - phys) / 2 || picture > mapped) {
		hakios_keep("MiniIOMobileFramebuffer: fb_flip: boot PA %#llx, picture %llu bytes, outside legacy flip layout",
		    (unsigned long long) phys, (unsigned long long) picture);
		return;
	}
	fOvl = (volatile uint32_t *) ml_io_map(FLIP_OVL0, PAGE_SIZE);
	uint32_t scanned = fOvl != NULL ? fOvl[FLIP_OVL_L0_ADDR / 4] : 0;
	if (scanned != phys) {
		hakios_keep("MiniIOMobileFramebuffer: fb_flip: OVL0 reads %#x, boot PA %#llx",
		    scanned, (unsigned long long) phys);
		return;
	}
	vm_offset_t second = ml_io_map_wcomb(scanned + picture, (vm_size_t) picture);
	if (second == 0) {
		hakios_keep("MiniIOMobileFramebuffer: fb_flip: the second picture could not be mapped");
		return;
	}
	memcpy((void *) second, (const void *) vinfo.v_baseaddr, (size_t) picture);
	fFlipVA[0] = (uint8_t *) vinfo.v_baseaddr;
	fFlipVA[1] = (uint8_t *) second;
	fFlipPA[0] = scanned;
	fFlipPA[1] = (uint32_t) (scanned + picture);
	fFront = 0;
	fFlip = true;
	hakios_keep("MiniIOMobileFramebuffer: fb_flip: two pictures, at %#x and %#x", fFlipPA[0], fFlipPA[1]);
}

void
IOMobileFramebuffer::finishFlip(void)
{
	__builtin_arm_dsb(0xf);
	fFront ^= 1;
	fOvl[FLIP_OVL_L0_ADDR / 4] = fFlipPA[fFront];
	__builtin_arm_dsb(0xf);
}

/* The GPU diagnostic supplies a whole image starting at the panel's top left. */
void
IOMobileFramebuffer::showAndFlip(const uint8_t * pixels, uint32_t width, uint32_t height,
    uint32_t rowBytes)
{
	const uint32_t columns = width < fPanelWidth ? width : fPanelWidth;
	uint32_t rows = height < fPanelHeight ? height : fPanelHeight;
	const size_t rowSize = (size_t) columns * 4;
	const uint64_t mapped = (uint64_t) vinfo.v_rowbytes * fPanelHeight;

	if (columns == 0 || rows == 0 || rowSize > rowBytes || rowSize > fRowBytes || rowSize > mapped) {
		return;
	}
	const uint64_t mappedRows = 1 + (mapped - rowSize) / fRowBytes;
	if (rows > mappedRows) {
		rows = (uint32_t) mappedRows;
	}

	IOLockLock(fLock);
	uint8_t * target = fFlip ? fFlipVA[fFront ^ 1] : (uint8_t *) vinfo.v_baseaddr;

	for (uint32_t y = 0; y < rows; y++) {
		memcpy(target + (size_t) y * fRowBytes, pixels + (size_t) y * rowBytes, rowSize);
		if (fShadow != NULL && !fFlip && fDrawOffset == 0 && y < fPanelHeight) {
			memcpy(fShadow + (size_t) y * fPanelWidth, pixels + (size_t) y * rowBytes, rowSize);
		}
	}
	__builtin_arm_dsb(0xf);
	if (fFlip) {
		finishFlip();
	}
	{
		uint64_t holdAbs;
		nanoseconds_to_absolutetime(150 * NSEC_PER_MSEC, &holdAbs);
		fDirectHoldUntil = mach_absolute_time() + holdAbs;
		if (columns > fDirectW) fDirectW = columns;
		if (rows > fDirectH) fDirectH = rows;
		fDirectNeedsRestore = true;
		fSrcShadowValid = false;
	}
	uint32_t shown = ++fDirectShows;
	if (gShotPanel == 1 && (shown == 60 || (shown > 60 && (shown - 60) % 400 == 0))) {
		shot_pixels(target, columns, rows, fRowBytes, 90, 0, 1);
	}
	IOLockUnlock(fLock);
}

bool
IOMobileFramebuffer::start(IOService * provider)
{
	thread_t thread;

	if (!IOService::start(provider)) {
		return false;
	}
	if (vinfo.v_baseaddr == 0 || vinfo.v_width == 0 || vinfo.v_height == 0 || vinfo.v_depth != 32) {
		IOLog("MiniIOMobileFramebuffer: no usable boot framebuffer (%ux%u, depth %u)\n", vinfo.v_width, vinfo.v_height,
		    vinfo.v_depth);
		return false;
	}
	if (gMeasure && kernel_thread_start(measurePanel, NULL, &thread) == KERN_SUCCESS) {
		thread_deallocate(thread);
	}
	fLock = IOLockAlloc();
	fSwapLock = IOLockAlloc();
	if (kernel_thread_start(&IOMobileFramebuffer::presenterMain, this, &thread) != KERN_SUCCESS) {
		IOLog("MiniIOMobileFramebuffer: no thread to put frames on the panel with\n");
		return false;
	}
	thread_set_thread_name(thread, "frames to the panel");
	thread_deallocate(thread);
	fThreads = gDirty == 2 ? 1 : (gThreads >= 1 && gThreads <= 8 ? gThreads : 1);
	fHelperLock = IOLockAlloc();
	for (unsigned i = 0; i + 1 < fThreads; i++) {
		if (kernel_thread_start(&IOMobileFramebuffer::helperMain, this, &thread) != KERN_SUCCESS) {
			fThreads = i + 1;
			break;
		}
		thread_set_thread_name(thread, "frames to the panel: a helper");
		thread_deallocate(thread);
	}
	/*
	 * Where the picture actually starts, asked of the engine rather than assumed.
	 *
	 * The boot framebuffer's address comes from the loader, which copies LK_FB_BASE out of the
	 * board file -- and that constant was taken from the iomem carve-out for the display
	 * (0xfe14e000-0xffffefff), which is the start of the region, not necessarily the start of the
	 * first picture in it. The dump says otherwise: the block that is really scanning out (OVL4,
	 * laid out exactly as the panel, 1080 x 2460 at pitch 0x1100) reads 0xfe14f000. A thousand
	 * bytes of difference between where the engine reads and where the kernel writes would shift
	 * every line by a quarter of it, and the shift is horizontal and constant, which is what a
	 * wrong base address looks like and what nothing in the compositor explains.
	 *
	 * So the engine is the authority: if the live block's layer covers this panel and its address
	 * lands inside the display carve-out, that is the picture, and the picture geometry comes from
	 * the same layer rather than from the loader. Nothing is written here; a wrong answer just
	 * leaves the loader's values in place.
	 */
	{
		const uint32_t geometry = 0x99c021c;      /* OVL slice: 540 x 2460 pixels */

		for (size_t i = 0; i < sizeof(gOvlBlocks) / sizeof(gOvlBlocks[0]); i++) {
			vm_offset_t window = ml_io_map((vm_offset_t) gOvlBlocks[i].base, PAGE_SIZE);
			uint32_t src;
			unsigned layer;

			if (window == 0) {
				continue;
			}
			src = ((volatile uint32_t *) window)[0x02c / 4];
			for (layer = 0; layer < 4; layer++) {
				uint32_t at = 0x030 + 0x20 * layer;
				uint32_t size, addr, scanned_pitch;

				if ((src & (1u << layer)) == 0) {
					continue;
				}
				size = ((volatile uint32_t *) window)[(at + 0x08) / 4];
				if (size != geometry) {
					continue;
				}
				addr = ((volatile uint32_t *) window)[(0x0f40 + 0x20 * layer) / 4];
				if (addr < DISP_CARVE_LO || addr >= DISP_CARVE_HI) {
					continue;
				}
				scanned_pitch = ((volatile uint32_t *) window)[(at + 0x14) / 4] & 0xffffu;
				IOLog("MiniIOMobileFramebuffer: %s l%u scans %#x pitch %u; the loader said PA %#llx "
				    "pitch %u\n", gOvlBlocks[i].name, layer, addr, scanned_pitch,
				    (unsigned long long) vinfo.v_physaddr, vinfo.v_rowbytes);
				/* The second DSC slice starts later in the same picture. */
				if (scanned_pitch >= vinfo.v_width * 4 && (fScannedBase == 0 || addr < fScannedBase)) {
					fScannedBase = addr;
					fScannedPitch = scanned_pitch;
				}
			}
		}
	}
	if (fScannedBase == 0) {
		/*
		 * Nothing was found, so the engine scans where the loader said: no shift to make up.
		 */
		fScannedBase = DISP_LOADER_FB_PHYS;
	}
	/*
	 * fBase stays the virtual address the loader handed over, and the engine is moved to it
	 * instead: the address it scans out is one page higher than the loader's, which shifts every
	 * line by a thousand and twenty-four pixels, and both ways of closing that gap from the
	 * kernel side have now been tried and both fail. Sliding fBase forward writes past the end of
	 * a mapping that is sized for exactly base * pitch * height (video_console.c: round_page of
	 * the height times the row bytes, no slack) and drawRows() takes a data abort; moving the
	 * loader's own base up a page keeps the writes inside the region but the panel then dies of an
	 * SError, the bus refusing the frame the engine is reading while it is overwritten.
	 *
	 * Pointing the engine's plane address down to the loader's base avoids both: nothing about the
	 * kernel's mapping changes, and the one register that decides where the picture is read from
	 * moves the read window onto the rows that are actually written. It is a single write to a
	 * block that is already running, so it can be taken back by the same path, and fb_disp's dump
	 * on the next swap says whether it took.
	 */
	fBase = (uint8_t *) vinfo.v_baseaddr;
	if (gScanMove != 0 && fScannedBase != 0 && fScannedBase != DISP_LOADER_FB_PHYS) {
		uint64_t target = (uint64_t) (uint32_t) DISP_LOADER_FB_PHYS;

		if (ovlPointAt(target)) {
			IOLog("MiniIOMobileFramebuffer: the engine scanned %#x, which is a page above the "
			    "loader's %#x; the plane address has been moved down onto it\n",
			    fScannedBase, DISP_LOADER_FB_PHYS);
			fScannedBase = (uint32_t) DISP_LOADER_FB_PHYS;
		} else {
			IOLog("MiniIOMobileFramebuffer: the engine scans %#x and could not be moved to "
			    "%#x; the picture will be shifted by %d bytes a row\n", fScannedBase,
			    DISP_LOADER_FB_PHYS,
			    (int) ((int32_t) fScannedBase - (int32_t) DISP_LOADER_FB_PHYS));
		}
	} else if (fScannedBase != DISP_LOADER_FB_PHYS) {
		IOLog("MiniIOMobileFramebuffer: the engine scans %#x and the loader handed over %#x: "
		    "the picture will be shifted by %d bytes a row\n", fScannedBase, DISP_LOADER_FB_PHYS,
		    (int) ((int32_t) fScannedBase - (int32_t) DISP_LOADER_FB_PHYS));
	}
	fPanelWidth = vinfo.v_width;
	fPanelHeight = vinfo.v_height;
	fRowBytes = fScannedPitch != 0 ? fScannedPitch : vinfo.v_rowbytes;
	fWidth = gFBWidth ? gFBWidth : fPanelWidth;
	fHeight = gFBHeight ? gFBHeight : fPanelHeight;
	/*
	 * A panel taller for its width than the iPhone's screen gets the picture at the iPhone's
	 * proportions, centred, with black above and below -- scaled to the panel's whole height as
	 * well it came out stretched (the X6826B's 720 x 1640 is 2.28 tall to the iPhone X's 2.17).
	 * Its touch screen driver maps fingers into the same band. Only with boot-arg fbfit=1: the
	 * other phone's touch driver knows nothing of the bands.
	 */
	fFillWidth = fPanelWidth;
	fCropX = 0;
	if (gFBFit == 2 && fWidth != 0 && fHeight != 0 && (uint64_t) fPanelHeight * fWidth > (uint64_t) fHeight * fPanelWidth + fWidth) {
		fFillWidth = (uint32_t) ((uint64_t) fPanelHeight * fWidth / fHeight);
		fCropX = (fFillWidth - fPanelWidth) / 2;
		IOLog("MiniIOMobileFramebuffer: the picture fills the panel's height, %u wide with %u cut at each side\n",
		    fFillWidth, fCropX);
	} else if (gFBFit == 1 && fPanelWidth != 0 && fWidth != 0 && (uint64_t) fPanelHeight * fWidth > (uint64_t) fHeight * fPanelWidth + fWidth) {
		uint32_t fit = (uint32_t) ((uint64_t) fPanelWidth * fHeight / fWidth);

		fBase += (size_t) ((fPanelHeight - fit) / 2) * fRowBytes;
		IOLog("MiniIOMobileFramebuffer: the picture keeps its proportions: %u of the panel's %u rows, from row %u\n",
		    fit, fPanelHeight, (fPanelHeight - fit) / 2);
		fPanelHeight = fit;
	}
	if (gFBScale != 0 && gFBScale != kFBDefaultScale) {
		static const char * const places[][2] = { { "/chosen", "display-scale" }, { "/product", "artwork-scale-factor" } };
		uint32_t scale = gFBScale;

		fWidth = (gFBXR ? kFBXRPointsWide : kFBPointsWide) * scale;
		fHeight = (gFBXR ? kFBXRPointsHigh : kFBPointsHigh) * scale;
		if (gFBXR) {
			IORegistryEntry * product = IORegistryEntry::fromPath("/product", gIODTPlane);
			uint32_t subtype = kFBXRSubtype;

			if (product != NULL) {
				product->setProperty("artwork-device-subtype", &subtype, sizeof(subtype));
				product->release();
			}
		}
		/* what the loader's device tree says about the scale is where MobileGestalt has it from */
		for (unsigned i = 0; i < sizeof(places) / sizeof(places[0]); i++) {
			IORegistryEntry * node = IORegistryEntry::fromPath(places[i][0], gIODTPlane);

			if (node != NULL) {
				node->setProperty(places[i][1], &scale, sizeof(scale));
				node->release();
			}
		}
	}
	/*
	 * fbfit=3: the picture one pixel to a pixel of the panel, nothing scaled -- with fbscale=2 the
	 * iPhone X's 750 x 1624 on the X6826B's 720 x 1640 is 15 columns cut at each side and 8 rows
	 * of black above and below. A frame onto the panel is then a copy of its rows: scaling it
	 * (bilinear) kept three of the four processors busy for 7 ms of every frame, the window
	 * server and SpringBoard waiting for them (24 October). The touch screen driver
	 * (bsd/dev/hakios_tcm.c) places fingers the same way.
	 */
	if (gFBFit == 3 && fWidth != 0 && fHeight != 0 && fHeight <= fPanelHeight) {
		fFillWidth = fWidth;
		fCropX = fWidth > fPanelWidth ? (fWidth - fPanelWidth) / 2 : 0;
		fBase += (size_t) ((fPanelHeight - fHeight) / 2) * fRowBytes;
		fPanelHeight = fHeight;
		IOLog("MiniIOMobileFramebuffer: the picture one to one: %u of its %u columns, the panel's rows from %u\n",
		    fWidth - 2 * fCropX, fWidth, (vinfo.v_height - fHeight) / 2);
	}
	fDrawOffset = (size_t) (fBase - (uint8_t *) vinfo.v_baseaddr);
	flipStart();
	dispDump();
	dispReport();
	setProperty("HakiosFramebufferFlipActive", fFlip ? kOSBooleanTrue : kOSBooleanFalse);
	fColumn = IONewZero(uint32_t, fPanelWidth);
	fColumnWeight = IONewZero(uint16_t, fPanelWidth);
	if (gDirty != 0 && fPanelWidth != 0 && fPanelHeight != 0 && (size_t) fPanelWidth * 4 <= fRowBytes) {
		fShadow = IONew(uint32_t, (size_t) fPanelWidth * fPanelHeight);
		fRowTmp = IONew(uint32_t, fPanelWidth);
		bool ok = fShadow != NULL && fRowTmp != NULL;

		for (unsigned i = 0; i + 1 < fThreads; i++) {
			fHelperRowTmp[i] = IONew(uint32_t, fPanelWidth);
			ok = ok && fHelperRowTmp[i] != NULL;
		}
		if (!ok) {
			if (fShadow != NULL) {
				IODelete(fShadow, uint32_t, (size_t) fPanelWidth * fPanelHeight);
				fShadow = NULL;
			}
			if (fRowTmp != NULL) {
				IODelete(fRowTmp, uint32_t, fPanelWidth);
				fRowTmp = NULL;
			}
			for (unsigned i = 0; i + 1 < fThreads; i++) {
				if (fHelperRowTmp[i] != NULL) {
					IODelete(fHelperRowTmp[i], uint32_t, fPanelWidth);
					fHelperRowTmp[i] = NULL;
				}
			}
			IOLog("MiniIOMobileFramebuffer: fb_dirty=%u: shadow alloc failed; falling back to direct writes\n", gDirty);
		} else {
			IOLog("MiniIOMobileFramebuffer: fb_dirty=%u: shadow %ux%u (%zu KB), threads=%u\n",
			    gDirty, fPanelWidth, fPanelHeight, ((size_t) fPanelWidth * fPanelHeight * 4) >> 10, fThreads);
			if (fWidth != 0 && fHeight != 0) {
				fSrcShadow = IONew(uint32_t, (size_t) fWidth * fHeight);
				fSrcRowDirty = IONewZero(uint8_t, fHeight);
				if (fSrcShadow != NULL && fSrcRowDirty != NULL) {
					fSrcShadowW = fWidth;
					fSrcShadowH = fHeight;
					IOLog("MiniIOMobileFramebuffer: fb_dirty=%u: src shadow %ux%u (%zu KB)\n",
					    gDirty, fSrcShadowW, fSrcShadowH,
					    ((size_t) fSrcShadowW * fSrcShadowH * 4) >> 10);
				} else {
					if (fSrcShadow != NULL) {
						IODelete(fSrcShadow, uint32_t, (size_t) fWidth * fHeight);
						fSrcShadow = NULL;
					}
					if (fSrcRowDirty != NULL) {
						IODelete(fSrcRowDirty, uint8_t, fHeight);
						fSrcRowDirty = NULL;
					}
				}
			}
		}
	}
	fDiff = gDiff != 0;
	fDiffLeft = fDiffTop = ~0u;
	IOLog("MiniIOMobileFramebuffer: display %ux%u on a panel of %ux%u (%u bytes per row)\n", fWidth, fHeight,
	    fPanelWidth, fPanelHeight, fRowBytes);

	if (gRecSeconds != 0) {
		/* one piece of physical memory: the loader will send it over USB as it lies */
		IOBufferMemoryDescriptor * memory = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(kernel_task,
		    kIODirectionInOut | kIOMemoryPhysicallyContiguous, (mach_vm_size_t) gRecMegabytes << 20, ~0ULL);

		if (memory != NULL) {
			struct rec_header * header = (struct rec_header *) memory->getBytesNoCopy();

			fRecBase = (uint8_t *) header;
			fRecSize = (uint64_t) gRecMegabytes << 20;
			fRecUsed = sizeof(*header);
			bzero(header, sizeof(*header));
			memcpy(header->magic, "RWREC003", 8);
			header->width = fWidth / REC_STEP;
			header->height = fHeight / REC_STEP;
			loader_recording[0] = memory->getPhysicalSegment(0, NULL);
			loader_recording[1] = fRecUsed;
			loader_recording[2] = (uint64_t) (uintptr_t) fRecBase;
			IOLog("MiniIOMobileFramebuffer: recording %u s of the screen at %ux%u from second %u, into %u MB at %#llx%s\n",
			    gRecSeconds, header->width, header->height, gRecStart, gRecMegabytes, loader_recording[0],
			    gRecRing ? ", the last of it kept (rec_ring)" : "");
		} else {
			IOLog("MiniIOMobileFramebuffer: no memory for a recording of %u MB\n", gRecMegabytes);
		}
	}

	setProperty(kIOUserClientClassKey, "IOMobileFramebufferUserClient");
	/* for who draws with the GPU (userland/src/eagl.c): a frame need not be waited for before it is handed over */
	setProperty("HakiosWaitsForGPU", kOSBooleanTrue);
	publishModes();
	setName("disp0");
	os_atomic_store(&gPrimaryFB, this, release);
	registerService();
	return true;
}

extern "C" uint32_t
hakios_fb_get_refresh_hz(void)
{
	return refreshHz();
}

extern "C" void
hakios_fb_set_refresh_hz(uint32_t hz)
{
	if (hz < 30u || hz > 240u) {
		return;
	}
	os_atomic_store(&gRefreshHz, hz, relaxed);
	IOMobileFramebuffer * fb = os_atomic_load(&gPrimaryFB, acquire);
	if (fb != NULL) {
		fb->publishModes();
	}
}

/*
 * Are the first `rows` rows of a surface, `columns` 32-bit pixels of each, inside the memory it
 * has? Its stride, element height and size come from whoever made it, so they are checked here,
 * before anything reads the rows: in 64 bits, so that nothing wraps.
 */
static bool
surfaceHolds(const MiniIOSurface * s, uint64_t rows, uint64_t columns)
{
	if (rows == 0 || columns == 0) {
		return true;
	}
	return (uint64_t) s->info.offset + (rows - 1) * s->info.bytesPerRow + columns * 4 <= s->info.allocSize;
}

/* Keep a small copy of the frame that is about to be shown (the surface is the whole screen). */
void
IOMobileFramebuffer::record(MiniIOSurface * s)
{
	struct rec_header * header = (struct rec_header *) fRecBase;
	uint64_t now = mach_absolute_time(), since_first, since_start = 0, frame_size;
	struct rec_frame * frame;
	uint8_t * to;

	if (fFirstFrame == 0) {
		fFirstFrame = now;
	}
	if (fRecBase == NULL || fRecDone || s->info.width < fWidth || s->info.height < fHeight) {
		return;
	}
	/* a surface whose rows do not fit in its memory is not read */
	if (!surfaceHolds(s, fHeight, fWidth)) {
		return;
	}
	absolutetime_to_nanoseconds(now - fFirstFrame, &since_first);
	if (since_first < (uint64_t) gRecStart * NSEC_PER_SEC) {
		return;
	}
	if (fRecFirst == 0) {
		uint64_t began;

		fRecFirst = now;
		absolutetime_to_nanoseconds(now, &began);
		header->began = began;
		IOLog("MiniIOMobileFramebuffer: the recording begins at %llu.%03llu s of the kernel's time (mach_absolute_time)\n",
		    began / NSEC_PER_SEC, began / NSEC_PER_MSEC % 1000);
	}
	absolutetime_to_nanoseconds(now - fRecFirst, &since_start);
	frame_size = sizeof(*frame) + (uint64_t) header->width * header->height * 3;
	if (since_start > (uint64_t) gRecSeconds * NSEC_PER_SEC || (fRecUsed + frame_size > fRecSize && !gRecRing)) {
		fRecDone = true;
		IOLog("MiniIOMobileFramebuffer: recording finished: %u frames, %llu MB\n", header->frames, fRecUsed >> 20);
		return;
	}
	if (fRecUsed + frame_size > fRecSize) {
		/* (rec_ring) round again: over the oldest, which is the next one */
		fRecUsed = sizeof(*header);
		fRecWrapped = true;
	}
	frame = (struct rec_frame *) (fRecBase + fRecUsed);
	frame->nanoseconds = since_start;
	to = (uint8_t *) (frame + 1);
	for (uint32_t y = 0; y < header->height; y++) {
		const uint32_t * from = (const uint32_t *) (s->pixels() + (size_t) (y * REC_STEP + 1) * s->info.bytesPerRow);

		for (uint32_t x = 0; x < header->width; x++) {
			uint32_t pixel = from[x * REC_STEP + 1];        /* B G R A in memory */

			*to++ = (uint8_t) (pixel >> 16);
			*to++ = (uint8_t) (pixel >> 8);
			*to++ = (uint8_t) pixel;
		}
	}
	fRecUsed += frame_size;
	/* what the copy cost: it runs in the display's thread, between one frame and the next */
	now = mach_absolute_time() - now;
	fRecCost += now;
	fRecCostMax = now > fRecCostMax ? now : fRecCostMax;
	if (++fRecCosted == 120) {
		IOLog("MiniIOMobileFramebuffer: recording a frame took %llu us on average, %llu at worst (the last 120)\n",
		    micros(fRecCost) / 120, micros(fRecCostMax));
		fRecCost = fRecCostMax = 0;
		fRecCosted = 0;
	}
	if (!fRecWrapped) {
		header->frames++;
		loader_recording[1] = fRecUsed;
	} else {
		/* the memory full of frames: all of them are handed over, from the one after this */
		header->oldest = (uint32_t) ((fRecUsed - sizeof(*header)) / frame_size);
		if (header->oldest >= header->frames) {
			header->oldest = 0;
		}
		loader_recording[1] = sizeof(*header) + (uint64_t) header->frames * frame_size;
	}
}

MiniIOSurface *
IOMobileFramebuffer::defaultSurface(void)
{
	IOLockLock(fLock);
	if (fDefaultSurface == NULL) {
		fDefaultSurface = MiniIOSurfaceCreateSimple(fWidth, fHeight, FOURCC('B', 'G', 'R', 'A'));
	}
	IOLockUnlock(fLock);
	return fDefaultSurface;
}

/*
 * Two pixels mixed: `w` of 256 of the second. Two of the four channels at a time, in one word.
 */
static inline uint32_t
blend(uint32_t a, uint32_t b, uint32_t w)
{
	uint32_t rb = ((a & 0xff00ff) * (256 - w) + (b & 0xff00ff) * w) >> 8 & 0xff00ff;
	uint32_t ga = ((a >> 8 & 0xff00ff) * (256 - w) + (b >> 8 & 0xff00ff) * w) & 0xff00ff00;

	return rb | ga;
}

/*
 * Fast 64-bit row comparison replacing XNU's byte-by-byte _memcmp (ldrb loop).
 * Safe for any 4-byte aligned row buffers (e.g. 1125*4 = 4500B) via __builtin_memcpy.
 */
static inline bool
rows_equal_u64(const void * a, const void * b, size_t nbytes)
{
	const uint8_t * pa = (const uint8_t *) a;
	const uint8_t * pb = (const uint8_t *) b;

	while (nbytes >= 32) {
		uint64_t a0, a1, a2, a3, b0, b1, b2, b3;

		__builtin_memcpy(&a0, pa, 8);
		__builtin_memcpy(&b0, pb, 8);
		__builtin_memcpy(&a1, pa + 8, 8);
		__builtin_memcpy(&b1, pb + 8, 8);
		__builtin_memcpy(&a2, pa + 16, 8);
		__builtin_memcpy(&b2, pb + 16, 8);
		__builtin_memcpy(&a3, pa + 24, 8);
		__builtin_memcpy(&b3, pb + 24, 8);
		if (((a0 ^ b0) | (a1 ^ b1) | (a2 ^ b2) | (a3 ^ b3)) != 0) {
			return false;
		}
		pa += 32;
		pb += 32;
		nbytes -= 32;
	}
	while (nbytes >= 8) {
		uint64_t a0, b0;

		__builtin_memcpy(&a0, pa, 8);
		__builtin_memcpy(&b0, pb, 8);
		if (a0 != b0) {
			return false;
		}
		pa += 8;
		pb += 8;
		nbytes -= 8;
	}
	while (nbytes >= 4) {
		uint32_t a0, b0;

		__builtin_memcpy(&a0, pa, 4);
		__builtin_memcpy(&b0, pb, 4);
		if (a0 != b0) {
			return false;
		}
		pa += 4;
		pb += 4;
		nbytes -= 4;
	}
	while (nbytes > 0) {
		if (*pa++ != *pb++) {
			return false;
		}
		nbytes--;
	}
	return true;
}

/*
 * Where the middle of the `i`th of `out` pixels falls among `in` of them, in 256ths of a pixel,
 * kept within the first and the last.
 */
static inline int64_t
sample_at(int64_t i, int64_t in, int64_t out)
{
	int64_t at = ((2 * i + 1) * in - out) * 128 / out;

	return at < 0 ? 0 : at > (in - 1) * 256 ? (in - 1) * 256 : at;
}

/*
 * The rows of one layer, from `y0` to `y1` (panel rows), as drawLayer() has worked them out:
 * scaling a whole frame takes one processor some 9 ms, so with boot-arg fb_threads=N it is shared
 * out between N of them, each with rows of its own and a row of blending of its own.
 */
/* A layer's rectangle on the panel, in pixels, further out than this is not drawn (the panel is a few thousand wide). */
#define DST_LIMIT       (1 << 24)

struct RowJob {
	const uint8_t * pixels;
	uint32_t        stride;
	int32_t         sx, sy, sw, sh, px0, py0, px1, py1, cx0, cx1;
	int32_t         ry0, ry1;       /* the rows of the rectangle that are on the panel: all that is looked at, whatever its size */
	bool            filter, unscaled, useSrcShadow;
};

void
IOMobileFramebuffer::drawRows(const RowJob * job, int32_t y0, int32_t y1, uint32_t * blendRow, uint32_t * rowTmp)
{
	const uint8_t * pixels = job->pixels;
	uint32_t stride = job->stride;
	int32_t sx = job->sx, sy = job->sy, sw = job->sw, sh = job->sh;
	int32_t px0 = job->px0, py0 = job->py0, px1 = job->px1, py1 = job->py1, cx0 = job->cx0, cx1 = job->cx1;
	bool filter = job->filter;
	bool useShadow = fShadow != NULL && rowTmp != NULL && !fFlip && !fDiff && cx0 == 0 && cx1 == (int32_t) fPanelWidth;
	const size_t panelRowBytes = (size_t) fPanelWidth * 4;
	int32_t srcCacheRow[2] = { -1, -1 };
	bool srcCacheDirty[2] = { false, false };

	for (int32_t y = y0; y < y1; y++) {
		const uint32_t * from;
		uint32_t * to;

		if (y < 0 || (uint32_t) y >= fPanelHeight) {
			continue;
		}
		to = (uint32_t *) (fBase + (size_t) y * fRowBytes);
		if (job->unscaled) {
			const uint8_t * srcRow = pixels + (size_t) (sy + y - py0) * stride + (size_t) (sx + cx0 - px0) * 4;

			if (useShadow) {
				uint32_t * shadowRow = fShadow + (size_t) y * fPanelWidth;

				if (fShadowValid && rows_equal_u64(srcRow, shadowRow, panelRowBytes)) {
					os_atomic_inc(&fDirtySkipped, relaxed);
					continue;
				}
				memcpy(shadowRow, srcRow, panelRowBytes);
				memcpy(to, srcRow, panelRowBytes);
				os_atomic_inc(&fDirtyWritten, relaxed);
				continue;
			}
			/* not scaled at all */
			memcpy(to + cx0, srcRow, (size_t) (cx1 - cx0) * 4);
			continue;
		}
		if (filter) {
			int64_t at = sample_at(y - py0, sh, py1 - py0);
			uint32_t row = (uint32_t) (at >> 8), weight = (uint32_t) (at & 255);
			const uint32_t * upper = (const uint32_t *) (pixels + (size_t) (sy + row) * stride) + sx;

			if (useShadow && job->useSrcShadow) {
				const size_t srcRowBytes = (size_t) sw * 4;
				int32_t uIdx = sy + (int32_t) row;
				bool upChanged;

				if (uIdx == srcCacheRow[0]) {
					upChanged = srcCacheDirty[0];
				} else if (uIdx == srcCacheRow[1]) {
					upChanged = srcCacheDirty[1];
				} else {
					const uint32_t * sUpper = fSrcShadow + (size_t) uIdx * (size_t) sw;
					upChanged = !rows_equal_u64(upper, sUpper, srcRowBytes);
					srcCacheRow[0] = uIdx;
					srcCacheDirty[0] = upChanged;
				}
				bool loChanged = false;

				if (weight != 0 && row + 1 < (uint32_t) sh) {
					int32_t lIdx = uIdx + 1;

					if (lIdx == srcCacheRow[1]) {
						loChanged = srcCacheDirty[1];
					} else if (lIdx == srcCacheRow[0]) {
						loChanged = srcCacheDirty[0];
					} else {
						const uint32_t * lower = (const uint32_t *) (pixels + (size_t) lIdx * stride) + sx;
						const uint32_t * sLower = fSrcShadow + (size_t) lIdx * (size_t) sw;
						loChanged = !rows_equal_u64(lower, sLower, srcRowBytes);
						srcCacheRow[1] = lIdx;
						srcCacheDirty[1] = loChanged;
					}
				}
				if (!upChanged && !loChanged) {
					os_atomic_inc(&fDirtySkipped, relaxed);
					os_atomic_inc(&fSrcRowFastSkip, relaxed);
					continue;
				}
				if (upChanged) {
					fSrcRowDirty[uIdx] = 1;
				}
				if (loChanged) {
					fSrcRowDirty[uIdx + 1] = 1;
				}
			}

			if (weight == 0 || row + 1 >= (uint32_t) sh) {
				from = upper;
			} else {
				const uint32_t * lower = (const uint32_t *) (pixels + (size_t) (sy + row + 1) * stride) + sx;
				uint32_t first = fColumn[cx0], last = fColumn[cx1 - 1] + 1 < (uint32_t) sw ? fColumn[cx1 - 1] + 1 : fColumn[cx1 - 1];

				uint32_t * __restrict mixed = blendRow;

				for (uint32_t c = first; c <= last; c++) {
					uint32_t a = upper[c], b = lower[c];

					mixed[c] = a == b ? a : blend(a, b, weight);           /* (most of a screen is the same as next to it) */
				}
				from = blendRow;
			}
		} else {
			from = (const uint32_t *) (pixels + (size_t) (sy + (int64_t) (y - py0) * sh / (py1 - py0)) * stride);
		}
		if (useShadow) {
			uint32_t * shadowRow = fShadow + (size_t) y * fPanelWidth;

			if (filter) {
				const uint32_t * __restrict column = fColumn;
				const uint16_t * __restrict weights = fColumnWeight;
				uint32_t * __restrict out = rowTmp;

				for (uint32_t i = 0, n = fPanelWidth; i < n; i++) {
					uint32_t c = column[i], w = weights[i], a = from[c];

					out[i] = w == 0 || a == from[c + 1] ? a : blend(a, from[c + 1], w);
				}
			} else {
				for (uint32_t x = 0; x < fPanelWidth; x++) {
					rowTmp[x] = from[fColumn[x]];
				}
			}
			if (fShadowValid) {
				uint32_t rx0 = fPanelWidth, rx1 = 0;
				uint32_t x = 0;

				for (; x + 1 < fPanelWidth; x += 2) {
					uint64_t a0, b0;

					__builtin_memcpy(&a0, rowTmp + x, 8);
					__builtin_memcpy(&b0, shadowRow + x, 8);
					if (a0 != b0) {
						if (rowTmp[x] != shadowRow[x]) {
							if (rx0 == fPanelWidth) rx0 = x;
							rx1 = x;
						}
						if (rowTmp[x + 1] != shadowRow[x + 1]) {
							if (rx0 == fPanelWidth) rx0 = x + 1;
							rx1 = x + 1;
						}
					}
				}
				if (x < fPanelWidth && rowTmp[x] != shadowRow[x]) {
					if (rx0 == fPanelWidth) rx0 = x;
					rx1 = x;
				}
				if (rx0 == fPanelWidth) {
					os_atomic_inc(&fDirtySkipped, relaxed);
					continue;
				}
				os_atomic_inc(&fSwapDirtyRows, relaxed);
				uint32_t uy = (uint32_t) y;
				uint32_t cur;
				cur = os_atomic_load(&fSwapDirtyY0, relaxed);
				while (uy < cur && !os_atomic_cmpxchg(&fSwapDirtyY0, cur, uy, relaxed)) cur = os_atomic_load(&fSwapDirtyY0, relaxed);
				cur = os_atomic_load(&fSwapDirtyY1, relaxed);
				while (uy > cur && !os_atomic_cmpxchg(&fSwapDirtyY1, cur, uy, relaxed)) cur = os_atomic_load(&fSwapDirtyY1, relaxed);
				cur = os_atomic_load(&fSwapDirtyX0, relaxed);
				while (rx0 < cur && !os_atomic_cmpxchg(&fSwapDirtyX0, cur, rx0, relaxed)) cur = os_atomic_load(&fSwapDirtyX0, relaxed);
				cur = os_atomic_load(&fSwapDirtyX1, relaxed);
				while (rx1 > cur && !os_atomic_cmpxchg(&fSwapDirtyX1, cur, rx1, relaxed)) cur = os_atomic_load(&fSwapDirtyX1, relaxed);
				size_t b0 = ((size_t) rx0 * 4u) & ~(size_t) 63u;
				size_t b1 = (((size_t) (rx1 + 1u) * 4u) + 63u) & ~(size_t) 63u;
				if (b1 > panelRowBytes) b1 = panelRowBytes;
				memcpy((uint8_t *) shadowRow + b0, (const uint8_t *) rowTmp + b0, b1 - b0);
				memcpy((uint8_t *) to + b0, (const uint8_t *) rowTmp + b0, b1 - b0);
			} else {
				memcpy(shadowRow, rowTmp, panelRowBytes);
				memcpy(to, rowTmp, panelRowBytes);
			}
			os_atomic_inc(&fDirtyWritten, relaxed);
			continue;
		}
		if (fDiff) {
			for (int32_t x = cx0; x < cx1; x++) {
				uint32_t value = filter ? blend(from[fColumn[x]], from[fColumn[x] + (fColumnWeight[x] != 0)], fColumnWeight[x]) :
				    from[fColumn[x]];

				if (to[x] != value) {
					fDiffPixels++;
					fDiffLeft = (uint32_t) x < fDiffLeft ? (uint32_t) x : fDiffLeft;
					fDiffRight = (uint32_t) x > fDiffRight ? (uint32_t) x : fDiffRight;
					fDiffTop = (uint32_t) y < fDiffTop ? (uint32_t) y : fDiffTop;
					fDiffBottom = (uint32_t) y > fDiffBottom ? (uint32_t) y : fDiffBottom;
				}
			}
		}
		if (filter) {
			const uint32_t * __restrict column = fColumn + cx0;
			const uint16_t * __restrict weights = fColumnWeight + cx0;
			uint32_t * __restrict out = to + cx0;

			for (uint32_t i = 0, n = (uint32_t) (cx1 - cx0); i < n; i++) {
				uint32_t c = column[i], w = weights[i], a = from[c];

				out[i] = w == 0 || a == from[c + 1] ? a : blend(a, from[c + 1], w);
			}
		} else {
			for (int32_t x = cx0; x < cx1; x++) {
				to[x] = from[fColumn[x]];
			}
		}
	}
	/*
	 * Parallel source-shadow update for strictly disjoint interior source rows [ownLo, ownHi).
	 * Adjacent threads cannot read/write inside this interval; boundary rows (<= 2 per split)
	 * remain flagged in fSrcRowDirty[] and are copied after join in drawLayer().
	 */
	if (useShadow && job->useSrcShadow && y0 < y1) {
		uint32_t ownLo = 0;
		uint32_t ownHi = (uint32_t) sh;

		if (y0 > job->ry0) {
			int64_t pat = sample_at((y0 - 1) - py0, sh, py1 - py0);
			uint32_t prow = (uint32_t) (pat >> 8);
			ownLo = prow + 2u;
		}
		if (y1 < job->ry1) {
			int64_t nat = sample_at(y1 - py0, sh, py1 - py0);
			ownHi = (uint32_t) (nat >> 8);
		}
		if (ownLo < ownHi && ownHi <= (uint32_t) sh) {
			const size_t srcRowBytes = (size_t) sw * 4;

			for (uint32_t r = ownLo; r < ownHi; r++) {
				if (fSrcRowDirty[r] != 0) {
					memcpy(fSrcShadow + (size_t) r * (size_t) sw,
					    pixels + (size_t) r * stride, srcRowBytes);
					fSrcRowDirty[r] = 0;
				}
			}
		}
	}
}

/* A helper of the scaling (fb_threads): waits for rows to do, does them, says so. */
void
IOMobileFramebuffer::helperMain(void * self, wait_result_t result __unused)
{
	IOMobileFramebuffer * fb = (IOMobileFramebuffer *) self;
	unsigned index;
	uint64_t done = 0;

	IOLockLock(fb->fHelperLock);
	index = fb->fHelpersStarted++;
	IOLockUnlock(fb->fHelperLock);
	for (;;) {
		const RowJob * job;
		int32_t rows, y0, y1;
		uint32_t * blend;

		IOLockLock(fb->fHelperLock);
		while (fb->fHelperGeneration == done) {
			IOLockSleep(fb->fHelperLock, &fb->fHelperGeneration, THREAD_UNINT);
		}
		done = fb->fHelperGeneration;
		job = fb->fHelperJob;
		IOLockUnlock(fb->fHelperLock);
		/* share index + 1 of fThreads (the presenter takes share 0) */
		rows = job->ry1 - job->ry0;
		y0 = job->ry0 + (int32_t) ((int64_t) rows * (index + 1) / fb->fThreads);
		y1 = job->ry0 + (int32_t) ((int64_t) rows * (index + 2) / fb->fThreads);
		blend = fb->fHelperBlend[index];
		fb->drawRows(job, y0, y1, blend, fb->fHelperRowTmp[index]);
		IOLockLock(fb->fHelperLock);
		fb->fHelpersBusy--;
		if (fb->fHelpersBusy == 0) {
			IOLockWakeup(fb->fHelperLock, &fb->fHelpersBusy, true);
		}
		IOLockUnlock(fb->fHelperLock);
	}
}

/*
 * Put a rectangle of a 32-bit surface on the screen. `dst` is in display coordinates; the
 * panel may be of another size, and the layer itself may be scaled: both are done in one
 * step, bilinear (or nearest neighbour: fb_filter=0).
 */
void
IOMobileFramebuffer::drawLayer(MiniIOSurface * s, const int32_t * src, const int32_t * dst)
{
	int32_t sx = src[0], sy = src[1], sw = src[2], sh = src[3];
	int32_t dx = dst[0], dy = dst[1], dw = dst[2], dh = dst[3];
	int32_t px0, py0, px1, py1, cx0, cx1;
	bool filter = gFilter != 0;
	RowJob job;

	if (sw <= 0 || sh <= 0) {
		sx = sy = 0;
		sw = (int32_t) s->info.width;
		sh = (int32_t) s->info.height;
	}
	if (dw <= 0 || dh <= 0) {
		dx = dy = 0;
		dw = (int32_t) fWidth;
		dh = (int32_t) fHeight;
	}
	if (sx < 0 || sy < 0 || (uint32_t) (sx + sw) > s->info.width || (uint32_t) (sy + sh) > s->info.height) {
		return;
	}
	/* the rows and columns named must be in the surface's memory, whatever stride and size it was made with */
	if (!surfaceHolds(s, (uint32_t) (sy + sh), (uint32_t) (sx + sw))) {
		return;
	}
	/*
	 * the rectangle on the panel, worked out in 64 bits: the request's numbers are the caller's, and a
	 * rectangle of billions of rows is not drawn (nor looked at row by row). Across, the width the
	 * picture fills and what of it is cropped (fbfit=)
	 */
	int64_t qx0 = (int64_t) dx * fFillWidth / fWidth - (int64_t) fCropX;
	int64_t qy0 = (int64_t) dy * fPanelHeight / fHeight;
	int64_t qx1 = ((int64_t) dx + dw) * fFillWidth / fWidth - (int64_t) fCropX;
	int64_t qy1 = ((int64_t) dy + dh) * fPanelHeight / fHeight;

	if (qx0 < -DST_LIMIT || qy0 < -DST_LIMIT || qx1 > DST_LIMIT || qy1 > DST_LIMIT) {
		return;
	}
	px0 = (int32_t) qx0;
	py0 = (int32_t) qy0;
	px1 = (int32_t) qx1;
	py1 = (int32_t) qy1;
	if (px1 <= px0 || py1 <= py0) {
		return;
	}
	/* nothing of it on the panel: nothing to draw (and the columns below are only worked out for ones that are) */
	if (px1 <= 0 || px0 >= (int32_t) fPanelWidth || py1 <= 0 || py0 >= (int32_t) fPanelHeight) {
		return;
	}
	/* (blending, a row of the picture mixed from two: room for it, for every one who draws rows) */
	if (filter && fBlendRowSize < (uint32_t) sw) {
		if (fBlendRow != NULL) {
			IODelete(fBlendRow, uint32_t, fBlendRowSize);
		}
		for (unsigned i = 0; i + 1 < fThreads; i++) {
			if (fHelperBlend[i] != NULL) {
				IODelete(fHelperBlend[i], uint32_t, fBlendRowSize);
			}
		}
		fBlendRowSize = (uint32_t) sw;
		fBlendRow = IONew(uint32_t, fBlendRowSize);
		bool allocated = fBlendRow != NULL;

		for (unsigned i = 0; i + 1 < fThreads; i++) {
			fHelperBlend[i] = IONew(uint32_t, fBlendRowSize);
			allocated = allocated && fHelperBlend[i] != NULL;
		}
		if (!allocated) {
			/* every array that did get made is given back at the size it was made with, so that no later growth frees one with the wrong size */
			if (fBlendRow != NULL) {
				IODelete(fBlendRow, uint32_t, fBlendRowSize);
				fBlendRow = NULL;
			}
			for (unsigned i = 0; i + 1 < fThreads; i++) {
				if (fHelperBlend[i] != NULL) {
					IODelete(fHelperBlend[i], uint32_t, fBlendRowSize);
					fHelperBlend[i] = NULL;
				}
			}
			fBlendRowSize = 0;
		}
	}
	filter = filter && fBlendRow != NULL;
	/* which pixel of a source row each pixel of a panel row takes: worked out once, not 2.6 million times */
	cx0 = px0 < 0 ? 0 : px0;
	cx1 = (uint32_t) px1 > fPanelWidth ? (int32_t) fPanelWidth : px1;
	for (int32_t x = cx0; x < cx1; x++) {
		if (filter) {
			int64_t at = sample_at(x - px0, sw, px1 - px0);

			fColumn[x] = (uint32_t) (at >> 8);              /* (in the blended row: from sx on) */
			fColumnWeight[x] = (uint16_t) (fColumn[x] + 1 < (uint32_t) sw ? at & 255 : 0);
		} else {
			fColumn[x] = (uint32_t) (sx + (int64_t) (x - px0) * sw / (px1 - px0));
		}
	}
	job.pixels = s->pixels();
	job.stride = s->info.bytesPerRow;
	job.sx = sx;
	job.sy = sy;
	job.sw = sw;
	job.sh = sh;
	job.px0 = px0;
	job.py0 = py0;
	job.px1 = px1;
	job.py1 = py1;
	job.cx0 = cx0;
	job.cx1 = cx1;
	job.ry0 = py0 < 0 ? 0 : py0;
	job.ry1 = py1 > (int32_t) fPanelHeight ? (int32_t) fPanelHeight : py1;
	job.filter = filter;
	job.unscaled = px1 - px0 == sw && py1 - py0 == sh && cx1 > cx0;     /* (cut at the sides: fbfit=3) */
	bool fullSrcMatch = (fShadow != NULL && fSrcShadow != NULL && fSrcRowDirty != NULL &&
	    !fFlip && !fDiff && filter && !job.unscaled &&
	    sx == 0 && sy == 0 && sw == (int32_t) fSrcShadowW && sh == (int32_t) fSrcShadowH &&
	    cx0 == 0 && cx1 == (int32_t) fPanelWidth && job.ry0 == 0 && job.ry1 == (int32_t) fPanelHeight);
	job.useSrcShadow = fullSrcMatch && fShadowValid && fSrcShadowValid;
	if (job.useSrcShadow) {
		bzero(fSrcRowDirty, fSrcShadowH);
	}
	if (fShadow != NULL && (cx0 != 0 || cx1 != (int32_t) fPanelWidth)) {
		fShadowValid = false;
		fSrcShadowValid = false;
	}
	if (fThreads <= 1 || fDiff || fHelpersStarted + 1 < fThreads) {
		drawRows(&job, job.ry0, job.ry1, fBlendRow, fRowTmp);
		if (fShadow != NULL && !fFlip && !fDiff && cx0 == 0 && cx1 == (int32_t) fPanelWidth &&
		    job.ry0 == 0 && job.ry1 == (int32_t) fPanelHeight) {
			fShadowValid = true;
		}
		if (fullSrcMatch) {
			const size_t srcRowBytes = (size_t) fSrcShadowW * 4;
			if (job.useSrcShadow) {
				for (uint32_t r = 0; r < fSrcShadowH; r++) {
					if (fSrcRowDirty[r] != 0) {
						memcpy(fSrcShadow + (size_t) r * fSrcShadowW,
						    job.pixels + (size_t) r * job.stride, srcRowBytes);
					}
				}
			} else {
				for (uint32_t r = 0; r < fSrcShadowH; r++) {
					memcpy(fSrcShadow + (size_t) r * fSrcShadowW,
					    job.pixels + (size_t) r * job.stride, srcRowBytes);
				}
				fSrcShadowValid = true;
			}
		} else {
			fSrcShadowValid = false;
		}
		return;
	}
	/* shared out: the helpers take their rows, this thread the first share, then waits for them */
	IOLockLock(fHelperLock);
	fHelperJob = &job;
	fHelpersBusy = fThreads - 1;
	fHelperGeneration++;
	IOLockWakeup(fHelperLock, &fHelperGeneration, false);
	IOLockUnlock(fHelperLock);
	drawRows(&job, job.ry0, job.ry0 + (int32_t) ((int64_t) (job.ry1 - job.ry0) / fThreads), fBlendRow, fRowTmp);
	IOLockLock(fHelperLock);
	while (fHelpersBusy != 0) {
		IOLockSleep(fHelperLock, &fHelpersBusy, THREAD_UNINT);
	}
	IOLockUnlock(fHelperLock);
	if (fShadow != NULL && !fFlip && !fDiff && cx0 == 0 && cx1 == (int32_t) fPanelWidth &&
	    job.ry0 == 0 && job.ry1 == (int32_t) fPanelHeight) {
		fShadowValid = true;
	}
	if (fullSrcMatch) {
		const size_t srcRowBytes = (size_t) fSrcShadowW * 4;
		if (job.useSrcShadow) {
			for (uint32_t r = 0; r < fSrcShadowH; r++) {
				if (fSrcRowDirty[r] != 0) {
					memcpy(fSrcShadow + (size_t) r * fSrcShadowW,
					    job.pixels + (size_t) r * job.stride, srcRowBytes);
				}
			}
		} else {
			for (uint32_t r = 0; r < fSrcShadowH; r++) {
				memcpy(fSrcShadow + (size_t) r * fSrcShadowW,
				    job.pixels + (size_t) r * job.stride, srcRowBytes);
			}
			fSrcShadowValid = true;
		}
	} else {
		fSrcShadowValid = false;
	}
	__builtin_arm_dsb(0xf);
}

/*
 * How evenly the frames of the last seconds came: how many followed the one before within the
 * time of one refresh at 120, 60, 40 and 30 a second, and the times half and 95 in 100 of them
 * stayed under. With the lock held.
 */
void
IOMobileFramebuffer::reportFrameTimes(void)
{
	static const uint32_t limits[] = { 10, 18, 26, 35, FRAME_TIMES + 1 };
	uint32_t within[sizeof(limits) / sizeof(limits[0])] = { 0 }, total = 0, sum = 0, half = 0, most = 0;

	for (uint32_t ms = 0; ms <= FRAME_TIMES; ms++) {
		for (uint32_t i = 0; i < sizeof(limits) / sizeof(limits[0]); i++) {
			if (ms < limits[i]) {
				within[i] += fFrameTimes[ms];
				break;
			}
		}
		total += fFrameTimes[ms];
	}
	for (uint32_t ms = 0; ms <= FRAME_TIMES && total != 0; ms++) {
		sum += fFrameTimes[ms];
		if (half == 0 && 2 * sum >= total) {
			half = ms + 1;
		}
		if (most == 0 && 100 * sum >= 95 * total) {
			most = ms + 1;
		}
	}
	if (total != 0) {
		IOLog("MiniIOMobileFramebuffer: from one frame to the next: %u times under 10 ms, %u under 18, %u under 26, %u under 35, "
		    "%u longer (the longest %u ms); half under %u ms, 95 in 100 under %u ms; %u pauses\n", within[0], within[1],
		    within[2], within[3], within[4], fFrameLongest, half, most, fFramePauses);
	}
	/*
	 * And the whole run's so far, once a minute as a kept line: the five-second lines of a run
	 * somebody used by hand are gone from the log by its end (run 143, 26 October). Counted only
	 * from reports of 50 frames or more, which is something moving rather than the clock.
	 */
	{
		static uint32_t run[5], reports;

		if (total >= 50) {
			for (uint32_t i = 0; i < 5; i++) {
				run[i] += within[i];
			}
		}
		if (++reports % 12 == 0) {
			uint32_t all = run[0] + run[1] + run[2] + run[3] + run[4];

			hakios_keep("MiniIOMobileFramebuffer: busy frames so far: %u, %u%% within 18 ms; %u under 26, %u under 35, %u longer",
			    all, all ? (run[0] + run[1]) * 100 / all : 0, run[2], run[3], run[4]);
		}
	}
	bzero(fFrameTimes, sizeof(fFrameTimes));
	fFramePauses = fFrameLongest = 0;
}

/*
 * Boot-arg fbshot=SECONDS: the frame, 60 pixels wide, red green blue, in base64 on lines that begin
 * "fbshot N:" (tools/fbshot.py makes a picture of them): what the screen shows, for a run nobody
 * watches. Every minute from SECONDS of frames on, so that the end of the log has one.
 */
static void
shot_pixels(const uint8_t * base, uint32_t full_width, uint32_t full_height, uint32_t row_bytes, uint32_t across,
    uint32_t band, uint32_t bands)
{
	static const char digits[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
	static uint32_t shots;
	uint32_t step = full_width / across, width, height;
	uint8_t chunk[150];
	char line[204];
	unsigned used = 0;

	if (step == 0) {
		return;
	}
	width = full_width / step;
	height = full_height / step;
	/* one band of `bands` across the height: a wider picture than the log's end can keep whole, a third at a time */
	uint32_t first = bands > 1 ? height * band / bands : 0, last = bands > 1 ? height * (band + 1) / bands : height;
	uint32_t shot = os_atomic_inc(&shots, relaxed);
	IOLog("fbshot %u: begin %u %u (rows %u to %u of %u)\n", shot, width, last - first, first, last, height);
	for (uint32_t y = first; y < last; y++) {
		const uint32_t * row = (const uint32_t *) (base + (size_t) (y * step + step / 2) * row_bytes);

		for (uint32_t x = 0; x < width; x++) {
			uint32_t pixel = row[x * step + step / 2];      /* B G R A in memory */

			chunk[used++] = (pixel >> 16) & 0xff;
			chunk[used++] = (pixel >> 8) & 0xff;
			chunk[used++] = pixel & 0xff;
			if (used == sizeof(chunk) || (y == last - 1 && x == width - 1)) {
				unsigned n = 0;

				for (unsigned i = 0; i < used; i += 3) {
					uint32_t v = (uint32_t) chunk[i] << 16 | (i + 1 < used ? (uint32_t) chunk[i + 1] << 8 : 0) |
					    (i + 2 < used ? chunk[i + 2] : 0);

					line[n++] = digits[v >> 18 & 63];
					line[n++] = digits[v >> 12 & 63];
					line[n++] = digits[v >> 6 & 63];
					line[n++] = digits[v & 63];
				}
				line[n] = 0;
				IOLog("fbshot %u: %s\n", shot, line);
				used = 0;
			}
		}
	}
	IOLog("fbshot %u: end\n", shot);
}

#define FLICKER_W       40
#define FLICKER_H       200
static uint32_t flickerPics[3][FLICKER_W * FLICKER_H];  /* (the presenter's thread only) */
static uint32_t flickerNext, flickerKept, flickerFrames, flickerPixels;
static uint64_t flickerShot;

static inline uint32_t
pixel_apart(uint32_t a, uint32_t b)
{
	uint32_t d = 0;

	for (unsigned shift = 0; shift < 24; shift += 8) {
		int32_t x = (int32_t) (a >> shift & 0xff) - (int32_t) (b >> shift & 0xff);

		d += x < 0 ? -x : x;
	}
	return d;
}

static void
flicker(MiniIOSurface * s)
{
	uint32_t step = s->info.width / FLICKER_W, height, odd = 0, left = ~0u, top = ~0u, right = 0, bottom = 0;

	if (step == 0) {
		return;
	}
	height = s->info.height / step;
	height = height < FLICKER_H ? height : FLICKER_H;
	uint32_t * now = flickerPics[flickerNext % 3], * was = flickerPics[(flickerNext + 2) % 3],
	    * before = flickerPics[(flickerNext + 1) % 3];

	for (uint32_t y = 0; y < height; y++) {
		const uint32_t * row = (const uint32_t *) (s->pixels() + (size_t) (y * step + step / 2) * s->info.bytesPerRow);

		for (uint32_t x = 0; x < FLICKER_W; x++) {
			now[y * FLICKER_W + x] = row[x * step + step / 2];
		}
	}
	flickerNext++;
	if (flickerKept < 3) {
		flickerKept++;
		return;
	}
	/* `was` the odd one out: unlike the frame before it and the one after, and those two alike */
	for (uint32_t y = 0; y < height; y++) {
		for (uint32_t x = 0; x < FLICKER_W; x++) {
			uint32_t i = y * FLICKER_W + x;

			if (pixel_apart(was[i], before[i]) > 90 && pixel_apart(was[i], now[i]) > 90 &&
			    pixel_apart(before[i], now[i]) < 30) {
				odd++;
				left = x < left ? x : left;
				right = x > right ? x : right;
				top = y < top ? y : top;
				bottom = y > bottom ? y : bottom;
			}
		}
	}
	if (odd < 4) {
		return;
	}
	flickerFrames++;
	flickerPixels += odd;
	/* a pair of pictures a minute at most: the log keeps only its last 256 KB */
	uint64_t minute;

	nanoseconds_to_absolutetime(60 * NSEC_PER_SEC, &minute);
	if (flickerShot == 0 || mach_absolute_time() - flickerShot > minute) {
		flickerShot = mach_absolute_time();
		IOLog("MiniIOMobileFramebuffer: flicker: %u pixels of %u in a frame unlike the one before and after, within %u,%u to "
		    "%u,%u; the frame before, then the odd one:\n", odd, FLICKER_W * height, left, top, right, bottom);
		shot_pixels((const uint8_t *) before, FLICKER_W, height, FLICKER_W * 4, FLICKER_W, 0, 1);
		shot_pixels((const uint8_t *) was, FLICKER_W, height, FLICKER_W * 4, FLICKER_W, 0, 1);
	}
}

void
IOMobileFramebuffer::shot(MiniIOSurface * s)
{
	static uint32_t taken;

	shot_pixels(s->pixels(), s->info.width, s->info.height, s->info.bytesPerRow, gShotWidth ? gShotWidth : 60,
	    gShotBand == 4 ? taken++ % 3 : gShotBand ? gShotBand - 1 : 0, gShotBand ? 3 : 1);
}

/* SwapEnd: the swap is handed to the thread that puts frames on the panel, as soon as that has no other waiting. */
void
IOMobileFramebuffer::present(const uint8_t * swap)
{
	AbsoluteTime deadline;

	uint64_t now = mach_absolute_time(), period, pause;

	/* (a frame that is late on the panel was late here already, or it was not: for telling whose it is) */
	nanoseconds_to_absolutetime(NSEC_PER_SEC / refreshHz() * 5 / 4, &period);
	nanoseconds_to_absolutetime(FRAME_PAUSE * NSEC_PER_MSEC, &pause);
	clock_interval_to_deadline(SWAP_HELD_MS, kMillisecondScale, &deadline);
	if (gTouchLat) {
		hakios_tl("tl: s %u at %llu\n", swapWord(swap, SWAP_ID), micros(now));
	}
	/*
	 * Retain surfaces and snapshot their Mali pending fences OUTSIDE fSwapLock at SwapEnd
	 * (strictly after backboardd committed this frame and BEFORE it can submit the next
	 * frame for the alternate swap surface). This isolates each swap's GPU wait from
	 * subsequent VM-wide surface tagging on the other swap surface.
	 */
	MiniIOSurface * incoming[SWAP_LAYERS];
	struct minisurf_mali_snap incomingSnaps[SWAP_LAYERS];
	for (unsigned layer = 0; layer < SWAP_LAYERS; layer++) {
		uint32_t sid = swapWord(swap, SWAP_SURFACE(layer));

		incoming[layer] = sid != 0 ? MiniIOSurfaceCopy(sid) : NULL;
		hakios_mali_surface_snapshot_fences(incoming[layer], &incomingSnaps[layer]);
	}
	IOLockLock(fSwapLock);
	fSwapsReceived++;
	fStatSwapsLate += fSwapTime != 0 && now - fSwapTime > period && now - fSwapTime < pause;
	fSwapTime = now;
	auto swapBlocked = [&]() -> bool {
		if (fSwapsWaiting >= swapQueue()) {
			return true;
		}
		for (unsigned layer = 0; layer < SWAP_LAYERS; layer++) {
			uint32_t sid = swapWord(swap, SWAP_SURFACE(layer));
			if (sid == 0) continue;
			for (unsigned k = 0; k < fSwapsWaiting; k++) {
				unsigned qslot = (fSwapFirst + k) % SWAP_QUEUE;
				if (swapWord(fSwap[qslot], SWAP_SURFACE(layer)) == sid) {
					return true;
				}
			}
		}
		return false;
	};
	fStatHeld += swapBlocked();
	while (swapBlocked()) {
		if (IOLockSleepDeadline(fSwapLock, &fSwapsWaiting, deadline, THREAD_UNINT) == THREAD_TIMED_OUT &&
		    swapBlocked()) {
			fStatLost++;                    /* (the GPU has stopped answering: the frame before is waiting for it) */
			IOLockUnlock(fSwapLock);
			for (unsigned layer = 0; layer < SWAP_LAYERS; layer++) {
				hakios_mali_surface_drop_snapshot(&incomingSnaps[layer]);
				if (incoming[layer] != NULL) {
					MiniIOSurfaceDrop(incoming[layer]);
				}
			}
			return;
		}
	}
	unsigned slot = (fSwapFirst + fSwapsWaiting) % SWAP_QUEUE;
	{
		uint32_t inSid = swapWord(swap, SWAP_SURFACE(0));
		if (inSid != 0) {
			for (unsigned k = 0; k < fSwapsWaiting; k++) {
				unsigned qslot = (fSwapFirst + k) % SWAP_QUEUE;
				if (swapWord(fSwap[qslot], SWAP_SURFACE(0)) == inSid) {
					fDiagDupSid++;
					break;
				}
			}
		}
	}

	memcpy(fSwap[slot], swap, SWAP_SIZE);
	for (unsigned layer = 0; layer < SWAP_LAYERS; layer++) {
		fSwapSurfaces[slot][layer] = incoming[layer];
		fSwapSnaps[slot][layer] = incomingSnaps[layer];
		if (gSwapInUse) {
			MiniIOSurfaceUse(fSwapSurfaces[slot][layer], 1);
		}
	}
	fSwapsWaiting++;
	IOLockWakeup(fSwapLock, fSwap, true);
	IOLockUnlock(fSwapLock);
}

void
IOMobileFramebuffer::presenterMain(void * self, wait_result_t result __unused)
{
	((IOMobileFramebuffer *) self)->presenter();
}

void
IOMobileFramebuffer::presenter(void)
{
	static uint8_t swap[SWAP_SIZE];         /* (one thread) */
	MiniIOSurface * surfaces[SWAP_LAYERS];
	struct minisurf_mali_snap snaps[SWAP_LAYERS];

	for (;;) {
		IOLockLock(fSwapLock);
		while (fSwapsWaiting == 0) {
			IOLockSleep(fSwapLock, fSwap, THREAD_UNINT);
		}
		memcpy(swap, fSwap[fSwapFirst], SWAP_SIZE);
		memcpy(surfaces, fSwapSurfaces[fSwapFirst], sizeof(surfaces));
		memcpy(snaps, fSwapSnaps[fSwapFirst], sizeof(snaps));
		memset(fSwapSnaps[fSwapFirst], 0, sizeof(fSwapSnaps[fSwapFirst]));
		IOLockUnlock(fSwapLock);
		show(swap, surfaces, snaps);
		for (unsigned layer = 0; layer < SWAP_LAYERS; layer++) {
			if (surfaces[layer] != NULL) {
				if (gSwapInUse) {
					MiniIOSurfaceUse(surfaces[layer], -1);
				}
				MiniIOSurfaceDrop(surfaces[layer]);
			}
		}
		IOLockLock(fSwapLock);
		fSwapFirst = (fSwapFirst + 1) % SWAP_QUEUE;
		fSwapsWaiting--;
		IOLockWakeup(fSwapLock, &fSwapsWaiting, true);
		IOLockUnlock(fSwapLock);
		MiniIOSurfaceClearKept();               /* (the next frame is some milliseconds away) */
	}
}

/* A swap's surfaces onto the panel, once the GPU is done with them. */
void
IOMobileFramebuffer::show(const uint8_t * swap, MiniIOSurface ** surfaces, struct minisurf_mali_snap * snaps)
{
	uint32_t set = swapWord(swap, SWAP_LAYERS_SET);
	uint64_t began = mach_absolute_time(), nanos, ready, shown, drawn;
	uint32_t layers = 0;
	MiniIOSurface * recorded = NULL;
	bool report;

	for (unsigned layer = 0; layer < SWAP_LAYERS; layer++) {
		if (surfaces[layer] != NULL) {
			bool ok = hakios_mali_surface_wait_snapshot(surfaces[layer], &snaps[layer], SWAP_GPU_MS);
			if (ok && surfaces[layer]->drawn != 0) {
				ok = MiniIOSurfaceDrawn(surfaces[layer], SWAP_GPU_MS);
			}
			if (!ok) {
				for (unsigned rem = layer + 1; rem < SWAP_LAYERS; rem++) {
					hakios_mali_surface_drop_snapshot(&snaps[rem]);
				}
				IOLog("MiniIOMobileFramebuffer: swap %u: GPU wait failed for surface %u after %u ms; holding previous frame\n",
				    swapWord(swap, SWAP_ID), swapWord(swap, SWAP_SURFACE(layer)), SWAP_GPU_MS);
				fStatWaiting += mach_absolute_time() - began;
				return;
			}
		} else {
			hakios_mali_surface_drop_snapshot(&snaps[layer]);
		}
	}
	uint64_t gpuWaitAbs = mach_absolute_time() - began;
	fStatWaiting += gpuWaitAbs;
	began = ready = mach_absolute_time();
	if (gOnTheBeat) {
		uint64_t period, aim, next;

		nanoseconds_to_absolutetime(NSEC_PER_SEC / refreshHz(), &period);
		aim = period * 3 / 8;
		next = fReady;
		fReady = began;
		if (fBeat == 0 || began - next > period * 3 / 2) {
			fBeat = began;
		} else {
			for (next = fBeat + period; next < began; next += period) {
			}
			if (next - began > aim) {
				next -= (next - began - aim) / 8;
			} else {
				next += (aim - (next - began)) / 8;
			}
			clock_delay_until(next);
			fBeat = next;
			fStatOnBeat++;
			fStatBeatWait += mach_absolute_time() - began;
			began = mach_absolute_time();
		}
	}
	shown = began;
	IOLockLock(fLock);
	if (fLastFrame != 0) {
		absolutetime_to_nanoseconds(began - fLastFrame, &nanos);
		nanos /= NSEC_PER_MSEC;
		if (nanos >= FRAME_PAUSE) {
			fFramePauses++;
		} else {
			fFrameTimes[nanos < FRAME_TIMES ? nanos : FRAME_TIMES]++;
			fFrameLongest = nanos > fFrameLongest ? (uint32_t) nanos : fFrameLongest;
		}
	}
	fLastFrame = began;
	report = fSwapsShown < 8;
	if (report) {
		IOLog("MiniIOMobileFramebuffer: swap %u (#%u): surfaces %u %u %u %u, layers set 0x%x cleared 0x%x\n",
		    swapWord(swap, SWAP_ID), fSwapsShown, swapWord(swap, SWAP_SURFACE(0)), swapWord(swap, SWAP_SURFACE(1)),
		    swapWord(swap, SWAP_SURFACE(2)), swapWord(swap, SWAP_SURFACE(3)), set, swapWord(swap, SWAP_LAYERS_CLEARED));
	}
	if (report) {
		/*
		 * fb_disp again here, not only in start(). Called at start() the dump lands at about
		 * eighteen seconds, and by the time a run ends the kernel's message buffer has wrapped
		 * past it: a logbook pulled at the end began at eighty-seven seconds and the whole
		 * four megabytes held not one line of it. The first eight swaps are already logged for
		 * the same reason -- they are the part of a run that survives -- so the registers are
		 * read back alongside them.
		 */
		dispDump();
	}
	if (fFlip) {
		fBase = fFlipVA[fFront ^ 1] + fDrawOffset;
	}
	os_atomic_store(&fSwapDirtyRows, 0u, relaxed);
	os_atomic_store(&fSwapDirtyY0, ~0u, relaxed);
	os_atomic_store(&fSwapDirtyY1, 0u, relaxed);
	os_atomic_store(&fSwapDirtyX0, ~0u, relaxed);
	os_atomic_store(&fSwapDirtyX1, 0u, relaxed);
	bool directHolding = (fDirectHoldUntil != 0 && mach_absolute_time() < fDirectHoldUntil);
	if (!directHolding && fDirectNeedsRestore) {
		fDirectNeedsRestore = false;
		fDirectHoldUntil = 0;
		fDirectW = fDirectH = 0;
		fSrcShadowValid = false;
	}
	for (unsigned layer = 0; !directHolding && layer < SWAP_LAYERS; layer++) {
		uint32_t sid = swapWord(swap, SWAP_SURFACE(layer));
		uint32_t enabled = swapWord(swap, SWAP_ENABLED(layer));
		int32_t src[4], dst[4];
		MiniIOSurface * s;
		if (sid == 0) {
			/* the bottom layer taken away: nothing is shown, the screen is black */
			if (layer == 0 && (set & 1) && fGraphics) {
				fShadowValid = false;
				fSrcShadowValid = false;
				for (uint32_t y = 0; y < fPanelHeight; y++) {
					bzero(fBase + (size_t) y * fRowBytes, (size_t) fPanelWidth * 4);
				}
			}
			continue;
		}
		memcpy(src, swap + SWAP_SOURCE(layer), sizeof(src));
		memcpy(dst, swap + SWAP_DEST(layer), sizeof(dst));
		/*
		 * 20F66 IOMobileFramebufferSwapSetLayer leaves SID populated and enabled=0 with
		 * zeroed src/dst when a layer is clipped empty; do not let drawLayer() turn that
		 * empty clip into a full-surface / full-display redraw.
		 */
		if (enabled == 0 && (src[2] <= 0 || src[3] <= 0 || dst[2] <= 0 || dst[3] <= 0)) {
			if (report) {
				IOLog("MiniIOMobileFramebuffer: swap %u layer %u: surface %u skipped (enabled=0 empty clip)\n",
				    swapWord(swap, SWAP_ID), layer, sid);
			}
			continue;
		}
		layers |= 1u << layer;
		/* the frames' surfaces: is it a few, in turn? */
		for (unsigned i = 0; layer == 0 && i < 8; i++) {
			if (fStatSurfaces[i] == 0 || fStatSurfaces[i] == sid) {
				fStatSurfaces[i] = sid;
				break;
			}
		}
		s = surfaces[layer];
		if (report) {
			IOLog("MiniIOMobileFramebuffer: swap %u layer %u: surface %u%s (en=%u %ux%u '%c%c%c%c') "
			    "from %d,%d %dx%d to %d,%d %dx%d, layers set 0x%x\n", swapWord(swap, SWAP_ID), layer, sid,
			    s ? "" : " MISSING", enabled, s ? s->info.width : 0, s ? s->info.height : 0,
			    s ? (int) (s->info.pixelFormat >> 24 & 0xff) : '?', s ? (int) (s->info.pixelFormat >> 16 & 0xff) : '?',
			    s ? (int) (s->info.pixelFormat >> 8 & 0xff) : '?', s ? (int) (s->info.pixelFormat & 0xff) : '?',
			    src[0], src[1], src[2], src[3], dst[0], dst[1], dst[2], dst[3], set);
		}
		if (s == NULL) {
			continue;
		}
		if (s->info.bytesPerElement == 4 && s->info.planeCount == 0) {
			if (!fGraphics) {
				/* the first picture: the kernel's text console must stop drawing over it */
				fGraphics = true;
				PE_initialize_console(NULL, kPEGraphicsMode);
			}
			if (gDispDump != 0 && (layer != 0 || src[0] != 0 || src[1] != 0 || src[2] != (int32_t) fWidth ||
			    src[3] != (int32_t) fHeight || dst[0] != 0 || dst[1] != 0 || dst[2] != (int32_t) fWidth ||
			    dst[3] != (int32_t) fHeight)) {
				if (fBadRectSwaps < 8) {
					IOLog("MiniIOMobileFramebuffer: fb_peek: unusual swap %u layer %u sid %u src=%d,%d %dx%d dst=%d,%d %dx%d\n",
					    swapWord(swap, SWAP_ID), layer, sid, src[0], src[1], src[2], src[3], dst[0], dst[1], dst[2], dst[3]);
				}
				fBadRectSwaps++;
			}
			drawLayer(s, src, dst);
			if (layer == 0) {
				recorded = s;   /* (recorded once the frame is in the panel's memory: see below) */
			}
		}
	}
	if (fFlip) {
		finishFlip();
	}
	drawn = mach_absolute_time();
	{
		uint32_t tlh = 2166136261u, trh = 2166136261u;
		if (fShadow != NULL && fShadowValid && fPanelWidth >= 1080 && fPanelHeight >= 150) {
			for (uint32_t y = 30; y < 140; y += 2) {
				const uint32_t * r = fShadow + (size_t) y * fPanelWidth;
				for (uint32_t x = 0; x < 540; x += 4) tlh = (tlh ^ r[x]) * 16777619u;
				for (uint32_t x = 540; x < 1080; x += 4) trh = (trh ^ r[x]) * 16777619u;
			}
			if (fDiagCount >= 2 && tlh == fDiagLastTL[0] && tlh != fDiagLastTL[1]) fDiagTLPingPong++;
			if (fDiagCount >= 2 && trh == fDiagLastTR[0] && trh != fDiagLastTR[1]) fDiagTRPingPong++;
			fDiagLastTL[0] = fDiagLastTL[1]; fDiagLastTL[1] = tlh;
			fDiagLastTR[0] = fDiagLastTR[1]; fDiagLastTR[1] = trh;
		}
		IOLockLock(fSwapLock);
		unsigned curWait = fSwapsWaiting;
		uint32_t curDup = fDiagDupSid;
		IOLockUnlock(fSwapLock);
		FbDiagEntry &e = fDiagRing[fDiagCount & 15u];
		e.swapId = swapWord(swap, SWAP_ID);
		e.sid = swapWord(swap, SWAP_SURFACE(0));
		e.waiting = curWait;
		e.dupSid = curDup;
		e.gpuWaitUs = (uint32_t) micros(gpuWaitAbs);
		e.drawUs = (uint32_t) micros(drawn - shown);
		e.dirtyRows = os_atomic_load(&fSwapDirtyRows, relaxed);
		uint32_t y0 = os_atomic_load(&fSwapDirtyY0, relaxed), y1 = os_atomic_load(&fSwapDirtyY1, relaxed);
		uint32_t x0 = os_atomic_load(&fSwapDirtyX0, relaxed), x1 = os_atomic_load(&fSwapDirtyX1, relaxed);
		e.y0 = y0 < 65535u ? (uint16_t) y0 : 0;
		e.y1 = y1 < 65535u ? (uint16_t) y1 : 0;
		e.x0 = x0 < 65535u ? (uint16_t) x0 : 0;
		e.x1 = x1 < 65535u ? (uint16_t) x1 : 0;
		e.tlHash = tlh;
		e.trHash = trh;
		fDiagCount++;
	}
	if (recorded != NULL) {
		record(recorded);
	}
	if (recorded != NULL && gFlicker) {
		flicker(recorded);
	}
	fSwapsShown++;
	if (gTouchLat) {
		hakios_tl("tl: v %u ready %llu shown %llu done %llu\n", swapWord(swap, SWAP_ID), micros(ready), micros(shown),
		    micros(drawn));
	}
	if (layers != fLayersShown) {
		IOLog("MiniIOMobileFramebuffer: swap #%u: surfaces in layers 0x%x now (0x%x before): %u %u %u %u\n", fSwapsShown, layers,
		    fLayersShown, swapWord(swap, SWAP_SURFACE(0)), swapWord(swap, SWAP_SURFACE(1)), swapWord(swap, SWAP_SURFACE(2)),
		    swapWord(swap, SWAP_SURFACE(3)));
		fLayersShown = layers;
	}

	/* every five seconds in which something was drawn: how many frames, and what each cost here */
	fStatFrames++;
	fStatDrawing += mach_absolute_time() - began;
	if (fStatSince == 0) {
		fStatSince = began;
	}
	absolutetime_to_nanoseconds(mach_absolute_time() - fStatSince, &nanos);
	if (nanos >= 5 * NSEC_PER_SEC) {
		uint64_t drawing, waiting, beat;
		unsigned different;

		absolutetime_to_nanoseconds(fStatDrawing, &drawing);
		absolutetime_to_nanoseconds(fStatWaiting, &waiting);
		absolutetime_to_nanoseconds(fStatBeatWait, &beat);
		/* the first few reports only: the measurement holds interrupts off for a millisecond */
		static unsigned measured;

		if (measured < 8) {
			int core;
			uint32_t mhz = hakios_core_mhz(&core);

			measured++;
			hakios_keep("MiniIOMobileFramebuffer: core %d runs at %u MHz", core, mhz);
		}
		IOLog("MiniIOMobileFramebuffer: %u frames in %llu ms (%llu a second), %llu us each in the driver, after %llu us "
		    "waiting for the GPU and, %u of them, %llu us for the next refresh; %u swaps waited for the frame before, "
		    "%u gave up; %u swaps came a refresh late themselves\n", fStatFrames, nanos / NSEC_PER_MSEC,
		    fStatFrames * NSEC_PER_SEC / nanos, drawing / fStatFrames / NSEC_PER_USEC,
		    waiting / fStatFrames / NSEC_PER_USEC, fStatOnBeat, fStatOnBeat ? beat / fStatOnBeat / NSEC_PER_USEC : 0,
		    fStatHeld, fStatLost, fStatSwapsLate);
		dispReport();
		if (gShotPanel == 2 && fRowBytes <= vinfo.v_rowbytes) {
			IOLog("MiniIOMobileFramebuffer: fbshot panel memory after swap %u\n", swapWord(swap, SWAP_ID));
			shot_pixels(fBase - fDrawOffset, fPanelWidth, fPanelHeight, fRowBytes, 90, 0, 3);
		}
		if (recorded != NULL) {
			/* what this frame looks like, for a run nobody watches: its average colour, and how much of it is not black */
			uint64_t sum[3] = { 0, 0, 0 };
			uint32_t lit = 0, samples = 0;

			for (uint32_t y = recorded->info.height / 64; y < recorded->info.height; y += recorded->info.height / 32) {
				const uint32_t * row = (const uint32_t *) (recorded->pixels() + (size_t) y * recorded->info.bytesPerRow);

				for (uint32_t x = recorded->info.width / 32; x < recorded->info.width; x += recorded->info.width / 16) {
					uint32_t pixel = row[x];        /* B G R A in memory */

					sum[0] += (pixel >> 16) & 0xff;
					sum[1] += (pixel >> 8) & 0xff;
					sum[2] += pixel & 0xff;
					lit += ((pixel >> 16) & 0xff) + ((pixel >> 8) & 0xff) + (pixel & 0xff) > 48;
					samples++;
				}
			}
			if (samples != 0) {
				IOLog("MiniIOMobileFramebuffer: this frame on average red %llu green %llu blue %llu; %u%% of it not black\n",
				    sum[0] / samples, sum[1] / samples, sum[2] / samples, lit * 100 / samples);
			}
			uint32_t every = gShotEvery >= 5 ? gShotEvery / 5 : 1;

			if (gShot != 0 && ++fShotStats >= gShot / 5 && (fShotStats - gShot / 5) % every == 0) {
				shot(recorded);
			}
		}
		fStatSwapsLate = 0;
		for (different = 0; different < 8 && fStatSurfaces[different] != 0; different++) {
		}
		if (different == 8 && fStatFrames > 8) {
			uint32_t made, freed, again;
			uint64_t making, freeing;

			/* (CoreAnimation has made itself a new surface for every frame: see "the frames' surfaces" above) */
			MiniIOSurfaceCost(&made, &making, &freed, &freeing, &again);
			IOLog("MiniIOMobileFramebuffer: the frames came in surfaces %u, %u, %u, %u, %u and on, none twice; in that time "
			    "%u surfaces of all kinds were made, in %llu us each (%u of them of memory kept from one before), and %u "
			    "freed, in %llu us each\n", fStatSurfaces[0], fStatSurfaces[1], fStatSurfaces[2], fStatSurfaces[3],
			    fStatSurfaces[4], made, making, again, freed, freeing);
		}
		bzero(fStatSurfaces, sizeof(fStatSurfaces));
		fStatHeld = fStatLost = fStatOnBeat = 0;
		fStatWaiting = fStatBeatWait = 0;
		reportFrameTimes();
		if (gFlicker) {
			/* (and the run's total, which the last of these lines carries past the log's lost middle) */
			static uint32_t flickeredAll, framesAll;

			flickeredAll += flickerFrames;
			framesAll += fStatFrames;
			IOLog("MiniIOMobileFramebuffer: %u frames flickered (unlike the frames before and after), %u pixels of the "
			    "small picture each; %u of %u frames so far\n", flickerFrames, flickerFrames ? flickerPixels / flickerFrames : 0,
			    flickeredAll, framesAll);
			flickerFrames = flickerPixels = 0;
		}
		if (fDiff) {
			IOLog("MiniIOMobileFramebuffer: %llu pixels of the panel changed a frame, all within %u,%u to %u,%u\n",
			    fDiffPixels / fStatFrames, fDiffLeft, fDiffTop, fDiffRight, fDiffBottom);
			fDiffPixels = 0;
			fDiffLeft = fDiffTop = ~0u;
			fDiffRight = fDiffBottom = 0;
		}
		fStatFrames = 0;
		fStatDrawing = 0;
		fStatSince = 0;
	}
	IOLockUnlock(fLock);
}

extern "C" size_t
hakios_fb_diag_format(char * buf, size_t sz)
{
	IOMobileFramebuffer * fb = gPrimaryFB;
	if (buf == NULL || sz == 0) return 0;
	if (fb == NULL) {
		return (size_t) snprintf(buf, sz, "fb_diag: no primary fb");
	}
	IOLockLock(fb->fLock);
	uint32_t cnt = fb->fDiagCount;
	uint32_t dup = fb->fDiagDupSid;
	uint32_t tlpp = fb->fDiagTLPingPong;
	uint32_t trpp = fb->fDiagTRPingPong;
	uint32_t direct = fb->fDirectShows;
	uint32_t qsz = swapQueue();
	uint32_t th = fb->fThreads;
	uint64_t dw = os_atomic_load(&fb->fDirtyWritten, relaxed);
	uint64_t ds = os_atomic_load(&fb->fDirtySkipped, relaxed);
	uint64_t fs = os_atomic_load(&fb->fSrcRowFastSkip, relaxed);
	IOMobileFramebuffer::FbDiagEntry snap[12];
	uint32_t n = cnt < 12 ? cnt : 12;
	for (uint32_t i = 0; i < n; i++) {
		snap[i] = fb->fDiagRing[(cnt - n + i) & 15u];
	}
	IOLockUnlock(fb->fLock);
	size_t off = (size_t) snprintf(buf, sz,
	    "fb_diag: cnt=%u q=%u th=%u dup_sid=%u tl_pp=%u tr_pp=%u direct=%u dirty=%llu/%llu src_skip=%llu\n",
	    cnt, qsz, th, dup, tlpp, trpp, direct, (unsigned long long) dw, (unsigned long long) (dw + ds),
	    (unsigned long long) fs);
	for (uint32_t i = 0; i < n && off + 1 < sz; i++) {
		const auto &e = snap[i];
		off += (size_t) snprintf(buf + off, sz - off,
		    "  sw=%u sid=%u w=%u gpu=%uus drw=%uus drow=%u box=(%u,%u..%u,%u) tl=%04x tr=%04x\n",
		    e.swapId, e.sid, e.waiting, e.gpuWaitUs, e.drawUs, e.dirtyRows,
		    e.x0, e.y0, e.x1, e.y1, e.tlHash & 0xffffu, e.trHash & 0xffffu);
	}
	return off;
}

/* * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * */

class IOMobileFramebufferUserClient : public IOUserClient
{
	OSDeclareDefaultStructors(IOMobileFramebufferUserClient);

	task_t                  fTask;
	IOMobileFramebuffer *   fOwner;
	IOLock *                fLock;
	mach_port_t             fPorts[kFBNotifyTypes];
	mach_vm_address_t       fCallbacks[kFBNotifyTypes];
	io_user_reference_t     fRefcons[kFBNotifyTypes];
	thread_call_t           fVSyncCall;
	uint64_t                fVSyncCount;
	uint64_t                fVSyncTime;             /* when the refresh being waited for is due */
	bool                    fVSyncRunning;
	bool                    fClosed;

	static void vsyncFired(thread_call_param_t self, thread_call_param_t unused);
	void vsync(void);
	void armVSync(void);

public:
	virtual bool initWithTask(task_t owningTask, void * securityID, UInt32 type, OSDictionary * properties) APPLE_KEXT_OVERRIDE;
	virtual bool start(IOService * provider) APPLE_KEXT_OVERRIDE;
	virtual IOReturn clientClose(void) APPLE_KEXT_OVERRIDE;
	virtual void free(void) APPLE_KEXT_OVERRIDE;
	virtual IOReturn registerNotificationPort(mach_port_t port, UInt32 type, io_user_reference_t refCon) APPLE_KEXT_OVERRIDE;
	virtual IOReturn externalMethod(uint32_t selector, IOExternalMethodArguments * args,
	    IOExternalMethodDispatch * dispatch, OSObject * target, void * reference) APPLE_KEXT_OVERRIDE;
};

OSDefineMetaClassAndStructors(IOMobileFramebufferUserClient, IOUserClient);

bool
IOMobileFramebufferUserClient::initWithTask(task_t owningTask, void * securityID, UInt32 type, OSDictionary * properties)
{
	if (!IOUserClient::initWithTask(owningTask, securityID, type, properties)) {
		return false;
	}
	fTask = owningTask;
	return true;
}

bool
IOMobileFramebufferUserClient::start(IOService * provider)
{
	fOwner = OSDynamicCast(IOMobileFramebuffer, provider);
	if (fOwner == NULL || !IOUserClient::start(provider)) {
		return false;
	}
	fLock = IOLockAlloc();
	fVSyncCall = thread_call_allocate(&IOMobileFramebufferUserClient::vsyncFired, this);
	return fLock != NULL && fVSyncCall != NULL;
}

IOReturn
IOMobileFramebufferUserClient::clientClose(void)
{
	if (fLock != NULL) {
		IOLockLock(fLock);
		fClosed = true;
		IOLockUnlock(fLock);
	}
	if (fVSyncCall != NULL) {
		thread_call_cancel_wait(fVSyncCall);
	}
	if (!isInactive()) {
		terminate();
	}
	return kIOReturnSuccess;
}

void
IOMobileFramebufferUserClient::free(void)
{
	if (fVSyncCall != NULL) {
		thread_call_cancel_wait(fVSyncCall);
		thread_call_free(fVSyncCall);
		fVSyncCall = NULL;
	}
	for (unsigned i = 0; i < kFBNotifyTypes; i++) {
		if (fPorts[i] != NULL) {
			releaseNotificationPort(fPorts[i]);
			fPorts[i] = NULL;
		}
	}
	if (fLock != NULL) {
		IOLockFree(fLock);
		fLock = NULL;
	}
	IOUserClient::free();
}

IOReturn
IOMobileFramebufferUserClient::registerNotificationPort(mach_port_t port, UInt32 type, io_user_reference_t refCon)
{
	mach_port_t old;

	IOLog("MiniIOMobileFramebuffer: notification port for type %u\n", (unsigned) type);
	if (type >= kFBNotifyTypes) {
		return kIOReturnBadArgument;
	}
	IOLockLock(fLock);
	old = fPorts[type];
	fPorts[type] = port;
	IOLockUnlock(fLock);
	if (old != NULL) {
		releaseNotificationPort(old);
	}
	return kIOReturnSuccess;
}

void
IOMobileFramebufferUserClient::vsyncFired(thread_call_param_t self, thread_call_param_t unused)
{
	((IOMobileFramebufferUserClient *) self)->vsync();
}

/* With the lock held. */
void
IOMobileFramebufferUserClient::armVSync(void)
{
	uint64_t period, now = mach_absolute_time();

	/* one refresh after the last, not after whenever we got round to this: the rate does not drift */
	nanoseconds_to_absolutetime(NSEC_PER_SEC / refreshHz(), &period);
	fVSyncTime += period;
	if (fVSyncTime <= now || fVSyncTime > now + 2 * period) {
		fVSyncTime = now + period;
	}
	thread_call_enter_delayed(fVSyncCall, fVSyncTime);
}

/*
 * One refresh: tell the client, which gets three 64-bit numbers as six 32-bit halves --
 * the time of this refresh, the same again (the time it was presented), and a counter.
 */
void
IOMobileFramebufferUserClient::vsync(void)
{
	OSAsyncReference64 ref;
	io_user_reference_t args[6];
	uint64_t now;

	IOLockLock(fLock);
	now = fVSyncTime;
	if (fClosed || fCallbacks[kFBNotifyVSync] == 0 || fPorts[kFBNotifyVSync] == NULL) {
		fVSyncRunning = false;
	} else {
		fVSyncCount++;
		setAsyncReference64(ref, fPorts[kFBNotifyVSync], fCallbacks[kFBNotifyVSync], fRefcons[kFBNotifyVSync], fTask);
		args[0] = (uint32_t) now;
		args[1] = now >> 32;
		args[2] = (uint32_t) now;
		args[3] = now >> 32;
		args[4] = (uint32_t) fVSyncCount;
		args[5] = fVSyncCount >> 32;
		armVSync();
		/*
		 * sent with the lock held: registerNotificationPort() swaps the port under this lock and
		 * only then lets go of the old one, so the port in `ref` cannot be released while it is sent to
		 * (the send does not wait: a full queue drops the message)
		 */
		sendAsyncResult64WithOptions(ref, kIOReturnSuccess, args, 6, kIOUserNotifyOptionCanDrop);
	}
	IOLockUnlock(fLock);
}

IOReturn
IOMobileFramebufferUserClient::externalMethod(uint32_t selector, IOExternalMethodArguments * args,
    IOExternalMethodDispatch * dispatch, OSObject * target, void * reference)
{
	const uint64_t * in = args->scalarInput;
	uint64_t * out = args->scalarOutput;
	MiniIOSurface * s;

	if (selector < 128 && gFBCalls[selector] < gFBTrace) {
		char procname[32] = "?";

		gFBCalls[selector]++;
		proc_selfname(procname, sizeof(procname));
		IOLog("MiniIOMobileFramebuffer: %s[%d] selector %u (scalars %u in [0x%llx 0x%llx 0x%llx 0x%llx], %u out; "
		    "structure %u in, %u out)\n", procname, proc_selfpid(), selector, args->scalarInputCount,
		    args->scalarInputCount > 0 ? in[0] : 0, args->scalarInputCount > 1 ? in[1] : 0,
		    args->scalarInputCount > 2 ? in[2] : 0, args->scalarInputCount > 3 ? in[3] : 0, args->scalarOutputCount,
		    args->structureInputSize, args->structureOutputSize);
	}

	switch (selector) {
	case kFBMethodGetDisplaySize:                   /* out: width, height */
		if (args->scalarOutputCount < 2) {
			return kIOReturnBadArgument;
		}
		out[0] = fOwner->fWidth;
		out[1] = fOwner->fHeight;
		args->scalarOutputCount = 2;
		return kIOReturnSuccess;

	case kFBMethodGetID:
		if (args->scalarOutputCount < 1) {
			return kIOReturnBadArgument;
		}
		out[0] = 1;
		args->scalarOutputCount = 1;
		return kIOReturnSuccess;

	case kFBMethodGetDotPitch:                      /* out: pixels per inch */
		if (args->scalarOutputCount < 1) {
			return kIOReturnBadArgument;
		}
		out[0] = kFBDotsPerInch * fOwner->fWidth / kFBDefaultWidth;
		args->scalarOutputCount = 1;
		return kIOReturnSuccess;

	case kFBMethodGetLayerDefaultSurface:           /* in: size wanted (or 0, 0); out: a send right for the surface */
		if (args->scalarOutputCount < 1) {
			return kIOReturnBadArgument;
		}
		s = fOwner->defaultSurface();
		if (s == NULL) {
			return kIOReturnNoMemory;
		}
		out[0] = MiniIOSurfaceMakeSendRight(fTask, s);
		args->scalarOutputCount = 1;
		return out[0] != 0 ? kIOReturnSuccess : kIOReturnNoMemory;

	case kFBMethodSwapBegin:                        /* out: the number of the new swap */
		if (args->scalarOutputCount < 1) {
			return kIOReturnBadArgument;
		}
		out[0] = OSIncrementAtomic(&fOwner->fSwapID) + 1;
		args->scalarOutputCount = 1;
		return kIOReturnSuccess;

	case kFBMethodSwapEnd:
		if (args->structureInput == NULL || args->structureInputSize < SWAP_SIZE) {
			IOLog("MiniIOMobileFramebuffer: swap request of %u bytes, expected %u\n", args->structureInputSize, SWAP_SIZE);
			return kIOReturnBadArgument;
		}
		fOwner->present((const uint8_t *) args->structureInput);
		return kIOReturnSuccess;

	case kFBMethodSwapWait:                         /* a swap is on the screen as soon as it is made */
		if (gTouchLat) {
			hakios_tl("tl: w %llu %#llx %#llx at %llu\n", args->scalarInputCount > 0 ? in[0] : 0,
			    args->scalarInputCount > 1 ? in[1] : 0, args->scalarInputCount > 2 ? in[2] : 0, micros(mach_absolute_time()));
		}
		return kIOReturnSuccess;
	case kFBMethodSwapSignal:
	case kFBMethodSwapCancel:
	case kFBMethodSwapCancelAll:
	case kFBMethodRequestPowerChange:
	case kFBMethodChangeFrameInfo:
		return kIOReturnSuccess;

	case kFBMethodNotifications:                    /* in: callback (0 = off), its argument, type, 0 */
		if (args->scalarInputCount < 3 || in[2] >= kFBNotifyTypes) {
			return kIOReturnBadArgument;
		}
		IOLockLock(fLock);
		fCallbacks[in[2]] = in[0];
		fRefcons[in[2]] = in[1];
		if (in[2] == kFBNotifyVSync && in[0] != 0 && !fVSyncRunning && !fClosed) {
			fVSyncRunning = true;
			armVSync();
		}
		IOLockUnlock(fLock);
		return kIOReturnSuccess;

	case kFBMethodSupportedFrameInfo:               /* in: type; out: how many, and their tags: none */
		if (args->scalarOutputCount >= 1) {
			out[0] = 0;
			args->scalarOutputCount = 1;
		}
		if (args->structureOutput != NULL) {
			bzero(args->structureOutput, args->structureOutputSize);
		}
		return kIOReturnSuccess;

	case kFBMethodGetBlock:                         /* in: which block; out: its bytes */
		if (args->structureOutput == NULL) {
			return kIOReturnBadArgument;
		}
		bzero(args->structureOutput, args->structureOutputSize);
		if (args->scalarInputCount >= 1 && in[0] == 0x40 && args->structureOutputSize >= 12) {
			/* the current mode: its colour and timing identifiers */
			uint32_t ids[2] = { kFBColorID, kFBTimingID };

			memcpy((uint8_t *) args->structureOutput + 4, ids, sizeof(ids));
		}
		return kIOReturnSuccess;

	case kFBMethodGetCurrentAbsoluteTime:
		if (args->scalarOutputCount < 1) {
			return kIOReturnBadArgument;
		}
		out[0] = mach_absolute_time();
		args->scalarOutputCount = 1;
		return kIOReturnSuccess;

	default:
		break;
	}

	if (selector < 128 && !(gFBLogged[selector / 64] & (1ULL << (selector % 64)))) {
		gFBLogged[selector / 64] |= 1ULL << (selector % 64);
		IOLog("MiniIOMobileFramebuffer: selector %u not implemented (scalars %u in [0x%llx 0x%llx 0x%llx], %u out; "
		    "structure %u in, %u out)\n", selector, args->scalarInputCount, args->scalarInputCount > 0 ? in[0] : 0,
		    args->scalarInputCount > 1 ? in[1] : 0, args->scalarInputCount > 2 ? in[2] : 0, args->scalarOutputCount,
		    args->structureInputSize, args->structureOutputSize);
	}
	/* a request that only sets something is accepted; one that wants an answer gets zeros */
	if (args->scalarOutputCount != 0) {
		bzero(out, args->scalarOutputCount * sizeof(out[0]));
	}
	if (args->structureOutput != NULL && args->structureOutputSize != 0) {
		bzero(args->structureOutput, args->structureOutputSize);
	}
	return kIOReturnSuccess;
}

/* * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * */

/*
 * IOMobileFramebuffer.framework counts the displays it should wait for by looking for
 * children of /arm-io in the device tree whose device_type is "display-subsystem".
 */
static void
publishDisplayNode(void)
{
	IORegistryEntry * armio = IORegistryEntry::fromPath("/arm-io", gIODTPlane);
	IORegistryEntry * node;
	OSDictionary * props;
	OSData * data;

	if (armio == NULL) {
		IOLog("MiniIOMobileFramebuffer: no /arm-io in the device tree\n");
		return;
	}
	node = OSTypeAlloc(IORegistryEntry);
	props = OSDictionary::withCapacity(4);
	if (node != NULL && props != NULL) {
		data = OSData::withBytes("display-subsystem", sizeof("display-subsystem"));
		props->setObject("device_type", data);
		OSSafeReleaseNULL(data);
		data = OSData::withBytes("redwood,framebuffer", sizeof("redwood,framebuffer"));
		props->setObject("compatible", data);
		OSSafeReleaseNULL(data);
		data = OSData::withBytes("disp0", sizeof("disp0"));
		props->setObject("name", data);
		OSSafeReleaseNULL(data);
		if (node->init(props)) {
			node->setName("disp0");
			node->attachToParent(armio, gIODTPlane);
		}
	}
	OSSafeReleaseNULL(props);
	OSSafeReleaseNULL(node);
	armio->release();
}

/*
 * The graphics accelerator. There is none, but CoreAnimation waits half a minute for a
 * service of this class to appear before it looks for a GPU at all (once per process). An
 * accelerator without the properties that name its Metal and OpenGL ES drivers is passed
 * over by both, which leaves CoreAnimation with its software renderer, as before.
 *
 * With boot-arg metal=1 a user process may put those two properties here, which is the whole
 * of what keeps Metal from finding our driver; see setProperties below, and docs/metal.md 10.31
 * (10.14 for the measurement that made it a boot-arg).
 */

/* Metal's step 2 reads exactly these two, in this order, off this service (docs/metal.md 1). */
#define kAcceleratorPluginNameKey      "MetalPluginName"
#define kAcceleratorPluginClassNameKey "MetalPluginClassName"

static bool gAcceleratorTakesProperties;        /* boot-arg metal=1 */

class IOAcceleratorES : public IOService
{
	OSDeclareDefaultStructors(IOAcceleratorES);

public:
	virtual IOReturn setProperties(OSObject * properties) APPLE_KEXT_OVERRIDE;
};

OSDefineMetaClassAndStructors(IOAcceleratorES, IOService);

/*
 * Switch Metal's own device discovery on, from user space: IORegistryEntrySetCFProperties() with
 * MetalPluginName and MetalPluginClassName. Metal reads the first (getMetalPluginClassForService,
 * 0x181a39ba4), builds "/System/Library/Extensions/" + it + ".bundle", opens that with NSBundle
 * and takes the class the second names; with the first missing it returns nil before it even
 * reads the second, and that single `cbz` is where the chain breaks on this port today.
 *
 * This method is the only thing that was in the way. IORegistryEntry::setProperties is
 * "return kIOReturnUnsupported" (IORegistryEntry.cpp) and IOService does not override it; the
 * MAC check in front of the call has no policy to ask, because this kernel registers no iokit
 * hook (bsd/kern/kern_minimac.c); and this service carries no property whitelist.
 *
 * Why it is gated on a boot-arg, which is a measured risk and not caution in general
 * (docs/metal.md 10.14): the conditions Metal puts on a device object are asserts, not soft
 * refusals (10.2-10.3). A process that asks Metal and is handed a half-made device does not
 * degrade to another renderer -- it aborts ("Assertion failed: ([self
 * conformsToProtocol:@protocol(MTLDeviceSPI)])", "failed assertion _limits.maxColorAttachments
 * > 0"), and an aborting daemon is restarted by launchd, which is a loop. Published instead at
 * registerService() time, the properties would exist before launchd, backboardd and SpringBoard
 * are born, so each of the three would take the Metal road on its first call, with nobody left
 * to read the log. Behind a boot-arg, a machine that has them is a machine booted on purpose to
 * have them, and the first such boot is meant to be RC=rc.ios, where launchd is never born.
 *
 * An empty string removes a property rather than setting it. That is the way out of the loop
 * above without a reboot: the properties live only in the registry, so processes started after
 * they are gone go back to the software road.
 *
 * Everything else is refused, and refused whole, before anything is set: every process on the
 * machine can reach this method and the only thing it exists for is this one switch.
 */
IOReturn
IOAcceleratorES::setProperties(OSObject * properties)
{
	OSDictionary * dict = OSDynamicCast(OSDictionary, properties);
	OSCollectionIterator * keys;
	OSObject * next;
	char who[32] = "?";

	if (!gAcceleratorTakesProperties) {
		static unsigned said;

		if (said++ < 4) {
			proc_selfname(who, sizeof(who));
			IOLog("IOAcceleratorES: %s asks to set properties on it; boot-arg metal=1 was not given\n", who);
		}
		return kIOReturnUnsupported;
	}
	if (dict == NULL || dict->getCount() == 0) {
		return kIOReturnBadArgument;
	}
	keys = OSCollectionIterator::withCollection(dict);
	if (keys == NULL) {
		return kIOReturnNoMemory;
	}
	proc_selfname(who, sizeof(who));
	while ((next = keys->getNextObject()) != NULL) {
		const OSSymbol * key = OSDynamicCast(OSSymbol, next);

		if (key == NULL || (!key->isEqualTo(kAcceleratorPluginNameKey) &&
		    !key->isEqualTo(kAcceleratorPluginClassNameKey))) {
			IOLog("IOAcceleratorES: refusing what %s sent: only " kAcceleratorPluginNameKey " and "
			    kAcceleratorPluginClassNameKey " are taken here\n", who);
			keys->release();
			return kIOReturnUnsupported;
		}
		if (OSDynamicCast(OSString, dict->getObject(key)) == NULL) {
			IOLog("IOAcceleratorES: refusing \"%s\" from %s: Metal reads it as a CFString\n",
			    key->getCStringNoCopy(), who);
			keys->release();
			return kIOReturnBadArgument;
		}
	}
	keys->reset();
	while ((next = keys->getNextObject()) != NULL) {
		const OSSymbol * key = OSDynamicCast(OSSymbol, next);
		OSString * value = OSDynamicCast(OSString, dict->getObject(key));

		if (value->getLength() == 0) {
			removeProperty(key);
			IOLog("IOAcceleratorES: %s removed by %s\n", key->getCStringNoCopy(), who);
		} else if (setProperty(key, value)) {
			IOLog("IOAcceleratorES: %s = %s, set by %s\n", key->getCStringNoCopy(),
			    value->getCStringNoCopy(), who);
		} else {
			IOLog("IOAcceleratorES: %s could not be set\n", key->getCStringNoCopy());
			keys->release();
			return kIOReturnNoMemory;
		}
	}
	keys->release();
	return kIOReturnSuccess;
}

static void
publishAccelerator(IOService * provider)
{
	IOAcceleratorES * accelerator = OSTypeAlloc(IOAcceleratorES);
	uint32_t metal = 0;

	gAcceleratorTakesProperties = PE_parse_boot_argn("metal", &metal, sizeof(metal)) && metal != 0;
	if (accelerator != NULL && accelerator->init() && accelerator->attach(provider)) {
		uint32_t metal = 0;

		accelerator->setName("sgx");
		/*
		 * Boot-arg metal=1: say where Metal's device is (docs/metal-plan.md, step 1). Metal reads these two
		 * properties, opens /System/Library/Extensions/<name>.bundle and takes the class (userland/src/HakiosMetal.m).
		 * Never by default: with them a program that asks for Metal gets a device, and CoreAnimation would choose
		 * Metal for the screen; until that device can draw, a screen drawn without it is the working one.
		 */
		if (PE_parse_boot_argn("metal", &metal, sizeof(metal)) && metal != 0) {
			accelerator->setProperty("MetalPluginName", "HakiosMetal");
			accelerator->setProperty("MetalPluginClassName", "HakiosMetalDevice");
			IOLog("MiniIOMobileFramebuffer: metal=1: the accelerator names HakiosMetal as its Metal plug-in\n");
		}
		accelerator->registerService();
		/* the first line to look for in the log of such a boot: the gate is open, nothing is set yet */
		if (gAcceleratorTakesProperties) {
			IOLog("IOAcceleratorES: metal=%u: this service takes " kAcceleratorPluginNameKey
			    " and " kAcceleratorPluginClassNameKey " from user space\n", metal);
		}
	}
	OSSafeReleaseNULL(accelerator);
}

/* The GPU driver's Show uses this boot-lifetime reference after start succeeds. */
static IOMobileFramebuffer * gPanelOwner;

/*
 * A picture from inside the kernel (the GPU driver's first ones): rows of 32-bit pixels, put at
 * the top left corner of the panel as they are and cut to its size.
 */
extern "C" void
MiniIOMobileFramebufferShow(const uint8_t * pixels, uint32_t width, uint32_t height, uint32_t rowBytes)
{
	uint32_t columns = width < vinfo.v_width ? width : (uint32_t) vinfo.v_width;
	uint32_t rows = height < vinfo.v_height ? height : (uint32_t) vinfo.v_height;

	if (vinfo.v_baseaddr == 0 || vinfo.v_depth != 32) {
		return;
	}
	IOMobileFramebuffer * owner = os_atomic_load(&gPanelOwner, acquire);
	if (owner != NULL) {
		owner->showAndFlip(pixels, width, height, rowBytes);
		return;
	}
	for (uint32_t y = 0; y < rows; y++) {
		memcpy((void *) (vinfo.v_baseaddr + (size_t) y * vinfo.v_rowbytes), pixels + (size_t) y * rowBytes,
		    (size_t) columns * 4);
	}
}

void
MiniIOMobileFramebufferStart(IOService * provider)
{
	IOMobileFramebuffer * fb = OSTypeAlloc(IOMobileFramebuffer);

	if (fb == NULL || !fb->init() || !fb->attach(provider)) {
		OSSafeReleaseNULL(fb);
		return;
	}
	if (fb->start(provider)) {
		os_atomic_store(&gPanelOwner, fb, release);
		publishDisplayNode();
		publishAccelerator(provider);
		return;         /* gPanelOwner owns the initial reference */
	}
	fb->detach(provider);
	fb->release();
}
