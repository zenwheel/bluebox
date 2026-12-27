/*
 * PPCTextColor: the PowerPC-only companion to BBProbe.  It covers the two
 * oracle batches the shared 68k+PPC BBProbe source has to skip because they
 * are CFM-only imports with no 68k stub in this Retro68 toolchain:
 *
 *   == tec   the Text Encoding Converter (TECCreateConverter / TECConvertText,
 *            TextEncodingConverter.o), Mac Roman <-> Unicode and the Latin-1
 *            and Shift-JIS conversions, as byte-for-byte hex.
 *   == cmm   ColorSync's colour-matching CMM (CMGetDefaultProfileBySpace,
 *            NCWNewColorWorld / CWMatchColors, ColorSyncLib.o), a fixed set of
 *            RGB colours matched to CMYK and back to RGB.
 *
 * Linking either into the single BBProbe source would make that app fail to
 * load on a machine without the library (and there is no 68k import), so this
 * is a separate PowerPC CFM build.  It is run by hand on a PowerBook G4 and a
 * 603e machine and under SheepShaver, and its deterministic "PPCTextColor.out"
 * log becomes a committed expected-<env>.txt baseline, exactly as BBProbe is.
 * An "AutoShutDown" file beside the app makes it run headless (write the log
 * and ShutDwnPower); otherwise it shows a small progress window and offers a
 * Standard Put File save, so the log comes off a real Mac.
 *
 * Every call checks its status and logs "unavailable"/"err N" rather than
 * faking a result or crashing, so the probe runs to the end wherever the
 * Text Encoding Converter or ColorSync is older or absent.
 */

#include <Types.h>
#include <Quickdraw.h>
#include <Fonts.h>
#include <Windows.h>
#include <Menus.h>
#include <TextEdit.h>
#include <Dialogs.h>
#include <Files.h>
#include <Devices.h>
#include <OSUtils.h>
#include <StandardFile.h>
#include <ShutDown.h>
#include <TextCommon.h>
#include <TextEncodingConverter.h>
#include <CMApplication.h>
#include <CMICCProfile.h>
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

/* ============================ tec batch ============================ */

/* Convert inBuf (inLen bytes in encoding `from`) to encoding `to`, logging
 * the result bytes as hex under `label`, or the OSStatus if it fails. */
static void tecConvert(const char *label, TextEncoding from, TextEncoding to,
                       const unsigned char *inBuf, long inLen)
{
	TECObjectRef conv = NULL;
	OSStatus err;
	unsigned char outBuf[512];
	ByteCount usedIn = 0, madeOut = 0;

	err = TECCreateConverter(&conv, from, to);
	if (err != noErr) {
		line("%s create_err %d", label, (int)err);
		return;
	}
	err = TECConvertText(conv, (ConstTextPtr)inBuf, (ByteCount)inLen, &usedIn,
	                     (TextPtr)outBuf, (ByteCount)sizeof outBuf, &madeOut);
	if (err == noErr || err == kTECUsedFallbacksStatus) {
		ByteCount flushed = 0;
		if (TECFlushText(conv, (TextPtr)(outBuf + madeOut),
		                 (ByteCount)(sizeof outBuf - madeOut), &flushed) == noErr)
			madeOut += flushed;
		hexBytes(label, outBuf, (long)madeOut);
		if (err == kTECUsedFallbacksStatus)
			line("%s fallbacks 1", label);
	} else {
		line("%s convert_err %d in %lu", label, (int)err, (unsigned long)usedIn);
	}
	TECDisposeConverter(conv);
}

static void tecBatch(void)
{
	/* Mac Roman bytes with the tricky high characters: bullet (0xA5),
	 * ellipsis (0xC9), e-acute (0x8E), A-ring (0x81), currency/Apple etc. */
	static const unsigned char roman[] = {
		'A', 'B', 'C', ' ', 0xA5, ' ', 0xC9, ' ', 0x8E, 0x81, 0xDB, 0xF0
	};
	/* "ABc" in big-endian UTF-16, to convert back to Mac Roman. */
	static const unsigned char utf16[] = { 0x00, 'A', 0x00, 'B', 0x00, 'c', 0x20, 0x22 };
	TextEncoding uni, romanEnc, latin1, sjis;

	line("== tec");
	line("tec version 1");

	/* The Unicode base encoding; the Text Encoding Converter defaults it to
	 * 16-bit (big-endian on PowerPC).  Used in place of CreateTextEncoding,
	 * which is not in the CFM import libraries here. */
	uni = kTextEncodingUnicodeDefault;
	romanEnc = kTextEncodingMacRoman;
	latin1 = kTextEncodingISOLatin1;
	sjis = kTextEncodingShiftJIS;

	tecConvert("tec roman_to_unicode", romanEnc, uni, roman, (long)sizeof roman);
	tecConvert("tec unicode_to_roman", uni, romanEnc, utf16, (long)sizeof utf16);
	tecConvert("tec roman_to_latin1", romanEnc, latin1, roman, (long)sizeof roman);
	tecConvert("tec latin1_to_unicode", latin1, uni, roman, (long)sizeof roman);
	/* Shift-JIS of plain ASCII: a conversion that may or may not be
	 * installed; logged either way. */
	tecConvert("tec roman_to_shiftjis", romanEnc, sjis, roman, 3);
}

