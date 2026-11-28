"""QuickTime's component calls for PowerPC programs.

  uv run python Generators/qt_calls.py --scan <Universal Interfaces CIncludes>
      reads the interfaces' component call declarations (the calls whose
      68k form is _ComponentDispatch with a selector) and writes
      Generators/defs/qt_calls.tsv: name, selector, the sizes of the
      arguments after the instance (4 a long or pointer, 2 a short, 1 a
      Boolean or byte, passed as a word, f a float, which PowerPC code
      passes in a floating-point register), and the call's family.
  uv run python Generators/qt_calls.py
      writes Sources/Toolbox/qt_calls_gen.c from that table.
"""
import glob
import os
import re
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
TSV = os.path.join(ROOT, "Generators", "defs", "qt_calls.tsv")
OUT = os.path.join(ROOT, "Sources", "Toolbox", "qt_calls_gen.c")

HEADERS = ["Movies.h", "ImageCompression.h", "ImageCodec.h", "QuickTimeComponents.h", "MediaHandlers.h",
           "QuickTimeMusic.h", "QTStreamingComponents.h", "QTSMovie.h", "IsochronousDataHandler.h"]

ONE = {"Boolean", "Byte", "UInt8", "SInt8", "char", "unsigned char", "signed char", "Style"}
TWO = {"short", "unsigned short", "SInt16", "UInt16", "OSErr", "ScriptCode", "ShortFixed", "LangCode",
       "RegionCode", "INTEGER", "CharParameter"}

# The component families: a call's is the longest of these its name starts
# with (the next letter a capital), and a component of ours takes the calls
# of the families it implements.
FAMILIES = ["CallComponent", "Clock", "Curve", "DataCodec", "DataH", "FlashMedia", "GraphicsExport",
            "GraphicsImageImport", "GraphicsImport", "IDH", "ImageCodec", "ImageTranscoder", "MC", "MIDIImport", "Media", "Media3D",
            "MovieExport", "MovieImport", "MovieMedia", "Music", "MusicMedia", "NA", "Preview", "QTMIDI",
            "QTPhoto", "QTSMedia", "QTSSourcer", "QTVideoOutput", "RTPMP", "RTPPB", "RTPRssm", "SC", "SG",
            "SpriteMedia", "TC", "TextExport", "TextMedia", "Tune", "Tweener", "VD", "VideoMedia", "XMLParse"]


# The sequence grabber's calls share one prefix but go to different
# components with overlapping selectors: the grabber's own ('barg', SG),
# every channel's (SGChannel), and those of the video, sound, text and
# music channels and the settings panels.
SG_CHANNEL = {"SGAlignChannelRect", "SGChannelGetCodecSettings", "SGChannelGetDataSourceName",
              "SGChannelGetRequestedDataRate", "SGChannelPutPicture", "SGChannelSetCodecSettings",
              "SGChannelSetDataSourceName", "SGChannelSetRequestedDataRate", "SGGetChannelBounds",
              "SGGetChannelClip", "SGGetChannelDeviceList", "SGGetChannelInfo", "SGGetChannelMatrix",
              "SGGetChannelMaxFrames", "SGGetChannelPlayFlags", "SGGetChannelSampleDescription",
              "SGGetChannelTimeBase", "SGGetChannelTimeScale", "SGGetChannelUsage", "SGGetChannelVolume",
              "SGGetDataRate", "SGInitChannel", "SGSetChannelBounds", "SGSetChannelClip", "SGSetChannelDevice",
              "SGSetChannelMatrix", "SGSetChannelMaxFrames", "SGSetChannelPlayFlags", "SGSetChannelRefCon",
              "SGSetChannelUsage", "SGSetChannelVolume", "SGWriteSamples"}
SG_SOUND = {"SGSetSoundInputDriver", "SGGetSoundInputDriver", "SGSoundInputDriverChanged",
            "SGSetSoundRecordChunkSize", "SGGetSoundRecordChunkSize", "SGSetSoundInputRate", "SGGetSoundInputRate",
            "SGSetSoundInputParameters", "SGGetSoundInputParameters", "SGSetAdditionalSoundRates",
            "SGGetAdditionalSoundRates"}
