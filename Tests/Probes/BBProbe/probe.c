/*
 * BBProbe: a differential-oracle probe for what classic Mac OS draws and
 * computes.  The same source builds for 68k and PowerPC (PPCBBProbe), like
 * SFHooks/PPCSFHooks.
 *
 * It runs a battery of deterministic probes and writes a plain-text log,
 * "BBProbe.out" (TEXT/ttxt, CR line ends), in the folder that holds the
 * application.  Every line is "name value value..." with no addresses,
 * handles, times or random values, so two runs on the same OS compare byte
 * for byte.  The log is meant to be captured on real hardware (a 1-bit
 * SE/30, a PowerBook G4, a 603e machine) and under SheepShaver, and then
 * committed as an expected-<env>.txt baseline that a Swift test diffs Blue
 * Box against.
 *
 * Two ways to run:
 *   - Headless (automated).  If a file named "AutoShutDown" sits beside the
 *     app, every batch runs with no interaction, the log is written beside
 *     the app, and ShutDwnPower ends the run.  This is how run-probe.sh and
 *     the Blue Box test (BBProbeTests.swift) drive it.
 *   - By hand.  Otherwise a small window shows each batch name as it runs
 *     (so a slow SE/30 shows progress); after the log is written beside the
 *     app, StandardPutFile lets the log be saved onto any volume (a shared
 *     folder, a Zip, a floppy), then the program quits (ExitToShell).
 *
 * Batches: env (a Gestalt self-identifying header), draw (THE primary batch
 * -- QuickDraw patterns, primitives, text/fonts, controls, window frames,
 * icons and DrawPicture captured into fixed-depth offscreen GWorlds at
 * depth 1 and depth 8, each a CRC-32 plus a coarse signature so a diff
 * localises where a drawing differs), text (Text Encoding Converter and
 * Script Manager), color (Color QuickDraw and ColorSync), numeric
 * (SANE/IEEE edge cases as exact bit patterns) and traps (a few pinned
 * Gestalt selectors and error codes).
 */
#include <Gestalt.h>
#include <Quickdraw.h>
#include <QDOffscreen.h>
#include <Fonts.h>
#include <Windows.h>
#include <Menus.h>
#include <TextEdit.h>
#include <Dialogs.h>
#include <Controls.h>
#include <ControlDefinitions.h>
#include <ToolUtils.h>
#include <Icons.h>
#include <Resources.h>
#include <Files.h>
#include <Devices.h>
#include <Sound.h>
#include <OSUtils.h>
#include <Script.h>
#include <TextUtils.h>
#include <Palettes.h>
#include <StandardFile.h>
#include <ShutDown.h>
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

/* 64 KB of accumulated output.  line() guards against overflow. */
static char out[65536];
static size_t outLen;

static void line(const char *fmt, ...)
{
	va_list ap;
	int n;

	if (outLen >= sizeof out - 2)
		return;
	va_start(ap, fmt);
	n = vsnprintf(out + outLen, sizeof out - outLen - 1, fmt, ap);
	va_end(ap);
	if (n < 0)
		return;
	outLen += (size_t)n < sizeof out - outLen - 1 ? (size_t)n : sizeof out - outLen - 2;
	out[outLen++] = '\r';
}

/* ---- CRC-32 (standard, polynomial 0xEDB88320) ---- */

static unsigned long crcTable[256];

static void crcInit(void)
{
	unsigned long c;
	int i, k;

	for (i = 0; i < 256; i++) {
		c = (unsigned long)i;
		for (k = 0; k < 8; k++)
			c = (c & 1) ? 0xEDB88320UL ^ (c >> 1) : c >> 1;
		crcTable[i] = c;
	}
}

/* CRC-32 over `height` rows of `trim` bytes each, stepping `rowBytes` between
 * rows so rowBytes padding never enters (deterministic across machines). */
static unsigned long crcRows(const unsigned char *base, int rowBytes, long trim, int height)
{
	unsigned long c = 0xFFFFFFFFUL;
	int y;
	long i;

	for (y = 0; y < height; y++) {
		const unsigned char *r = base + (long)y * rowBytes;
		for (i = 0; i < trim; i++)
			c = crcTable[(c ^ r[i]) & 0xFF] ^ (c >> 8);
	}
	return (c ^ 0xFFFFFFFFUL) & 0xFFFFFFFFUL;
}

/* ============================ env batch ============================ */

static void gest(const char *name, OSType sel)
{
	long v;

	if (Gestalt(sel, &v) != noErr)
		line("%s unavailable", name);
	else
		line("%s %08lX", name, (unsigned long)v);
}

static void envBatch(void)
{
	line("== env");
	gest("gestaltMachineType", gestaltMachineType);
	gest("gestaltSystemVersion", gestaltSystemVersion);
	gest("gestaltQuickdrawVersion", gestaltQuickdrawVersion);
	gest("gestaltQuickdrawFeatures", gestaltQuickdrawFeatures);
	gest("gestaltFontMgrAttr", gestaltFontMgrAttr);
	gest("gestaltColorMatchingVersion", gestaltColorMatchingVersion);
	gest("gestaltScriptMgrVersion", gestaltScriptMgrVersion);
	gest("gestaltScriptCount", gestaltScriptCount);
	gest("gestaltFPUType", gestaltFPUType);
	gest("gestaltNativeCPUtype", gestaltNativeCPUtype);
	gest("gestaltAUXVersion", gestaltAUXVersion);
	gest("gestaltROMVersion", gestaltROMVersion);
}

