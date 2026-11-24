#!/usr/bin/env python3
"""Blue Box's own standard terminology, in the 'aeut' format.

A classic program's 'aete' often names a standard suite (Required, Core,
Text, QuickDraw Graphics, Table, Miscellaneous) and leaves it empty,
meaning "the system's terms for this suite": AppleScript took them from
the 'aeut' resource in its extension.  Blue Box carries no Apple
software, so these are its own tables of the same terms: the names and
four-character codes of the Apple Event Registry and the AppleScript
Language Guide (facts both documents publish), with descriptions written
here.  The macOS bundle's dictionary (BlueBoxHost's Terminology.swift)
fills a program's empty suites from them; osa.c's sys_terminology could
answer OSAGetSysTerminology with them when the AppleScript extension
isn't installed.

Written as a byte array to Sources/Toolbox/stdterms_gen.c.

    python3 Generators/stdterms.py
"""

import os

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), ".."))
OUT = os.path.join(ROOT, "Sources", "Toolbox", "stdterms_gen.c")

# Flags (AEUserTermTypes.h; bit 15 is the high bit).
OPT = 0x8000  # optional parameter / reply
LIST = 0x4000  # list of items
ENUM = 0x2000  # enumerated: the type is an enumeration's ID
RW = 0x1000  # property: read-write; event: changes state
PLURAL = 0x0001

NO_DIRECT = ("null", OPT | RW, "")
NO_REPLY = ("null", OPT, "")
TEXT_FORMS = ["indx", "rele", "rang", "test"]


def ev(name, code, desc, reply=NO_REPLY, direct=NO_DIRECT, params=()):
    return dict(name=name, code=code, desc=desc, reply=reply, direct=direct, params=list(params))


def cls(name, code, desc, props=(), elems=(), plural=None):
    return dict(name=name, code=code, desc=desc, props=list(props), elems=list(elems), plural=plural)


SAVO = ("saving", "savo", "savo", OPT | ENUM, "whether to save changes first")

CORE_EVENTS = [
    ev("class info", "coreqobj", "Get information about an object class",
       ("gcli", 0, "a record of the class's properties and elements"),
       ("type", OPT, "the class to describe"),
       [("in", "wrcd", "intl", OPT, "the language and script to answer in")]),
    ev("close", "coreclos", "Close an object", direct=("obj ", RW, "the object to close"),
       params=[SAVO, ("saving in", "kfil", "alis", OPT, "the file to save the object in")]),
    ev("count", "corecnte", "Count the elements of a class within an object",
       ("long", 0, "how many there are"), ("obj ", 0, "the object whose elements are counted"),
       [("each", "kocl", "type", 0, "the class of the elements to count")]),
    ev("data size", "coredsiz", "The size of an object's data in bytes",
       ("long", 0, "the size in bytes"), ("obj ", 0, "the object to measure"),
       [("as", "rtyp", "type", OPT, "the data type to measure the data as")]),
    ev("delete", "coredelo", "Delete an element from an object", direct=("obj ", RW, "the element to delete")),
    ev("duplicate", "coreclon", "Copy objects", ("obj ", 0, "the copies"), ("obj ", RW, "the objects to copy"),
       [("to", "insh", "insl", OPT, "where the copies go")]),
    ev("event info", "coregtei", "Get information about the events of an event class",
       ("evin", LIST, "the events and their parameters"), ("type", 0, "the event class to describe"),
       [("in", "wrcd", "intl", OPT, "the language and script to answer in")]),
    ev("exists", "coredoex", "Whether an object exists", ("bool", 0, "true if it exists"),
       ("obj ", 0, "the object to look for")),
    ev("make", "corecrel", "Make a new element", ("obj ", 0, "the new object"), NO_DIRECT,
       [("new", "kocl", "type", 0, "the class of the new element"),
        ("at", "insh", "insl", 0, "where the new element goes"),
        ("with data", "data", "****", OPT, "the new element's data"),
        ("with properties", "prdt", "reco", OPT, "the new element's properties")]),
    ev("move", "coremove", "Move objects", ("obj ", 0, "the objects where they now are"),
       ("obj ", RW, "the objects to move"), [("to", "insh", "insl", 0, "where they go")]),
    ev("open", "aevtodoc", "Open objects", direct=("obj ", RW, "the objects to open")),
    ev("print", "aevtpdoc", "Print objects", direct=("obj ", 0, "the objects to print")),
    ev("quit", "aevtquit", "Quit the application", params=[SAVO]),
    ev("save", "coresave", "Save an object", direct=("obj ", RW, "the object to save"),
       params=[("in", "kfil", "alis", OPT, "the file to save it in"),
               ("as", "fltp", "type", OPT, "the file type to save it as")]),
    ev("suite info", "coregtsi", "Get information about event suites",
       ("suin", LIST, "the suites and their versions"), ("type", 0, "the suite to describe"),
       [("in", "wrcd", "intl", OPT, "the language and script to answer in")]),
]

