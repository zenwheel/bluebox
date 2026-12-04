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

Two more terminologies in the same format, for Blue Box's own AppleScript
(M14), whose compiler reads names and whose decompiler writes them: the
language's own terms (the AppleScript suite: its classes, its constants
and properties, the subroutine prepositions) and the Standard Additions
it implements natively (as_osax.c), named and coded as AppleScript 1.1-1.3
named them.

Written as byte arrays to Sources/Toolbox/stdterms_gen.c.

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


# ---- AppleScript's own terms (the 'ascr' suite) ----

PREPOSITIONS = [
    ("at", "at  "), ("from", "from"), ("for", "for "), ("to", "to  "), ("thru", "thru"), ("through", "thgh"),
    ("by", "by  "), ("on", "on  "), ("into", "into"), ("onto", "onto"), ("between", "btwn"),
    ("against", "agst"), ("out of", "outo"), ("instead of", "isto"), ("aside from", "asdf"),
    ("around", "arnd"), ("beside", "bsid"), ("beneath", "bnth"), ("under", "undr"), ("over", "over"),
    ("above", "abve"), ("below", "belw"), ("apart from", "aprt"), ("given", "givn"), ("with", "with"),
    ("without", "wout"), ("about", "abou"), ("since", "snce"), ("until", "till"),
]

AS_EVENTS = [
    ev("error", "ascrerr ", "Raise an error", ("****", 0, ""), ("****", OPT | RW, "the error's message"),
       [("number", "errn", "shor", OPT, "the error's number"),
        ("partial result", "ptlr", "list", OPT, "what was done before the error"),
        ("from", "erob", "****", OPT, "the object that caused it"),
        ("to", "errt", "type", OPT, "the class it was being made into")]),
    ev("launch", "ascrnoop", "Start an application without its run handler", ("****", 0, ""),
       ("****", OPT | RW, "")),
    ev("log", "ascrcmnt", "Write to the event log", ("****", 0, ""), ("****", OPT | RW, "what to write")),
    ev("idle", "miscidle", "Sent to a stay-open script application when it is idle",
       ("long", 0, "the seconds until the next idle"), NO_DIRECT),
    ev("Call•subroutine", "ascrpsbr", "A subroutine call", ("****", 0, ""), ("****", OPT | RW, ""),
       [(n, c, "****", OPT, "a preposition") for n, c in PREPOSITIONS]),
]

def plural(name, code, desc, props=(), many=None):
    return cls(name, code, desc, props, plural=many or name + "s")