/* ============================ cmm batch ============================ */

static void matchColors(const char *label, CMProfileRef src, CMProfileRef dst, int cmyk)
{
	static const CMRGBColor rgb[] = {
		{ 0, 0, 0 },
		{ 0xFFFF, 0xFFFF, 0xFFFF },
		{ 0xFFFF, 0, 0 },
		{ 0, 0xFFFF, 0 },
		{ 0, 0, 0xFFFF },
		{ 0x8000, 0x4000, 0x2000 },
	};
	int n = (int)(sizeof rgb / sizeof rgb[0]);
	CMColor colors[6];
	CMWorldRef cw = NULL;
	CMError err;
	int i;

	err = NCWNewColorWorld(&cw, src, dst);
	if (err != noErr || cw == NULL) {
		line("%s world_err %d", label, (int)err);
		return;
	}
	for (i = 0; i < n; i++)
		colors[i].rgb = rgb[i];
	err = CWMatchColors(cw, colors, (UInt32)n);
	if (err != noErr) {
		line("%s match_err %d", label, (int)err);
		CWDisposeColorWorld(cw);
		return;
	}
	for (i = 0; i < n; i++) {
		if (cmyk)
			line("%s %d in %04X%04X%04X out %04X%04X%04X%04X", label, i,
			     rgb[i].red, rgb[i].green, rgb[i].blue,
			     colors[i].cmyk.cyan, colors[i].cmyk.magenta,
			     colors[i].cmyk.yellow, colors[i].cmyk.black);
		else
			line("%s %d in %04X%04X%04X out %04X%04X%04X", label, i,
			     rgb[i].red, rgb[i].green, rgb[i].blue,
			     colors[i].rgb.red, colors[i].rgb.green, colors[i].rgb.blue);
	}
	CWDisposeColorWorld(cw);
}

static void cmmBatch(void)
{
	UInt32 vers = 0;
	CMProfileRef rgbProf = NULL, cmykProf = NULL, sysProf = NULL;
	CMError err;

	line("== cmm");

	if (CMGetColorSyncVersion(&vers) == noErr)
		line("cmm version %04lX", (unsigned long)vers);
	else {
		line("cmm version unavailable");
		return; /* no ColorSync: the matching calls would not resolve usefully */
	}

	err = CMGetDefaultProfileBySpace(cmRGBData, &rgbProf);
	line("cmm rgb_profile err %d have %d", (int)err, rgbProf != NULL);
	err = CMGetDefaultProfileBySpace(cmCMYKData, &cmykProf);
	line("cmm cmyk_profile err %d have %d", (int)err, cmykProf != NULL);
	if (CMGetSystemProfile(&sysProf) == noErr && sysProf != NULL)
		line("cmm system_profile have 1");
	else
		line("cmm system_profile have 0");

	/* RGB -> CMYK through the default profiles: the CMM's real work. */
	if (rgbProf && cmykProf)
		matchColors("cmm rgb_to_cmyk", rgbProf, cmykProf, 1);
	else
		line("cmm rgb_to_cmyk unavailable");

	/* RGB -> RGB through the system (or default RGB) profile: the CMM's
	 * rounding on a round trip, comparable wherever an RGB profile exists. */
	if (rgbProf)
		matchColors("cmm rgb_to_rgb", rgbProf, sysProf ? sysProf : rgbProf, 0);
	else
		line("cmm rgb_to_rgb unavailable");

	if (rgbProf)
		CMCloseProfile(rgbProf);
	if (cmykProf)
		CMCloseProfile(cmykProf);
	if (sysProf)
		CMCloseProfile(sysProf);
}

/* ============================ driver ============================ */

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

static void savePutFile(void)
{
	StandardFileReply reply;

	StandardPutFile("\pSave the PPCTextColor log:", "\pPPCTextColor.out", &reply);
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

	memset(&wd, 0, sizeof wd);
	PBHGetVolSync(&wd);
	vRef = wd.ioWDVRefNum;
	dirID = wd.ioWDDirID;

	headless = fileExists(vRef, dirID, (const unsigned char *)"\pAutoShutDown");
	if (!headless) {
		Rect wr;
		SetRect(&wr, 40, 44, 40 + 260, 44 + 120);
		gProgress = NewWindow(NULL, &wr, "\pPPCTextColor", true, documentProc, (WindowPtr)-1L, false, 0);
		gProgY = 4;
		progress("Running PPCTextColor...");
	}

	line("PPCTextColor v1");
	tecBatch();
	progress("tec");
	cmmBatch();
	progress("cmm");
	line("== end");

	writeBeside(vRef, dirID, (const unsigned char *)"\pPPCTextColor.out");

	if (headless) {
		ShutDwnPower();
	} else {
		progress("Done. Save the log...");
		savePutFile();
	}
	return 0;
}