TEXT_PROPS = [
    ("color", "colr", "cRGB", RW, "the colour"),
    ("font", "font", "ctxt", RW, "the font's name"),
    ("size", "ptsz", "fixd", RW, "the size in points"),
    ("writing code", "psct", "intl", 0, "the script system and language"),
    ("style", "txst", "tsty", RW, "the text style"),
    ("uniform styles", "ustl", "tsty", 0, "the styles all of the text has"),
]

TEXT_ELEMS = [(c, TEXT_FORMS) for c in ("cha ", "cwor", "clin", "cpar", "ctxt")]

CORE_CLASSES = [
    cls("application", "capp", "An application program", [
        ("clipboard", "pcli", "****", LIST | RW, "the clipboard's contents"),
        ("frontmost", "pisf", "bool", 0, "Is this the frontmost application?"),
        ("name", "pnam", "itxt", 0, "the name"),
        ("selection", "sele", "csel", RW, "the selection the user sees"),
        ("version", "vers", "vers", 0, "the application's version"),
    ], [("docu", ["indx", "name", "rele", "rang", "test"]), ("cwin", ["indx", "name", "rele", "rang", "test"])],
        "applications"),
    cls("character", "cha ", "A character", TEXT_PROPS, plural="characters"),
    cls("document", "docu", "A document", [
        ("modified", "imod", "bool", 0, "Has the document changed since it was last saved?"),
    ], plural="documents"),
    cls("file", "file", "A file", [("stationery", "pspd", "bool", RW, "Is the file a stationery pad?")],
        plural="files"),
    cls("selection-object", "csel", "The selection the user sees", [
        ("contents", "pcnt", "type", 0, "what is selected"),
    ]),
    cls("text", "ctxt", "Text", [("font", "font", "ctxt", RW, "the font of the first character")],
        TEXT_ELEMS, plural="text"),
    cls("text style info", "tsty", "The styles on and off in a run of text", [
        ("on styles", "onst", "styl", LIST | ENUM, "the styles that are on"),
        ("off styles", "ofst", "styl", LIST | ENUM, "the styles that are off"),
    ], plural="text style infos"),
    cls("window", "cwin", "A window", [
        ("bounds", "pbnd", "qdrt", RW, "the window's rectangle"),
        ("closeable", "hclb", "bool", 0, "Has the window a close box?"),
        ("titled", "ptit", "bool", 0, "Has the window a title bar?"),
        ("index", "pidx", "long", RW, "the window's number"),
        ("floating", "isfl", "bool", 0, "Does the window float?"),
        ("modal", "pmod", "bool", 0, "Is the window modal?"),
        ("resizable", "prsz", "bool", 0, "Can the window be resized?"),
        ("zoomable", "iszm", "bool", 0, "Has the window a zoom box?"),
        ("zoomed", "pzum", "bool", RW, "Is the window zoomed?"),
        ("visible", "pvis", "bool", RW, "Is the window visible?"),
    ], plural="windows"),
    cls("insertion point", "cins", "A place between two objects", plural="insertion points"),
]

COMPARISONS = [
    ("starts with", "bgwt", "Starts with"),
    ("contains", "cont", "Contains"),
    ("ends with", "ends", "Ends with"),
    ("=", "=   ", "Equal to"),
    (">", ">   ", "Greater than"),
    ("≥", ">=  ", "Greater than or equal to"),
    ("<", "<   ", "Less than"),
    ("≤", "<=  ", "Less than or equal to"),
]