/* ============================ draw batch ============================ */

/*
 * Each case is rendered into a fixed-depth offscreen GWorld, never the live
 * screen (the SE/30 is 1-bit, the G4 8-bit+, so the live depth is not
 * comparable).  After drawing, the pixels are read back and reduced to:
 *   - crc: a CRC-32 over each row trimmed to width*depth bits, so rowBytes
 *     padding does not enter and the value is deterministic;
 *   - sig: a 4x4 downsample, one byte per cell (the mean pixel value, a
 *     depth-1 bit scaled to 0/255), so a diff localises where it differs;
 *   - a few fixed sampled pixels.
 * Controls and window frames can only be had from the live screen (the CDEF
 * and WDEF draw into a real window's port and the Window Manager port); we
 * draw them on screen and CopyBits the result into a fixed-depth GWorld,
 * tagging the line "screend<n>" with the live screen depth.
 */

#define TEXT_W 256
#define TEXT_H 20
#define HIGH_W 192
#define HIGH_H 192

static int haveColor;
static int screenDepth;

static int pixAt(const unsigned char *base, int rb, int depth, int x, int y)
{
	if (depth == 1) {
		unsigned char b = base[(long)y * rb + (x >> 3)];
		return (b >> (7 - (x & 7))) & 1;
	}
	return base[(long)y * rb + x];
}

/* Emit one "draw ..." line for a GWorld's current pixels. */
static void capture(const char *name, GWorldPtr gw, int depth, int screend)
{
	PixMapHandle pm = GetGWorldPixMap(gw);
	Rect b = (*pm)->bounds;
	int W = b.right - b.left, H = b.bottom - b.top;
	int rb = (*pm)->rowBytes & 0x3FFF;
	unsigned char *base = (unsigned char *)GetPixBaseAddr(pm);
	long trim = depth == 1 ? (W + 7) / 8 : W;
	unsigned long c = crcRows(base, rb, trim, H);
	char sig[40], samp[96];
	int cy, cx, y, x, k;
	int sx[4], sy[4];

	sig[0] = '\0';
	for (cy = 0; cy < 4; cy++)
		for (cx = 0; cx < 4; cx++) {
			long sum = 0, cnt = 0;
			int y0 = cy * H / 4, y1 = (cy + 1) * H / 4;
			int x0 = cx * W / 4, x1 = (cx + 1) * W / 4;
			int avg;
			for (y = y0; y < y1; y++)
				for (x = x0; x < x1; x++) {
					int v = pixAt(base, rb, depth, x, y);
					sum += depth == 1 ? v * 255 : v;
					cnt++;
				}
			avg = cnt ? (int)(sum / cnt) : 0;
			sprintf(sig + strlen(sig), "%02X", avg & 0xFF);
		}

	sx[0] = 1;         sy[0] = 1;
	sx[1] = W / 2;     sy[1] = H / 2;
	sx[2] = W - 2;     sy[2] = H - 2;
	sx[3] = W / 3;     sy[3] = H * 3 / 4;
	samp[0] = '\0';
	for (k = 0; k < 4; k++)
		sprintf(samp + strlen(samp), "%sp%d,%d=%d", k ? " " : "", sx[k], sy[k],
		    pixAt(base, rb, depth, sx[k], sy[k]));

	if (screend >= 0)
		line("draw %s d%d w%d h%d crc %08lX sig %s %s screend%d", name, depth, W, H, c, sig, samp,
		    screend);
	else
		line("draw %s d%d w%d h%d crc %08lX sig %s %s", name, depth, W, H, c, sig, samp);
}

/* ---- scenes drawn straight into the current (GWorld) port ---- */

static void sPatterns(void)
{
	Pattern pat;
	Rect c;
	int x, y, n;

	for (y = 0; y < 9; y++)
		for (x = 0; x < 9; x++) {
			n = y * 9 + x;
			SetRect(&c, x * 8, y * 8, x * 8 + 8, y * 8 + 8);
			if (n < 38) {
				GetIndPattern(&pat, 0, n + 1); /* system 'PAT#' 0, 1-based */
				FillRect(&c, &pat);
			} else {
				switch (n - 38) {
				case 0: FillRect(&c, &qd.white); break;
				case 1: FillRect(&c, &qd.black); break;
				case 2: FillRect(&c, &qd.gray); break;
				case 3: FillRect(&c, &qd.ltGray); break;
				case 4: FillRect(&c, &qd.dkGray); break;
				default: FrameRect(&c); break;
				}
			}
		}
}