SG_TEXT = {"SGSetFontName", "SGSetFontSize", "SGSetTextForeColor", "SGSetTextBackColor", "SGSetJustification",
           "SGGetTextReturnToSpaceValue", "SGSetTextReturnToSpaceValue"}
SG_MUSIC = {"SGGetInstrument", "SGSetInstrument"}
SG_GRABBER = {"SGWriteMovieData", "SGAddFrameReference", "SGGetNextFrameReference", "SGGetTimeBase",
              "SGSortDeviceList", "SGAddMovieData", "SGChangedSource", "SGAddExtendedFrameReference",
              "SGGetNextExtendedFrameReference", "SGAddExtendedMovieData", "SGAddOutputDataRefToMedia"}


def sg_family(name, sel):
    if name.startswith("SGPanel"):
        return "SGPanel"
    for fam, names in (("SGChannel", SG_CHANNEL), ("SGSound", SG_SOUND), ("SGText", SG_TEXT),
                       ("SGMusic", SG_MUSIC)):
        if name in names:
            return fam
    if sel >= 0x100 and name not in SG_GRABBER:
        return "SGVideo"
    return "SG"


def family(name, sel=0):
    if name.startswith("SG") and name[2].isupper():
        return sg_family(name, sel)
    best = None
    for f in FAMILIES:
        if name.startswith(f) and (len(name) == len(f) or name[len(f)].isupper()) and \
                (best is None or len(f) > len(best)):
            best = f
    if best is None:
        raise SystemExit("no family for " + name)
    return best


DECL = re.compile(r"EXTERN_API(?:_C)?\(\s*([^;{}()]*?)\s*\)\s*\n\s*(\w+)\(\s*([^;{}]*?)\)\s*"
                  r"FIVEWORDINLINE\(0x2F3C,\s*0x([0-9A-Fa-f]{4}),\s*0x([0-9A-Fa-f]{4}),\s*0x7000,\s*0xA82A\)\s*;")


def arg_size(a):
    a = " ".join(a.replace("const ", "").split())
    if "*" in a or "[" in a:
        return 4
    ty = " ".join(a.split()[:-1])
    if ty in ("QTFloatSingle", "float"):
        return "f"
    if ty in ONE:
        return 1
    if ty in TWO:
        return 2
    return 4


def scan(inc):
    rows, bad = {}, []
    for h in HEADERS:
        text = open(os.path.join(inc, h), encoding="latin1").read()
        for m in DECL.finditer(text):
            _, name, args, size, sel = m.groups()
            args = [a.strip() for a in args.split(",") if a.strip() and a.strip() != "void"]
            sizes = "".join(str(arg_size(a)) for a in args[1:])
            total = sum(2 if c == "1" else 4 if c == "f" else int(c) for c in sizes)
            if total != int(size, 16):
                bad.append((name, sizes, int(size, 16)))
            if name not in rows:
                rows[name] = (int(sel, 16), sizes)
    for b in bad:
        print("size mismatch:", *b, file=sys.stderr)
    with open(TSV, "w") as f:
        f.write("# QuickTime component calls: name, selector, argument sizes, family (qt_calls.py)\n")
        for name in sorted(rows):
            sel, sizes = rows[name]
            f.write(f"{name}\t0x{sel:04X}\t{sizes or '-'}\t{family(name, sel)}\n")
    print(f"{len(rows)} calls, {len(bad)} mismatched", file=sys.stderr)