STYLES = ("styl", [
    ("plain", "plan", "Plain"), ("bold", "bold", "Bold"), ("italic", "ital", "Italic"),
    ("outline", "outl", "Outline"), ("shadow", "shad", "Shadow"), ("underline", "undl", "Underlined"),
    ("superscript", "spsc", "Superscript"), ("subscript", "sbsc", "Subscript"),
    ("strikethrough", "strk", "Struck through"), ("small caps", "smcp", "Small capitals"),
    ("all caps", "alcp", "All capitals"), ("all lowercase", "lowc", "All lower case"),
    ("condensed", "cond", "Condensed"), ("expanded", "pexp", "Expanded"), ("hidden", "hidn", "Hidden"),
])

CORE_ENUMS = [
    ("savo", [("yes", "yes ", "Save the objects"), ("no", "no  ", "Don't save them"),
              ("ask", "ask ", "Ask the user whether to save them")]),
    ("kfrm", [("index", "indx", "by index"), ("named", "name", "by name"), ("id", "ID  ", "by unique ID")]),
    STYLES,
]

TEXT_CLASSES = [
    cls("character", "cha ", "A character", [
        ("best type", "pbst", "type", 0, "the best type for the data"),
        ("class", "pcls", "type", 0, "the class"),
        ("default type", "deft", "type", 0, "the type the data comes as by default"),
    ] + TEXT_PROPS, plural="characters"),
    cls("line", "clin", "A line of text", [("justification", "pjst", "just", RW | ENUM, "how the line is aligned")],
        TEXT_ELEMS, "lines"),
    cls("paragraph", "cpar", "A paragraph", elems=TEXT_ELEMS, plural="paragraphs"),
    cls("text", "ctxt", "Text", elems=TEXT_ELEMS, plural="text"),
    cls("text flow", "cflo", "A block of text that runs on", [("name", "pnam", "itxt", RW, "the name")],
        TEXT_ELEMS, "text flows"),
    cls("word", "cwor", "A word", elems=TEXT_ELEMS, plural="words"),
]

TEXT_ENUMS = [
    ("just", [("left", "left", "Aligned on the left margin"), ("right", "rght", "Aligned on the right margin"),
              ("center", "cent", "Centred"), ("full", "full", "Aligned on both margins")]),
    STYLES,
]

GRAPHIC_PROPS = [
    ("fill color", "flcl", "cRGB", RW, "the fill colour"),
    ("fill pattern", "flpt", "cpix", RW, "the fill pattern"),
    ("pen color", "ppcl", "cRGB", RW, "the pen colour"),
    ("pen pattern", "pppa", "cpix", RW, "the pen pattern"),
    ("pen width", "ppwd", "shor", RW, "the pen width"),
    ("transfer mode", "pptm", "tran", RW | ENUM, "the transfer mode"),
]