static void sPrimitives(void)
{
	Rect r;
	PolyHandle poly;

	PenNormal();
	SetRect(&r, 4, 4, 44, 28);
	FrameRect(&r);
	SetRect(&r, 50, 4, 92, 44);
	PaintOval(&r);
	SetRect(&r, 4, 34, 44, 74);
	FrameRoundRect(&r, 16, 16);
	SetRect(&r, 50, 50, 92, 92);
	FrameArc(&r, 45, 200);
	PenSize(3, 3);
	SetRect(&r, 4, 78, 40, 92);
	FrameRect(&r);
	PenSize(1, 1);

	poly = OpenPoly();
	MoveTo(60, 60);
	LineTo(90, 70);
	LineTo(70, 92);
	LineTo(60, 60);
	ClosePoly();
	FillPoly(poly, &qd.gray);
	KillPoly(poly);
}

static void sPenModes(void)
{
	static const short modes[4] = { patCopy, patOr, patXor, patBic };
	Rect r;
	int i;

	SetRect(&r, 0, 20, 80, 60);
	FillRect(&r, &qd.ltGray);
	for (i = 0; i < 4; i++) {
		PenPat(&qd.black);
		PenMode(modes[i]);
		MoveTo(0, i * 4 + 2);
		LineTo(79, i * 4 + 2);
		SetRect(&r, i * 18 + 2, 24, i * 18 + 16, 56);
		PaintRect(&r);
	}
	PenNormal();
}

/* Build a small picture once and draw it scaled into the current port. */
static PicHandle buildPict(void)
{
	Rect fr;
	PicHandle pic;

	SetRect(&fr, 0, 0, 48, 32);
	pic = OpenPicture(&fr);
	PenNormal();
	FrameRect(&fr);
	MoveTo(0, 0);
	LineTo(47, 31);
	SetRect(&fr, 8, 8, 40, 24);
	PaintOval(&fr);
	TextFont(0);
	TextSize(9);
	MoveTo(4, 28);
	DrawString("\pPICT");
	ClosePicture();
	return pic;
}

/* Run one GWorld-backed scene at the given depth. */
typedef void (*SceneFn)(void);

static void runScene(const char *name, short w, short h, SceneFn fn, int depth)
{
	GWorldPtr gw;
	CGrafPtr savePort;
	GDHandle saveDev;
	Rect r;
	RGBColor black = { 0, 0, 0 }, white = { 0xFFFF, 0xFFFF, 0xFFFF };

	SetRect(&r, 0, 0, w, h);
	if (NewGWorld(&gw, depth, &r, NULL, NULL, 0) != noErr) {
		line("draw %s d%d newgworld-failed", name, depth);
		return;
	}
	GetGWorld(&savePort, &saveDev);
	SetGWorld(gw, NULL);
	LockPixels(GetGWorldPixMap(gw));
	PenNormal();
	RGBForeColor(&black);
	RGBBackColor(&white);
	TextFont(0);
	TextSize(12);
	TextFace(0);
	EraseRect(&r);
	fn();
	capture(name, gw, depth, -1);
	UnlockPixels(GetGWorldPixMap(gw));
	SetGWorld(savePort, saveDev);
	DisposeGWorld(gw);
}

/* ---- text (font) scenes ---- */

static const unsigned char kSample[] = { 'H', 'a', 'm', 'b', 'u', 'r', 'g', ' ', '0', '1', '2', '3', ' ',
	0xC4, 0xE4, 0xDF, 0xA5, 0xC7, 0 };

struct FontCase {
	const char *disp;
	ConstStr255Param pname;
	short size;
	short num;
};

static struct FontCase gFonts[] = {
	{ "chicago", "\pChicago", 12, 0 },
	{ "geneva", "\pGeneva", 9, 0 },
	{ "geneva", "\pGeneva", 10, 0 },
	{ "geneva", "\pGeneva", 12, 0 },
	{ "monaco", "\pMonaco", 9, 0 },
	{ "newyork", "\pNew York", 12, 0 },
	{ "times", "\pTimes", 12, 0 },
	{ "symbol", "\pSymbol", 12, 0 },
};
#define NFONTS ((int)(sizeof gFonts / sizeof gFonts[0]))

static struct {
	const char *name;
	short face;
} gStyles[] = {
	{ "plain", 0 },
	{ "bold", bold },
	{ "italic", italic },
	{ "under", underline },
	{ "outline", outline },
	{ "shadow", shadow },
	{ "condense", condense },
	{ "extend", extend },
};
#define NSTYLES ((int)(sizeof gStyles / sizeof gStyles[0]))

/* These need a live font/port, so they are driven by the depth loop below. */
static short gTextFont, gTextSize, gTextFace;

static void sTextLine(void)
{
	TextFont(gTextFont);
	TextSize(gTextSize);
	TextFace(gTextFace);
	MoveTo(2, 15);
	DrawText(kSample, 0, (short)(sizeof kSample - 1));
}

static void sHighRange(void)
{
	int ch, col, row;

	TextFont(gTextFont);
	TextSize(gTextSize);
	TextFace(0);
	for (ch = 0x80; ch <= 0xFF; ch++) {
		int idx = ch - 0x80;
		char c = (char)ch;
		col = idx & 15;
		row = idx >> 4;
		MoveTo(col * 12 + 1, row * 12 + 10);
		DrawText(&c, 0, 1);
	}
}

/* Resolve each named font to its number once, logging the resolution so the
 * diff shows which fonts a machine actually has (an unknown name resolves to
 * the system font, which the baseline then reveals). */