AS_CLASSES = [
    plural("item", "cobj", "An item of any type", [
        ("properties", "pALL", "reco", RW, "every property of the object, as a record"),
    ]),
    plural("text item", "citm", "A piece of text between the text item delimiters"),
    plural("date", "ldt ", "A date and time", [
        ("weekday", "wkdy", "wkdy", 0, "the day of the week"),
        ("month", "mnth", "mnth", 0, "the month"),
        ("day", "day ", "long", RW, "the day of the month"),
        ("year", "year", "long", RW, "the year"),
        ("time", "time", "long", RW, "the seconds since midnight"),
        ("date string", "dstr", "TEXT", 0, "the date as text"),
        ("time string", "tstr", "TEXT", 0, "the time as text"),
    ]),
    plural("integer", "long", "A whole number"),
    plural("boolean", "bool", "True or false"),
    plural("real", "doub", "A number with a fraction"),
    plural("list", "list", "An ordered collection of items", [("length", "leng", "long", 0, "how many items"),
                                                                ("reverse", "rvse", "list", 0, "the items backwards"),
                                                                ("rest", "rest", "list", 0, "all but the first")]),
    plural("record", "reco", "A collection of labelled items"),
    plural("script", "scpt", "A script", [("parent", "pare", "scpt", 0, "the script it inherits from"),
                                         ("name", "pnam", "TEXT", 0, "its name")]),
    plural("string", "TEXT", "A sequence of characters"),
    cls("styled text", "STXT", "Text with styles"),
    plural("number", "nmbr", "An integer or a real"),
    plural("class", "pcls", "The type of a value", many="classes"),
    plural("event", "evnt", "An Apple event"),
    plural("property", "prop", "A property", many="properties"),
    plural("constant", "enum", "A constant value"),
    plural("preposition", "prep", "A preposition"),
    plural("key", "keyf", "A key form"),
    plural("reference", "obj ", "A reference to an object"),
    cls("data", "data", "Raw data"),
    plural("handler", "hand", "A handler"),
    plural("alias", "alis", "A file that exists", many="aliases"),
    plural("file", "file", "A file, which may not exist yet"),
    cls("file specification", "fss ", "A file system specification"),
    plural("application", "capp", "An application", [
        ("result", "rslt", "****", RW, "the result of the last statement"),
        ("space", "spac", "TEXT", 0, "a space"),
        ("return", "ret ", "TEXT", 0, "a return"),
        ("tab", "tab ", "TEXT", 0, "a tab"),
        ("quote", "quot", "TEXT", 0, "a double quote"),
        ("pi", "pi  ", "doub", 0, "pi"),
        ("text item delimiters", "txdl", "list", RW, "what text items are separated by"),
        ("AppleScript", "ascr", "scpt", 0, "AppleScript, the script all others inherit from"),
        ("version", "vers", "vers", 0, "AppleScript's version"),
        ("name", "pnam", "TEXT", 0, "the name"),
        ("minutes", "min ", "long", 0, "seconds in a minute"),
        ("hours", "hour", "long", 0, "seconds in an hour"),
        ("days", "days", "long", 0, "seconds in a day"),
        ("weeks", "week", "long", 0, "seconds in a week"),
    ]),
    cls("app", "capp", "An application"),
    cls("missing value", "msng", "Nothing there"),
    plural("RGB color", "cRGB", "A red, green and blue colour"),
    plural("machine", "mach", "A computer"),
    plural("zone", "zone", "An AppleTalk zone"),
    cls("seconds", "scnd", "Seconds"),
    cls("upper case", "case", "Text in capitals"),
    cls("list or record", "lr  ", "A list or a record"),
    cls("list or string", "ls  ", "A list or text"),
    cls("list, record or text", "lrs ", "A list, a record or text"),
    cls("number or string", "ns  ", "A number or text"),
    cls("number, date or text", "nds ", "A number, a date or text"),
] + [cls(n, c, "") for n, c in [
    ("January", "jan "), ("February", "feb "), ("March", "mar "), ("April", "apr "), ("May", "may "),
    ("June", "jun "), ("July", "jul "), ("August", "aug "), ("September", "sep "), ("October", "oct "),
    ("November", "nov "), ("December", "dec "), ("Monday", "mon "), ("Tuesday", "tue "),
    ("Wednesday", "wed "), ("Thursday", "thu "), ("Friday", "fri "), ("Saturday", "sat "), ("Sunday", "sun "),
]]

AS_ENUMS = [
    ("cons", [("case", "case", ""), ("diacriticals", "diac", ""), ("white space", "whit", ""),
              ("hyphens", "hyph", ""), ("expansion", "expa", ""), ("punctuation", "punc", ""),
              ("application responses", "rmte", "")]),
    ("misc", [("current application", "cura", "the application the script runs in")]),
]

# ---- The Standard Additions (as_osax.c) ----

FOLDERS = [
    ("apple menu", "amnu"), ("apple menu items", "amnu"), ("application support", "asup"),
    ("control panels", "ctrl"), ("control strip modules", "sdev"), ("desktop", "desk"),
    ("extensions", "extn"), ("fonts", "font"), ("launcher items", "laun"), ("preferences", "pref"),
    ("printer descriptions", "ppdf"), ("printer drivers", "ƒprd"), ("printmonitor", "prnt"),
    ("scripting additions", "\u0192scr"), ("shared libraries", "ƒlib"), ("shutdown items", "shdf"),
    ("startup items", "strt"), ("startup disk", "boot"), ("system folder", "macs"),
    ("temporary items", "temp"), ("trash", "trsh"), ("voices", "fvoc"), ("stationery", "odst"),
    ("frontmost application", "egfp"), ("help", "ƒhlp"), ("modem scripts", "ƒmod"),
    ("internet plugins", "ƒnet"), ("apple extras", "aex "), ("applications", "apps"),
    ("documents", "docs"), ("scripts", "scrƒ"),
]