QD_CLASSES = [
    cls("arc", "carc", "An arc", [
        ("arc angle", "parc", "fixd", RW, "the arc's angle in degrees"),
        ("bounds", "pbnd", "qdrt", RW, "the smallest rectangle around the arc"),
        ("class", "pcls", "type", 0, "the class"),
        ("definition rect", "pdrt", "qdrt", RW, "the rectangle of the oval the arc is part of"),
        ("start angle", "pang", "fixd", RW, "the angle the arc starts at, in degrees"),
    ] + GRAPHIC_PROPS, plural="arcs"),
    cls("drawing area", "cdrw", "A container of graphics", [
        ("background color", "pbcl", "cRGB", RW, "the colour of empty areas"),
        ("background pattern", "pbpt", "cpix", RW, "the pattern of empty areas"),
        ("color table", "cltb", "clrt", RW, "the colour table"),
        ("ordering", "gobs", "obj ", LIST | RW, "the graphic objects, back to front"),
        ("name", "pnam", "itxt", RW, "the name"),
        ("default location", "pnel", "QDpt", RW, "where new graphic objects go"),
        ("pixel depth", "pdpt", "shor", RW, "bits per pixel"),
        ("writing code", "psct", "intl", 0, "the script system and language of its text"),
        ("text color", "ptxc", "cRGB", RW, "the colour of new text"),
        ("default font", "ptxf", "itxt", RW, "the font of new text"),
        ("default size", "ptps", "fixd", RW, "the size of new text"),
        ("style", "txst", "tsty", RW, "the style of new text"),
        ("update on change", "pupd", "bool", RW, "Is it drawn again after each change?"),
    ], [(c, ["indx", "rele", "rang", "test"]) for c in ("cgob", "carc", "glin", "covl", "cpgn", "crec", "crrc",
                                                        "cgtx", "cpic")], "drawing areas"),
    cls("graphic line", "glin", "A line", [
        ("dash style", "pdst", "tdas", LIST | RW, "the dash style"),
        ("end point", "pend", "QDpt", RW, "where the line ends"),
        ("arrow style", "arro", "arro", RW | ENUM, "the arrow style"),
        ("start point", "pstp", "QDpt", RW, "where the line starts"),
    ] + GRAPHIC_PROPS, plural="graphic lines"),
    cls("graphic object", "cgob", "A graphic object", GRAPHIC_PROPS, plural="graphic objects"),
    cls("graphic shape", "cgsh", "A graphic shape", GRAPHIC_PROPS, plural="graphic shapes"),
    cls("graphic text", "cgtx", "Text in a drawing area", [
        ("color", "colr", "cRGB", RW, "the colour of the first character"),
        ("font", "font", "ctxt", RW, "the font of the first character"),
        ("size", "ptsz", "fixd", RW, "the size of the first character"),
        ("uniform styles", "ustl", "tsty", RW, "the styles all of the text has"),
    ], plural="graphic texts"),
    cls("graphic group", "cpic", "A group of graphics", plural="graphic groups"),
    cls("oval", "covl", "An oval", GRAPHIC_PROPS, plural="ovals"),
    cls("pixel", "cpxl", "A pixel", [("color", "colr", "cRGB", RW, "the colour")], plural="pixels"),
    cls("pixel map", "cpix", "A pixel map", elems=[("cpxl", ["indx", "rang"])], plural="pixel maps"),
    cls("polygon", "cpgn", "A polygon", [("point list", "ptlt", "QDpt", LIST | RW, "the polygon's points")]
        + GRAPHIC_PROPS, plural="polygons"),
    cls("rectangle", "crec", "A rectangle", GRAPHIC_PROPS, plural="rectangles"),
    cls("rounded rectangle", "crrc", "A rectangle with rounded corners", [
        ("corner curve height", "pchd", "shor", RW, "the height of the corners' oval"),
        ("corner curve width", "pcwd", "shor", RW, "the width of the corners' oval"),
    ] + GRAPHIC_PROPS, plural="rounded rectangles"),
]

QD_ENUMS = [
    ("tran", [("copy pixels", "cpy ", ""), ("not copy pixels", "ncpy", ""), ("or pixels", "or  ", ""),
              ("not or pixels", "ntor", ""), ("bic pixels", "bic ", ""), ("not bic pixels", "nbic", ""),
              ("xor pixels", "xor ", ""), ("not xor pixels", "nxor", ""), ("add over pixels", "addo", ""),
              ("add pin pixels", "addp", ""), ("sub over pixels", "subo", ""), ("sub pin pixels", "subp", ""),
              ("ad max pixels", "admx", ""), ("ad min pixels", "admn", ""), ("blend pixels", "blnd", "")]),
    ("arro", [("no arrow", "arno", "No arrow"), ("arrow at start", "arst", "An arrow at the start"),
              ("arrow at end", "aren", "An arrow at the end"), ("arrow at both ends", "arbo", "Arrows at both ends")]),
]

QDSP_CLASSES = [
    cls("drawing area", "cdrw", "A container of graphics", [
        ("rotation", "prot", "trot", RW, "the rotation of new objects"),
        ("scale", "pscl", "fixd", RW, "the scale of new objects"),
        ("translation", "ptrs", "QDpt", RW, "how far new objects are moved"),
    ], plural="drawing areas"),
    cls("graphic group", "cpic", "A group of graphics", plural="graphic groups"),
]

TABLE_CLASSES = [
    cls("cell", "ccel", "A cell", [
        ("class", "pcls", "type", 0, "the class"),
        ("formula", "pfor", "ctxt", RW, "the cell's formula"),
        ("protection", "ppro", "prtn", RW | ENUM, "what of the cell can change"),
    ], plural="cells"),
    cls("column", "ccol", "A column", [("name", "pnam", "itxt", RW, "the name")],
        [("ccel", ["indx", "name", "rang", "test"])], "columns"),
    cls("row", "crow", "A row", elems=[("ccel", ["indx", "name", "rang", "test"])], plural="rows"),
    cls("table", "ctbl", "A table", elems=[(c, ["indx", "name", "rang", "test"]) for c in ("ccel", "ccol", "crow")],
        plural="tables"),
]