static void resolveFonts(void)
{
	int f;

	for (f = 0; f < NFONTS; f++) {
		short id = 0;
		GetFNum(gFonts[f].pname, &id);
		gFonts[f].num = id;
		line("draw fontid %s%d %d", gFonts[f].disp, gFonts[f].size, id);
	}
}

static void drawTextCases(int depth)
{
	int f, s;
	char name[48];

	for (f = 0; f < NFONTS; f++) {
		gTextFont = gFonts[f].num;
		gTextSize = gFonts[f].size;
		for (s = 0; s < NSTYLES; s++) {
			gTextFace = gStyles[s].face;
			sprintf(name, "t_%s%d_%s", gFonts[f].disp, gFonts[f].size, gStyles[s].name);
			runScene(name, TEXT_W, TEXT_H, sTextLine, depth);
		}
		gTextFont = gFonts[f].num;
		gTextSize = gFonts[f].size;
		sprintf(name, "hi_%s%d", gFonts[f].disp, gFonts[f].size);
		runScene(name, HIGH_W, HIGH_H, sHighRange, depth);
	}
}

/* ---- icons and picture ---- */

static void drawIconCases(int depth)
{
	static const struct {
		const char *name;
		short id;
	} icons[] = { { "icon_embed", 128 }, /* 'ICON' 128 in probe.r: deterministic */
		{ "icon_stop", kStopIcon }, { "icon_note", kNoteIcon }, { "icon_caution", kCautionIcon } };
	int i;

	for (i = 0; i < 4; i++) {
		GWorldPtr gw;
		CGrafPtr savePort;
		GDHandle saveDev;
		Rect r;
		Handle ih;

		ih = GetIcon(icons[i].id);
		if (ih == NULL) {
			line("draw %s d%d unavailable", icons[i].name, depth);
			continue;
		}
		SetRect(&r, 0, 0, 32, 32);
		if (NewGWorld(&gw, depth, &r, NULL, NULL, 0) != noErr)
			continue;
		GetGWorld(&savePort, &saveDev);
		SetGWorld(gw, NULL);
		LockPixels(GetGWorldPixMap(gw));
		EraseRect(&r);
		PlotIcon(&r, ih);
		capture(icons[i].name, gw, depth, -1);
		UnlockPixels(GetGWorldPixMap(gw));
		SetGWorld(savePort, saveDev);
		DisposeGWorld(gw);
	}

	/* A 'cicn' (128) from the resource chain if one is present (System file
	 * colour icon), else logged unavailable. */
	{
		CIconHandle cih = GetCIcon(128);
		if (cih == NULL) {
			line("draw cicn128 d%d unavailable", depth);
		} else {
			GWorldPtr gw;
			CGrafPtr savePort;
			GDHandle saveDev;
			Rect r;

			SetRect(&r, 0, 0, 32, 32);
			if (NewGWorld(&gw, depth, &r, NULL, NULL, 0) == noErr) {
				GetGWorld(&savePort, &saveDev);
				SetGWorld(gw, NULL);
				LockPixels(GetGWorldPixMap(gw));
				EraseRect(&r);
				PlotCIcon(&r, cih);
				capture("cicn128", gw, depth, -1);
				UnlockPixels(GetGWorldPixMap(gw));
				SetGWorld(savePort, saveDev);
				DisposeGWorld(gw);
			}
			DisposeCIcon(cih);
		}
	}
}

static PicHandle gPict;

static void drawPictCase(const char *name, short w, short h, int depth)
{
	GWorldPtr gw;
	CGrafPtr savePort;
	GDHandle saveDev;
	Rect r;

	SetRect(&r, 0, 0, w, h);
	if (NewGWorld(&gw, depth, &r, NULL, NULL, 0) != noErr)
		return;
	GetGWorld(&savePort, &saveDev);
	SetGWorld(gw, NULL);
	LockPixels(GetGWorldPixMap(gw));
	EraseRect(&r);
	if (gPict != NULL)
		DrawPicture(gPict, &r);
	capture(name, gw, depth, -1);
	UnlockPixels(GetGWorldPixMap(gw));
	SetGWorld(savePort, saveDev);
	DisposeGWorld(gw);
}

/* ---- controls and window frames, captured from the live screen ---- */

static const BitMap *gwBits(GWorldPtr g) { return (const BitMap *)*(Handle)GetGWorldPixMap(g); }

/*
 * Copy srcR (in srcPort's pixmap coordinates) into a fixed-depth GWorld and
 * record it.  The source PixMap handle is dereferenced only here, after
 * NewGWorld, and locked across the CopyBits: a BitMap pointer taken from a
 * relocatable PixMap handle before NewGWorld goes stale when that allocation
 * compacts the heap, which captured every control below the first as blank.
 */