# QuickTime 2's names for media handler calls, which QuickTimeLib still
# exports for programs built with its interfaces (Sparkle imports
# AddTextSample): the same calls as the current names, or, for the video and
# sound media's own calls that later interfaces dropped, their selectors.
OLD_NAMES = {
    "SetTextProc": "TextMediaSetTextProc",
    "AddTextSample": "TextMediaAddTextSample",
    "AddTESample": "TextMediaAddTESample",
    "AddHiliteSample": "TextMediaAddHiliteSample",
    "FindNextText": "TextMediaFindNextText",
    "HiliteTextSample": "TextMediaHiliteTextSample",
    "SetTextSampleData": "TextMediaSetTextSampleData",
    "GetVideoMediaGraphicsMode": (0x0101, "44", "VideoMedia"),
    "SetVideoMediaGraphicsMode": (0x0102, "44", "VideoMedia"),
    "GetSoundMediaBalance": (0x0101, "4", "SoundMedia"),
    "SetSoundMediaBalance": (0x0102, "2", "SoundMedia"),
    # QuickTime 2's calls that Universal Interfaces 3.4 dropped but CarbonLib
    # still exports (their declarations from Universal Interfaces 3.3.1).
    "InstrumentGetInst": (0x0001, "444", "Instrument"),
    "InstrumentGetInfo": (0x0002, "44", "Instrument"),
    "InstrumentInitialize": (0x0003, "44", "Instrument"),
    "InstrumentOpenComponentResFile": (0x0004, "4", "Instrument"),
    "InstrumentCloseComponentResFile": (0x0005, "2", "Instrument"),
    "InstrumentGetComponentRefCon": (0x0006, "4", "Instrument"),
    "InstrumentSetComponentRefCon": (0x0007, "4", "Instrument"),
    "InstrumentGetSynthesizerType": (0x0008, "4", "Instrument"),
    "MusicGetInstrumentKnobDescriptionObsolete": (0x000D, "44", "Music"),
    "MusicGetDrumKnobDescriptionObsolete": (0x000E, "44", "Music"),
    "MusicGetKnobDescriptionObsolete": (0x000F, "44", "Music"),
    "MusicReceiveMIDI": (0x0028, "44", "Music"),
    "QTMIDIUseReceivePort": (0x0004, "444", "QTMIDI"),
    "MediaExecuteOneAction": (0x054E, "44", "Media"),
    # QuickTime 2.0's QuickTimeLib names, from its own interfaces (their
    # selectors as then; the music component's were renumbered in 2.5, so
    # their family is set apart: a component of ours finds a selector's
    # arguments by its family, and these must not stand for today's).
    "GetClockTime": "ClockGetTime",
    "MusicSetInstrumentNumber": (0x0004, "44", "Music2"),
    "MusicGetInstrumentNumber": (0x0005, "4", "Music2"),
    "MusicStoreInstrument": (0x0006, "44", "Music2"),
    "MusicGetInstrument": (0x0007, "44", "Music2"),
    "MusicSetInstrument": (0x0008, "44", "Music2"),
    "MusicSetController": (0x0017, "444", "Music2"),
    "MusicGetController": (0x0018, "44", "Music2"),
    "MusicSetFlatInstrument": (0x001F, "44", "Music2"),
    "NAEngageNoteChannel": (0x0009, "4", "NA2"),
    "NADisengageNoteChannel": (0x000A, "44", "NA2"),
    "NAGetStatusBlock": (0x0014, "4", "NA2"),
    "NAGetNoteChannelState": (0x0017, "444", "NA2"),
    "NASetNoteChannelState": (0x0018, "444", "NA2"),
    "NASetFlatInstrument": (0x001D, "44", "NA2"),
    "TuneResume": (0x000E, "", "Tune2"),
    "TuneFlush": (0x000F, "", "Tune2"),
}


def gen():
    rows = []
    for line in open(TSV):
        if line.startswith("#") or not line.strip():
            continue
        name, sel, sizes, fam = line.rstrip("\n").split("\t")
        rows.append((name, int(sel, 16), "" if sizes == "-" else sizes, fam))
    by_name = {r[0]: r for r in rows}
    for old, new in OLD_NAMES.items():
        rows.append((old,) + (by_name[new][1:] if isinstance(new, str) else new))
    rows.sort()
    out = ["/* Generated by Generators/qt_calls.py from Generators/defs/qt_calls.tsv. Do not edit. */\n",
           '#include "qt_calls.h"\n\n']
    for i in range(len(rows)):
        out.append(f"static void q{i}(ppc_cpu *c) {{ qt_call_ppc(c, {i}); }}\n")
    out.append("\nconst qt_call_info qt_calls[] = {\n")
    for i, (name, sel, sizes, fam) in enumerate(rows):
        out.append(f'    {{ "{name}", 0x{sel:04X}, "{sizes}", "{fam}", q{i} }},\n')
    out.append("};\nconst unsigned qt_call_count = sizeof qt_calls / sizeof qt_calls[0];\n")
    with open(OUT, "w") as f:
        f.write("".join(out))
    print(f"{len(rows)} calls", file=sys.stderr)


if __name__ == "__main__":
    if len(sys.argv) > 2 and sys.argv[1] == "--scan":
        scan(sys.argv[2])
    else:
        gen()