TABLE_ENUMS = [
    ("prtn", [("read only", "nmod", "Neither values nor formulas can change"),
              ("formulas protected", "fpro", "Values can change, formulas cannot"),
              ("read/write", "modf", "Values and formulas can change")]),
]

MISC_EVENTS = [
    ev("activate", "miscactv", "Bring the application to the front"),
    ev("begin transaction", "miscbegi", "Start a transaction", ("long", 0, "the transaction's ID")),
    ev("copy", "misccopy", "Copy the selection to the clipboard"),
    ev("cut", "misccut ", "Cut the selection to the clipboard"),
    ev("do script", "miscdosc", "Run a script in the application's own language",
       ("****", OPT, "the script's result"), ("****", 0, "the script")),
    ev("end transaction", "miscendt", "End a transaction"),
    ev("paste", "miscpast", "Paste the clipboard"),
    ev("redo", "miscredo", "Do again what was undone"),
    ev("revert", "miscrvrt", "Go back to the saved version", direct=("obj ", RW, "the object to revert")),
    ev("select", "miscslct", "Select an object", direct=("obj ", RW, "the object to select")),
    ev("undo", "miscundo", "Undo the last action"),
]

TYPE_NAMES = [
    ("anything", "****"), ("type class", "type"), ("type class info", "gcli"), ("type event info", "evin"),
    ("string", "itxt"), ("writing code", "intl"), ("bounding rectangle", "qdrt"), ("point", "QDpt"),
    ("fixed", "fixd"), ("location reference", "insl"), ("application dictionary", "aete"),
    ("color table", "clrt"), ("dash style", "tdas"), ("double integer", "comp"), ("extended real", "exte"),
    ("file specification", "fss "), ("fixed point", "fpnt"), ("fixed rectangle", "frct"),
    ("long fixed", "lfxd"), ("long fixed point", "lfpt"), ("long fixed rectangle", "lfrc"),
    ("long point", "lpnt"), ("long rectangle", "lrct"), ("machine location", "mLoc"), ("menu", "cmnu"),
    ("menu item", "cmen"), ("null", "null"), ("picture", "PICT"), ("pixel map record", "tpmm"),
    ("PostScript picture", "EPS "), ("RGB16 color", "tr16"), ("RGB96 color", "tr96"),
    ("small integer", "shor"), ("small real", "sing"), ("system dictionary", "aeut"), ("rotation", "trot"),
    ("scrap styles", "styl"), ("TIFF picture", "TIFF"), ("version", "vers"), ("unsigned integer", "magn"),
    ("vector", "vect"), ("type property info", "pinf"), ("type element info", "elin"),
    ("type parameter info", "pmin"), ("type suite info", "suin"), ("target id", "targ"),
    ("plain text", "TEXT"),
]

SUITES = [
    ("Required Suite", "Terms every application should support", "reqd", [
        ev("open", "aevtodoc", "Open documents", direct=("alis", LIST | RW, "the documents to open")),
        ev("print", "aevtpdoc", "Print documents", direct=("alis", LIST, "the documents to print")),
        ev("quit", "aevtquit", "Quit the application"),
        ev("run", "aevtoapp", "Sent to an application when it is opened without documents"),
    ], [], [], []),
    ("Standard Suite", "Terms common to most applications", "core", CORE_EVENTS, CORE_CLASSES, COMPARISONS,
     CORE_ENUMS),
    ("Text Suite", "Classes for text", "TEXT", [], TEXT_CLASSES, [], TEXT_ENUMS),
    ("QuickDraw Graphics Suite", "Classes for graphics", "qdrw", [], QD_CLASSES, [], QD_ENUMS),
    ("QuickDraw Graphics Supplemental Suite", "Transformations of graphic objects", "qdsp", [], QDSP_CLASSES,
     [], []),
    ("Table Suite", "Classes for tables", "tbls", [], TABLE_CLASSES, [], TABLE_ENUMS),
    ("Miscellaneous Standards", "Editing and other common events", "misc", MISC_EVENTS, [], [], []),
    ("Type Names Suite", "Names of Apple Event Registry data types", "tpnm", [],
     [cls(n, c, "") for n, c in TYPE_NAMES], [], []),
]