static void captureScreenRect(const char *name, CGrafPtr srcPort, const Rect *srcR, int depth)
{
	GWorldPtr gw;
	CGrafPtr savePort;
	GDHandle saveDev;
	PixMapHandle srcPM = srcPort->portPixMap;
	char state;
	Rect dst;
	int w = srcR->right - srcR->left, h = srcR->bottom - srcR->top;

	SetRect(&dst, 0, 0, w, h);
	if (NewGWorld(&gw, depth, &dst, NULL, NULL, 0) != noErr)
		return;
	GetGWorld(&savePort, &saveDev);
	SetGWorld(gw, NULL);
	LockPixels(GetGWorldPixMap(gw));
	EraseRect(&dst);
	state = HGetState((Handle)srcPM);
	HLock((Handle)srcPM);
	LockPixels(srcPM);
	CopyBits((const BitMap *)*(Handle)srcPM, gwBits(gw), srcR, &dst, srcCopy, NULL);
	UnlockPixels(srcPM);
	HSetState((Handle)srcPM, state);
	capture(name, gw, depth, screenDepth);
	UnlockPixels(GetGWorldPixMap(gw));
	SetGWorld(savePort, saveDev);
	DisposeGWorld(gw);
}

static void drawControlCases(int depth)
{
	Rect wr, cr;
	WindowPtr w;
	CGrafPtr port;
	static const struct {
		const char *name;
		short proc, value, min, max;
		short top;
		ConstStr255Param title;
	} ctls[] = {
		{ "push", pushButProc, 0, 0, 1, 8, "\pOK" },
		{ "check_off", checkBoxProc, 0, 0, 1, 34, "\pCheck" },
		{ "check_on", checkBoxProc, 1, 0, 1, 56, "\pCheck" },
		{ "radio_off", radioButProc, 0, 0, 1, 78, "\pRadio" },
		{ "radio_on", radioButProc, 1, 0, 1, 100, "\pRadio" },
		{ "scroll", scrollBarProc, 50, 0, 100, 122, "\p" },
	};
	int i;

	SetRect(&wr, 50, 60, 50 + 180, 60 + 150);
	w = NewCWindow(NULL, &wr, "\pBBProbe", true, documentProc, (WindowPtr)-1L, false, 0);
	if (w == NULL) {
		line("draw controls d%d skipped no-window", depth);
		return;
	}
	SetPortWindowPort(w);
	for (i = 0; i < (int)(sizeof ctls / sizeof ctls[0]); i++) {
		short bottom = ctls[i].proc == scrollBarProc ? ctls[i].top + 16 : ctls[i].top + 18;
		SetRect(&cr, 12, ctls[i].top, 12 + 150, bottom);
		NewControl(w, &cr, ctls[i].title, true, ctls[i].value, ctls[i].min, ctls[i].max, ctls[i].proc, 0);
	}
	DrawControls(w);
	GetPort((GrafPtr *)&port);
	for (i = 0; i < (int)(sizeof ctls / sizeof ctls[0]); i++) {
		short bottom = ctls[i].proc == scrollBarProc ? ctls[i].top + 16 : ctls[i].top + 18;
		char name[32];
		SetRect(&cr, 12, ctls[i].top, 12 + 150, bottom);
		sprintf(name, "ctl_%s", ctls[i].name);
		captureScreenRect(name, port, &cr, depth);
	}
	DisposeWindow(w);
}

static void drawWindowFrameCases(int depth)
{
	static const struct {
		const char *name;
		short proc;
	} wins[] = {
		{ "doc", documentProc },
		{ "nogrow", noGrowDocProc },
		{ "zoomdoc", zoomDocProc },
		{ "dbox", dBoxProc },
		{ "plaindbox", plainDBox },
		{ "altdbox", altDBoxProc },
		{ "rdoc", rDocProc },
	};
	CGrafPtr wmgr;
	int i;

	GetCWMgrPort(&wmgr);
	if (wmgr == NULL) {
		line("draw frames d%d skipped no-wmgrport", depth);
		return;
	}
	for (i = 0; i < (int)(sizeof wins / sizeof wins[0]); i++) {
		Rect wr;
		WindowPtr w;
		Rect sr;
		char name[32];

		SetRect(&wr, 60, 70, 60 + 200, 70 + 120);
		w = NewCWindow(NULL, &wr, "\pBBProbe Window", true, wins[i].proc, (WindowPtr)-1L, true, 0);
		if (w == NULL)
			continue;
		sr = (*((WindowPeek)w)->strucRgn)->rgnBBox;
		sprintf(name, "win_%s_active", wins[i].name);
		captureScreenRect(name, wmgr, &sr, depth);
		HiliteWindow(w, false);
		sprintf(name, "win_%s_inactive", wins[i].name);
		captureScreenRect(name, wmgr, &sr, depth);
		DisposeWindow(w);
	}
}

/* One offscreen BitMap at depth 1, for machines with no Color QuickDraw. */
static void draw1BitFallback(void)
{
	GrafPort port;
	GrafPtr savePort;
	BitMap bm;
	Rect r;
	int rb = ((72 + 15) / 16) * 2; /* word-aligned rowBytes for 72 px */

	SetRect(&r, 0, 0, 72, 72);
	bm.baseAddr = NewPtrClear((long)rb * 72);
	bm.rowBytes = rb;
	bm.bounds = r;
	if (bm.baseAddr == NULL) {
		line("draw fallback alloc-failed");
		return;
	}
	GetPort(&savePort);
	OpenPort(&port);
	SetPortBits(&bm);
	port.portRect = r;
	ClipRect(&r);
	EraseRect(&r);
	sPatterns();
	/* capture directly from the BitMap (depth 1) */
	line("draw patterns d1 w72 h72 crc %08lX bitmap",
	    crcRows((const unsigned char *)bm.baseAddr, rb, (72 + 7) / 8, 72));
	ClosePort(&port);
	SetPort(savePort);
	DisposePtr(bm.baseAddr);
}