OSAX_EVENTS = [
    ev("display dialog", "sysodlog", "Show a dialog", ("askr", 0, "the button pressed and the answer typed"),
       ("TEXT", 0, "the message"),
       [("default answer", "dtxt", "TEXT", OPT, "text to edit"),
        ("buttons", "btns", "list", OPT, "up to three button names"),
        ("default button", "dflt", "****", OPT, "the button Return presses"),
        ("with icon", "disp", "****", OPT, "stop, note, caution, or an icon's ID or name"),
        ("giving up after", "givu", "long", OPT, "seconds to wait before giving up")]),
    ev("beep", "sysobeep", "Sound the system beep", direct=("long", OPT, "how many times")),
    ev("choose file", "sysostdf", "Ask for a file", ("alis", 0, "the file chosen"), NO_DIRECT,
       [("with prompt", "prmp", "TEXT", OPT, "the prompt"),
        ("of type", "ftyp", "list", OPT, "the file types to show")]),
    ev("choose folder", "sysostfl", "Ask for a folder", ("alis", 0, "the folder chosen"), NO_DIRECT,
       [("with prompt", "prmp", "TEXT", OPT, "the prompt")]),
    ev("choose application", "sysoppcb", "Ask for an application", ("capp", 0, "the application"), NO_DIRECT,
       [("with title", "appr", "TEXT", OPT, "the dialog's title"),
        ("with prompt", "prmp", "TEXT", OPT, "the prompt"),
        ("as", "rtyp", "type", OPT, "application or alias")]),
    ev("choose from list", "gtqpchlt", "Ask for items from a list", ("list", 0, "the items chosen, or false"),
       ("list", 0, "the items to choose from"),
       [("with prompt", "prmp", "TEXT", OPT, "the prompt"),
        ("default items", "inSL", "list", OPT, "the items chosen at first"),
        ("OK button name", "okbt", "TEXT", OPT, "the OK button's name"),
        ("cancel button name", "cnbt", "TEXT", OPT, "the Cancel button's name"),
        ("multiple selections allowed", "mlsl", "bool", OPT, "whether several can be chosen"),
        ("empty selection allowed", "empL", "bool", OPT, "whether none can be chosen")]),
    ev("current date", "misccurd", "The date and time now", ("ldt ", 0, "now")),
    ev("delay", "sysodela", "Wait", direct=("long", OPT, "the seconds to wait")),
    ev("random number", "sysorand", "A random number", ("nmbr", 0, "the number"),
       ("nmbr", OPT, "the upper limit"),
       [("from", "from", "nmbr", OPT, "the lowest"), ("to", "to  ", "nmbr", OPT, "the highest"),
        ("with seed", "seed", "long", OPT, "a seed to start from")]),
    ev("round", "sysorond", "Round a number", ("long", 0, "the rounded number"), ("doub", 0, "the number"),
       [("rounding", "dire", "rdir", OPT | ENUM, "which way")]),
    ev("ASCII character", "sysontoc", "The character for a code", ("TEXT", 0, "the character"),
       ("shor", 0, "the code")),
    ev("ASCII number", "sysocton", "The code of a character", ("shor", 0, "the code"),
       ("TEXT", 0, "the character")),
    ev("offset", "sysooffs", "Where one text is in another", ("long", 0, "the position, or 0"), NO_DIRECT,
       [("of", "psof", "TEXT", 0, "the text to find"), ("in", "psin", "TEXT", 0, "the text to look in")]),
    ev("time to GMT", "sysoGMT ", "The difference from Greenwich", ("long", 0, "seconds")),
    ev("info for", "sysonfo4", "Information about a file", ("asfe", 0, "the file's information"),
       ("fss ", 0, "the file")),
    ev("list folder", "earslfdr", "The names of a folder's items", ("list", 0, "the names"),
       ("alis", 0, "the folder"), [("invisibles", "lfiv", "bool", OPT, "whether to list invisible items")]),
    ev("path to", "earsffdr", "Where a folder or the script is", ("alis", 0, "the folder"),
       ("type", 0, "the folder"), [("from", "from", "fldm", OPT | ENUM, "the domain"),
                                   ("as", "rtyp", "type", OPT, "alias or string")]),
    ev("load script", "sysoload", "Load a compiled script", ("scpt", 0, "the script"), ("alis", 0, "the file")),
    ev("store script", "sysostor", "Store a script object in a file", direct=("scpt", 0, "the script"),
       params=[("in", "fpth", "fss ", OPT, "the file"),
               ("replacing", "savo", "savo", OPT | ENUM, "whether to replace a file there")]),
    ev("run script", "sysodsct", "Run a script", ("****", 0, "its result"), ("scpt", 0, "the script"),
       [("with parameters", "plst", "list", OPT, "its run handler's parameters"),
        ("in", "scsy", "TEXT", OPT, "the scripting component")]),
    ev("open for access", "rdwropen", "Open a file for reading and writing", ("shor", 0, "its reference number"),
       ("fss ", 0, "the file"), [("write permission", "perm", "bool", OPT, "whether it can be written")]),
    ev("close access", "rdwrclos", "Close a file", direct=("****", 0, "the file or its reference number")),
    ev("read", "rdwrread", "Read from a file", ("****", 0, "what was read"), ("****", 0, "the file"),
       [("from", "rdfm", "long", OPT, "where to start"), ("for", "nmwr", "long", OPT, "how many bytes"),
        ("to", "rdto", "long", OPT, "where to stop"), ("before", "rdbf", "TEXT", OPT, "a character to stop before"),
        ("until", "rdut", "TEXT", OPT, "a character to stop after"),
        ("using delimiter", "deli", "TEXT", OPT, "what separates the items"),
        ("as", "as  ", "type", OPT, "the kind of data")]),
    ev("write", "rdwrwrit", "Write to a file", direct=("****", 0, "the data"),
       params=[("to", "refn", "****", 0, "the file"), ("starting at", "wrat", "long", OPT, "where"),
               ("for", "nmwr", "long", OPT, "how many bytes"), ("as", "as  ", "type", OPT, "the kind of data")]),
    ev("get eof", "rdwrgeof", "A file's length", ("long", 0, "the length"), ("****", 0, "the file")),
    ev("set eof", "rdwrseof", "Set a file's length", direct=("****", 0, "the file"),
       params=[("to", "set2", "long", 0, "the new length")]),
    ev("new file", "sysonwfl", "Ask for a new file's name and place", ("fss ", 0, "the file"), NO_DIRECT,
       [("with prompt", "prmt", "TEXT", OPT, "the prompt"),
        ("default name", "dfnm", "TEXT", OPT, "the name at first")]),
    ev("mount volume", "aevtmvol", "Mount a file server volume", direct=("TEXT", 0, "the volume"),
       params=[("on server", "SRVR", "TEXT", OPT, "the server"),
               ("in AppleTalk zone", "ZONE", "TEXT", OPT, "its zone"),
               ("as user name", "USER", "TEXT", OPT, "the user"),
               ("with password", "PASS", "TEXT", OPT, "the password")]),
    ev("open location", "GURLGURL", "Open a URL", direct=("TEXT", OPT, "the URL"),
       params=[("error reporting", "errr", "bool", OPT, "whether to report errors")]),
    ev("the clipboard", "JonsgClp", "What is on the clipboard", ("****", 0, "the clipboard's contents")),
    ev("set the clipboard to", "JonspClp", "Put something on the clipboard",
       direct=("****", 0, "what to put there")),
    ev("say", "sysottos", "Speak text", direct=("TEXT", 0, "the text"),
       params=[("displaying", "DISP", "TEXT", OPT, "text to show"),
               ("using", "VOIC", "TEXT", OPT, "the voice"),
               ("waiting until completion", "wfsp", "bool", OPT, "whether to wait")]),
    ev("set volume", "aevtstvl", "Set the sound volume", direct=("nmbr", 0, "0 to 7")),
    ev("scripting components", "sysocpls", "The scripting components", ("list", 0, "their names")),
]