class Writer:
    def __init__(self):
        self.b = bytearray()

    def u8(self, v):
        self.b.append(v & 0xFF)

    def i16(self, v):
        self.b += (v & 0xFFFF).to_bytes(2, "big")

    def code(self, s):
        b = s.encode("mac_roman")
        assert len(b) == 4, s
        self.b += b

    def pstr(self, s):
        b = s.encode("mac_roman")
        assert len(b) < 256
        self.u8(len(b))
        self.b += b

    def align(self):
        if len(self.b) & 1:
            self.u8(0)


def write_suite(w, name, desc, code, events, classes, comps, enums):
    w.pstr(name)
    w.pstr(desc)
    w.align()
    w.code(code)
    w.i16(1)
    w.i16(1)
    w.i16(len(events))
    for e in events:
        w.pstr(e["name"])
        w.pstr(e["desc"])
        w.align()
        w.code(e["code"][:4])
        w.code(e["code"][4:])
        rtype, rflags, rdesc = e["reply"]
        w.code(rtype)
        w.pstr(rdesc)
        w.align()
        w.i16(rflags)
        dtype, dflags, ddesc = e["direct"]
        w.code(dtype)
        w.pstr(ddesc)
        w.align()
        w.i16(dflags)
        w.i16(len(e["params"]))
        for pname, key, ptype, pflags, pdesc in e["params"]:
            w.pstr(pname)
            w.align()
            w.code(key)
            w.code(ptype)
            w.pstr(pdesc)
            w.align()
            w.i16(pflags)
    # Each class, then its plural: an entry of the same ID whose one
    # property, 'c@#!', has the plural flag.
    entries = []
    for c in classes:
        entries.append((c["name"], c["code"], c["desc"], c["props"], c["elems"]))
        if c["plural"]:
            entries.append((c["plural"], c["code"], "every " + c["name"],
                            [("", "c@#!", "type", PLURAL, "")], []))
    w.i16(len(entries))
    for name, code, desc, props, elems in entries:
        w.pstr(name)
        w.align()
        w.code(code)
        w.pstr(desc)
        w.align()
        w.i16(len(props))
        for pname, key, ptype, pflags, pdesc in props:
            w.pstr(pname)
            w.align()
            w.code(key)
            w.code(ptype)
            w.pstr(pdesc)
            w.align()
            w.i16(pflags)
        w.i16(len(elems))
        for ecode, forms in elems:
            w.code(ecode)
            w.i16(len(forms))
            for f in forms:
                w.code(f)
    w.i16(len(comps))
    for name, code, desc in comps:
        w.pstr(name)
        w.align()
        w.code(code)
        w.pstr(desc)
        w.align()
    w.i16(len(enums))
    for code, items in enums:
        w.code(code)
        w.i16(len(items))
        for name, icode, desc in items:
            w.pstr(name)
            w.align()
            w.code(icode)
            w.pstr(desc)
            w.align()


def build():
    w = Writer()
    w.u8(1)  # version 1.0
    w.u8(0)
    w.i16(0)  # English
    w.i16(0)  # Roman
    w.i16(len(SUITES))
    for s in SUITES:
        write_suite(w, *s)
    return bytes(w.b)


def main():
    data = build()
    lines = []
    for i in range(0, len(data), 16):
        lines.append("    " + " ".join("0x%02X," % b for b in data[i:i + 16]))
    text = (
        "/* Generated by Generators/stdterms.py: do not edit.\n"
        " * Blue Box's standard terminology, in the 'aeut' format (stdterms.h). */\n"
        "#include \"stdterms.h\"\n\n"
        "const uint8_t bb_standard_terminology[] = {\n" + "\n".join(lines) + "\n};\n\n"
        "const uint32_t bb_standard_terminology_size = sizeof bb_standard_terminology;\n\n"
        "const uint8_t *bb_standard_terminology_ptr(void) { return bb_standard_terminology; }\n"
    )
    with open(OUT, "w") as f:
        f.write(text)
    print("%s: %d bytes" % (OUT, len(data)))


if __name__ == "__main__":
    main()