static void drawBatch(void)
{
	long qdVers;
	int depths[2] = { 1, 8 };
	int di;
	GDHandle gd;

	line("== draw");
	haveColor = Gestalt(gestaltQuickdrawVersion, &qdVers) == noErr && qdVers >= 0x0100; /* >= 8-bit QD */
	line("draw colorqd %d", haveColor ? 1 : 0);
	if (!haveColor) {
		draw1BitFallback();
		return;
	}

	gd = GetMainDevice();
	screenDepth = gd ? (*(*gd)->gdPMap)->pixelSize : 0;
	line("draw screendepth %d", screenDepth);

	gPict = buildPict();
	resolveFonts();

	for (di = 0; di < 2; di++) {
		int d = depths[di];
		runScene("patterns", 72, 72, sPatterns, d);
		runScene("primitives", 96, 96, sPrimitives, d);
		runScene("penmodes", 80, 64, sPenModes, d);
		drawTextCases(d);
		drawIconCases(d);
		if (gPict != NULL) {
			drawPictCase("pict_1x", 48, 32, d);
			drawPictCase("pict_2x", 96, 64, d);
			drawPictCase("pict_1_5x", 72, 48, d);
		}
		drawControlCases(d);
		drawWindowFrameCases(d);
	}
	if (gPict != NULL)
		KillPicture(gPict);
	gPict = NULL;
}

/* ============================ text batch ============================ */

static void hexBytes(const char *label, const unsigned char *p, long n)
{
	char buf[600];
	long i;
	int o = 0;

	for (i = 0; i < n && o < (int)sizeof buf - 3; i++)
		o += sprintf(buf + o, "%02X", p[i]);
	buf[o] = '\0';
	line("%s %ld %s", label, n, buf);
}

static void textBatch(void)
{
	unsigned char hi[128];
	int i;

	line("== text");

	/* The Text Encoding Converter (ConvertFromTextToUnicode, TECConvertText)
	 * is a CFM-only library with no 68k import stub in this Retro68
	 * toolchain, so a single 68k+PPC source cannot link it.  It is logged
	 * skipped rather than faked; the Script Manager probes below (case
	 * folding, diacritic stripping, Roman collation, truncation) carry the
	 * text oracle and are inline traps that link on both architectures. */
	line("text tec skipped no-68k-import-lib");

	/* Script Manager case folding and diacritic stripping over 0x80..0xFF. */
	for (i = 0; i < 128; i++)
		hi[i] = (unsigned char)(0x80 + i);
	{
		unsigned char buf[128];
		memcpy(buf, hi, 128);
		UppercaseText((Ptr)buf, 128, smRoman);
		hexBytes("text uppercase_hi", buf, 128);
		memcpy(buf, hi, 128);
		LowercaseText((Ptr)buf, 128, smRoman);
		hexBytes("text lowercase_hi", buf, 128);
		memcpy(buf, hi, 128);
		StripDiacritics((Ptr)buf, 128, smRoman);
		hexBytes("text stripdiacritics_hi", buf, 128);
	}

	/* Roman collation: the HFS/Finder sort-order oracle. */
	{
		static const unsigned char *pairs[][2] = {
			{ (const unsigned char *)"\papple", (const unsigned char *)"\pApple" },
			{ (const unsigned char *)"\pcafe", (const unsigned char *)"\pcaf\216" },   /* café (é=0x8E) */
			{ (const unsigned char *)"\pzebra", (const unsigned char *)"\p\216zebra" },
			{ (const unsigned char *)"\pFile 2", (const unsigned char *)"\pFile 10" },
			{ (const unsigned char *)"\pa", (const unsigned char *)"\pA" },
		};
		int k;
		for (k = 0; k < 5; k++) {
			short comp = IUCompString(pairs[k][0], pairs[k][1]);
			short mag = IUMagString(pairs[k][0] + 1, pairs[k][1] + 1, pairs[k][0][0], pairs[k][1][0]);
			line("text collate %d comp %d mag %d", k, comp, mag);
		}
	}

	/* TruncString at a fixed width. */
	{
		Str255 s255;
		short res;
		memcpy(s255, "\pA fairly long file name indeed", 31);
		res = TruncString(80, s255, truncEnd);
		line("text truncstring res %d len %d", res, s255[0]);
	}
}

/* ============================ color batch ============================ */