OSAX_CLASSES = [
    cls("dialog reply", "askr", "What display dialog answers", [
        ("button returned", "bhit", "TEXT", 0, "the button pressed"),
        ("text returned", "ttxt", "TEXT", 0, "the text typed"),
        ("gave up", "gavu", "bool", 0, "whether it gave up"),
    ]),
    cls("file information", "asfe", "What info for answers", [
        ("name", "pnam", "TEXT", 0, "the name"),
        ("creation date", "ascd", "ldt ", 0, "when it was made"),
        ("modification date", "asmo", "ldt ", 0, "when it was changed"),
        ("icon position", "iloc", "QDpt", 0, "where its icon is"),
        ("visible", "pvis", "bool", 0, "whether it can be seen"),
        ("size", "ptsz", "long", 0, "its size in bytes"),
        ("folder", "asdr", "bool", 0, "whether it is a folder"),
        ("alias", "alis", "bool", 0, "whether it is an alias"),
        ("locked", "aslk", "bool", 0, "whether it is locked"),
        ("file creator", "asct", "TEXT", 0, "its creator"),
        ("file type", "asty", "TEXT", 0, "its type"),
        ("short version", "assv", "TEXT", 0, "its short version"),
        ("long version", "aslv", "TEXT", 0, "its long version"),
        ("default application", "asda", "alis", 0, "what opens it"),
    ]),
]