static void colorBatch(void)
{
	static const RGBColor probes[] = {
		{ 0, 0, 0 },
		{ 0xFFFF, 0xFFFF, 0xFFFF },
		{ 0xFFFF, 0, 0 },
		{ 0, 0xFFFF, 0 },
		{ 0, 0, 0xFFFF },
		{ 0x8000, 0x4000, 0x2000 },
		{ 0x1234, 0x5678, 0x9ABC },
	};
	int n = (int)(sizeof probes / sizeof probes[0]);
	long cmVers;
	int i;

	line("== color");
	if (!haveColor) {
		line("color colorqd 0");
		return;
	}

	/* Color2Index / Index2Color against the default 8-bit CLUT, and a
	 * SetCPixel/GetCPixel round trip, both inside an 8-bit GWorld. */
	{
		GWorldPtr gw;
		CGrafPtr savePort;
		GDHandle saveDev;
		Rect r;

		SetRect(&r, 0, 0, 16, 16);
		if (NewGWorld(&gw, 8, &r, NULL, NULL, 0) == noErr) {
			GetGWorld(&savePort, &saveDev);
			SetGWorld(gw, NULL);
			LockPixels(GetGWorldPixMap(gw));
			for (i = 0; i < n; i++) {
				RGBColor back;
				long idx = Color2Index(&probes[i]);
				RGBColor got;
				Index2Color(idx, &got);
				line("color c2i %d idx %ld back %04X%04X%04X", i, idx, got.red, got.green, got.blue);
				RGBForeColor(&probes[i]);
				SetCPixel(0, 0, &probes[i]);
				GetCPixel(0, 0, &back);
				line("color cpixel %d %04X%04X%04X", i, back.red, back.green, back.blue);
			}
			UnlockPixels(GetGWorldPixMap(gw));
			SetGWorld(savePort, saveDev);
			DisposeGWorld(gw);
		}
	}

	if (Gestalt(gestaltColorMatchingVersion, &cmVers) != noErr)
		line("color colorsync unavailable");
	else
		line("color colorsync version %04lX", (unsigned long)cmVers);
	/* The ColorSync CMM matching calls (CMGetDefaultProfileBySpace,
	 * CMMatchColors) are a CFM import on PowerPC (ColorSyncLib) that would
	 * make the app fail to load where ColorSync is absent, so they are not
	 * linked into this one shared binary; only the version is pinned here.
	 * The Color QuickDraw colour oracle above (Color2Index / GetCPixel) runs
	 * on both architectures with no extra library. */
	line("color colorsync match skipped not-linked");
}

/* ============================ numeric batch ============================ */

static void dbits(const char *name, double d)
{
	union {
		double d;
		unsigned long u[2];
	} v;

	v.d = d;
	line("num %s %08lX%08lX", name, v.u[0], v.u[1]); /* big-endian: hi word first */
}

static void numericBatch(void)
{
	union {
		unsigned long u[2];
		double d;
	} inf, nan, den;

	line("== numeric");

	inf.u[0] = 0x7FF00000UL;
	inf.u[1] = 0;
	nan.u[0] = 0x7FF80000UL;
	nan.u[1] = 0;
	den.u[0] = 0x00000000UL;
	den.u[1] = 0x00000001UL; /* smallest subnormal */

	dbits("sqrt2", sqrt(2.0));
	dbits("sqrt0_5", sqrt(0.5));
	dbits("exp1", exp(1.0));
	dbits("log10", log(10.0));
	dbits("sin1", sin(1.0));
	dbits("cos1", cos(1.0));
	dbits("pow_2_10", pow(2.0, 10.0));
	dbits("pow_2_0_5", pow(2.0, 0.5));
	dbits("onethird", 1.0 / 3.0);
	dbits("inf", inf.d);
	dbits("nan", nan.d);
	dbits("denorm", den.d);
	dbits("inf_plus_1", inf.d + 1.0);
	dbits("denorm_x2", den.d * 2.0);
	dbits("tenth", 0.1);
	dbits("int_div", (double)1 / (double)7);

	/* Int<->float conversions. */
	{
		double x = 2147483647.0;
		long l = (long)x;
		double back = (double)l;
		line("num i2f_maxint %ld", l);
		dbits("num f2i_back", back);
	}
	{
		double x = 123456.789;
		line("num trunc %ld", (long)x);
		dbits("num frac", x - (double)(long)x);
	}
}

/* ============================ traps batch ============================ */

static void trapsBatch(void)
{
	long v;
	OSErr e;

	line("== traps");
	e = Gestalt('zzzz', &v); /* an undefined selector */
	line("traps gestalt_undef err %d", e);

	/* GetResource of a type with no resources: real System 7.1 leaves
	 * ResError at noErr (0), not resNotFound (-192), which Inside Macintosh
	 * documents but the Resource Manager does not set here; the MemRsrc
	 * oracle records the same (GetResource(QQQQ,1) ResError=0).  Captured so
	 * the real-hardware baselines confirm it across ROMs, not as a defect. */
	(void)GetResource('ZZZZ', 12345);
	line("traps missing_resource err %d", ResError());

	/* A no-op System Beep of duration 0 is deterministic and silent. */
	SysBeep(0);
	line("traps sysbeep0 done 1");
}

/* ============================ driver ============================ */

/* Write the buffer to "name" in the given folder (vRef/dirID), beside the
 * application, with the delete/create/set-type/open/write/close PB*Sync
 * idiom from MemRsrc. */
static void writeBeside(short vRef, long dirID, const unsigned char *name)
{
	HParamBlockRec pb;
	ParamBlockRec io;
	short ref;

	memset(&pb, 0, sizeof pb);
	pb.fileParam.ioNamePtr = (StringPtr)name;
	pb.fileParam.ioVRefNum = vRef;
	pb.fileParam.ioDirID = dirID;
	PBHDeleteSync(&pb);

	memset(&pb, 0, sizeof pb);
	pb.fileParam.ioNamePtr = (StringPtr)name;
	pb.fileParam.ioVRefNum = vRef;
	pb.fileParam.ioDirID = dirID;
	if (PBHCreateSync(&pb) != noErr)
		return;

	memset(&pb, 0, sizeof pb);
	pb.fileParam.ioNamePtr = (StringPtr)name;
	pb.fileParam.ioVRefNum = vRef;
	pb.fileParam.ioDirID = dirID;
	PBHGetFInfoSync(&pb);
	pb.fileParam.ioFlFndrInfo.fdType = 'TEXT';
	pb.fileParam.ioFlFndrInfo.fdCreator = 'ttxt';
	pb.fileParam.ioDirID = dirID;
	PBHSetFInfoSync(&pb);

	memset(&pb, 0, sizeof pb);
	pb.ioParam.ioNamePtr = (StringPtr)name;
	pb.ioParam.ioVRefNum = vRef;
	pb.fileParam.ioDirID = dirID;
	pb.ioParam.ioPermssn = fsRdWrPerm;
	if (PBHOpenSync(&pb) != noErr)
		return;
	ref = pb.ioParam.ioRefNum;

	memset(&io, 0, sizeof io);
	io.ioParam.ioRefNum = ref;
	io.ioParam.ioBuffer = out;
	io.ioParam.ioReqCount = (long)outLen;
	io.ioParam.ioPosMode = fsFromStart;
	PBWriteSync(&io);

	memset(&io, 0, sizeof io);
	io.ioParam.ioRefNum = ref;
	PBCloseSync(&io);

	memset(&io, 0, sizeof io);
	io.ioParam.ioVRefNum = vRef;
	PBFlushVolSync(&io);
}

static int fileExists(short vRef, long dirID, const unsigned char *name)
{
	HParamBlockRec pb;

	memset(&pb, 0, sizeof pb);
	pb.fileParam.ioNamePtr = (StringPtr)name;
	pb.fileParam.ioVRefNum = vRef;
	pb.fileParam.ioDirID = dirID;
	return PBHGetFInfoSync(&pb) == noErr;
}

/* Hand run: a small progress window. */
static WindowPtr gProgress;
static short gProgY;

static void progress(const char *name)
{
	if (gProgress == NULL)
		return;
	SetPortWindowPort(gProgress);
	gProgY += 14;
	MoveTo(8, gProgY);
	TextFont(0);
	TextSize(12);
	TextFace(0);
	DrawText(name, 0, (short)strlen(name));
}

/* Save a copy wherever the user chooses. */
static void savePutFile(void)
{
	StandardFileReply reply;

	StandardPutFile("\pSave the BBProbe log:", "\pBBProbe.out", &reply);
	if (!reply.sfGood)
		return;
	FSpDelete(&reply.sfFile);
	if (FSpCreate(&reply.sfFile, 'ttxt', 'TEXT', 0) == noErr) {
		short ref;
		if (FSpOpenDF(&reply.sfFile, fsRdWrPerm, &ref) == noErr) {
			long n = (long)outLen;
			FSWrite(ref, &n, out);
			FSClose(ref);
		}
	}
}

int main(void)
{
	WDPBRec wd;
	short vRef = 0;
	long dirID = 0;
	int headless;

	InitGraf(&qd.thePort);
	InitFonts();
	InitWindows();
	InitMenus();
	TEInit();
	InitDialogs(NULL);
	InitCursor();

	crcInit();

	/* Where are we?  The folder the app was launched from is the default
	 * working directory (GetAppParms is not available to CFM/PPC apps, so
	 * the dual-arch probes -- SFHooks, FPUCond -- use this instead). */
	memset(&wd, 0, sizeof wd);
	PBHGetVolSync(&wd);
	vRef = wd.ioWDVRefNum;
	dirID = wd.ioWDDirID;

	headless = fileExists(vRef, dirID, (const unsigned char *)"\pAutoShutDown");
	if (!headless) {
		Rect wr;
		SetRect(&wr, 40, 44, 40 + 260, 44 + 160);
		gProgress = NewWindow(NULL, &wr, "\pBBProbe", true, documentProc, (WindowPtr)-1L, false, 0);
		gProgY = 4;
		progress("Running BBProbe...");
	}

	line("BBProbe v1");
	envBatch();
	progress("env");
	drawBatch();
	progress("draw");
	textBatch();
	progress("text");
	colorBatch();
	progress("color");
	numericBatch();
	progress("numeric");
	trapsBatch();
	progress("traps");
	line("== end");

	writeBeside(vRef, dirID, (const unsigned char *)"\pBBProbe.out");

	if (headless) {
		ShutDwnPower();
	} else {
		progress("Saving...");
		savePutFile();
		if (gProgress != NULL)
			DisposeWindow(gProgress);
	}
	return 0;
}