OSAX_ENUMS = [
    ("rdir", [("up", "rdup", ""), ("down", "rddn", ""), ("toward zero", "rd2z", ""),
              ("to nearest", "rdtn", ""), ("as taught in school", "rdas", "")]),
    ("afdr", [(n, c, "") for n, c in FOLDERS]),
    ("stic", [("stop", "\0\0\0\0", ""), ("note", "\0\0\0\1", ""), ("caution", "\0\0\0\2", "")]),
]

AS_SUITES = [
    ("AppleScript Suite", "AppleScript's own terms", "ascr", AS_EVENTS, AS_CLASSES, [], AS_ENUMS),
]

OSAX_SUITES = [
    ("Standard Additions", "The scripting additions Blue Box has built in", "syso", OSAX_EVENTS, OSAX_CLASSES,
     [], OSAX_ENUMS),
]


# The Finder's suite as System 7.5's Finder named it (the Apple Event
# Registry's Finder suite), for a script's `tell application "Finder"` when
# no Finder with its own 'aete' is on the disks: Blue Box's stand-in
# (finder_suite.c) answers these.
ITEM_PROPS = [
    ("name", "pnam", "TEXT", RW, "the item's name"),
    ("kind", "kind", "TEXT", 0, "what kind of item it is"),
    ("size", "ptsz", "long", 0, "its size in bytes"),
    ("physical size", "phys", "long", 0, "the space it takes on the disk"),
    ("creation date", "ascd", "ldt ", 0, "when it was made"),
    ("modification date", "asmo", "ldt ", 0, "when it was last changed"),
    ("label index", "labi", "long", RW, "its label's number"),
    ("locked", "aslk", "bool", 0, "whether it is locked"),
    ("comment", "comt", "TEXT", 0, "its comment"),
    ("container", "ctnr", "obj ", 0, "the folder or disk it is in"),
    ("disk", "cdis", "obj ", 0, "the disk it is on"),
    ("properties", "pALL", "reco", 0, "every property of the item, as a record"),
]
PROCESS_PROPS = [
    ("name", "pnam", "TEXT", 0, "the process's name"),
    ("file", "file", "obj ", 0, "the file the process runs from"),
    ("file type", "asty", "TEXT", 0, "the type of that file"),
    ("creator type", "fcrt", "TEXT", 0, "the creator of that file"),
    ("visible", "pvis", "bool", RW, "whether its windows are shown"),
    ("frontmost", "pisf", "bool", RW, "whether it is the frontmost process"),
    ("partition size", "appt", "long", 0, "the memory given it, in bytes"),
    ("partition space used", "pusd", "long", 0, "how much of that it uses, in bytes"),
    ("properties", "pALL", "reco", 0, "every property of the process, as a record"),
]
ITEM_FORMS = ["indx", "name", "test"]
FINDER_CLASSES = [
    cls("application", "capp", "The Finder", [
        ("startup disk", "sdsk", "obj ", 0, "the disk the system started from"),
        ("desktop", "desk", "obj ", 0, "the desktop"),
        ("trash", "trsh", "obj ", 0, "the Trash"),
    ], [(c, ITEM_FORMS) for c in ("cobj", "file", "cfol", "cdis", "ctnr", "appf", "docf", "alia", "prcs", "pcap", "pcda")]),
    cls("item", "cobj", "Anything the Finder shows", ITEM_PROPS, plural="items"),
    cls("container", "ctnr", "A disk or folder", [],
        [(c, ITEM_FORMS) for c in ("cobj", "file", "cfol", "ctnr", "appf", "docf", "alia")], plural="containers"),
    cls("disk", "cdis", "A volume", [], [(c, ITEM_FORMS) for c in ("cobj", "file", "cfol")], plural="disks"),
    cls("folder", "cfol", "A folder", [], [(c, ITEM_FORMS) for c in ("cobj", "file", "cfol")], plural="folders"),
    cls("file", "file", "A file", [
        ("file type", "asty", "TEXT", RW, "its type"),
        ("creator type", "fcrt", "TEXT", RW, "its creator"),
    ], plural="files"),
    cls("application file", "appf", "An application program", [], plural="application files"),
    cls("document file", "docf", "A document", [], plural="document files"),
    cls("alias file", "alia", "An alias", [], plural="alias files"),
    cls("process", "prcs", "A program running", PROCESS_PROPS, plural="processes"),
    cls("application process", "pcap", "An application running", [], plural="application processes"),
    cls("desk accessory process", "pcda", "A desk accessory running", [], plural="desk accessory processes"),
]
FINDER_EVENTS = [
    ev("reveal", "miscmvis", "Bring an item into view", direct=("obj ", RW, "the item to show")),
    ev("empty", "fndrempt", "Empty the Trash", direct=("obj ", OPT, "the Trash")),
]
FINDER_SUITES = [
    ("Finder Suite", "The Finder's items and their commands", "fndr", FINDER_EVENTS, FINDER_CLASSES, [], []),
]


class Writer:
    def __init__(self):
        self.b = bytearray()

    def u8(self, v):
        self.b.append(v & 0xFF)

    def i16(self, v):
        self.b += (v & 0xFFFF).to_bytes(2, "big")

    def code(self, s):
        b = s.encode("mac_roman") if not all(ord(ch) < 4 for ch in s) else bytes(ord(ch) for ch in s)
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


def build(suites):
    w = Writer()
    w.u8(1)  # version 1.0
    w.u8(0)
    w.i16(0)  # English
    w.i16(0)  # Roman
    w.i16(len(suites))
    for s in suites:
        write_suite(w, *s)
    return bytes(w.b)


def array(name, data):
    lines = []
    for i in range(0, len(data), 16):
        lines.append("    " + " ".join("0x%02X," % b for b in data[i:i + 16]))
    return ("const uint8_t %s[] = {\n" % name + "\n".join(lines) + "\n};\n\n"
            "const uint32_t %s_size = sizeof %s;\n\n" % (name, name))


def main():
    data = build(SUITES)
    text = (
        "/* Generated by Generators/stdterms.py: do not edit.\n"
        " * Blue Box's standard terminology, in the 'aeut' format (stdterms.h). */\n"
        "#include \"stdterms.h\"\n\n"
        + array("bb_standard_terminology", data)
        + "const uint8_t *bb_standard_terminology_ptr(void) { return bb_standard_terminology; }\n\n"
        + array("bb_applescript_terminology", build(AS_SUITES))
        + array("bb_additions_terminology", build(OSAX_SUITES))
        + array("bb_finder_terminology", build(FINDER_SUITES))
    )
    with open(OUT, "w") as f:
        f.write(text)
    print("%s: %d bytes" % (OUT, len(data)))


if __name__ == "__main__":
    main()
