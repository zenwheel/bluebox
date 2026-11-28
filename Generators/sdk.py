"""The native SDK's generated half (M11, docs/SDK.md).

Called from gen.py once the definitions are loaded.  Reads the `sdk` item of
Generators/defs/sdk.yaml and writes

    Sources/BlueBoxSDK/include/BlueBoxSDK_gen.h   records, references, callbacks, prototypes
    Sources/BlueBoxSDK/sdk_gen.c                  the shims, converters, callback natives, accessors

Each shim takes host-order arguments, copies what the Toolbox reads into
guest memory (on the 68k stack, sdk_runtime.c's frames), calls tb_<Name>,
and copies back what it wrote.  How an argument travels is decided by its
type in the definitions; a type this cannot marshal is an error.
"""

import glob
import os
import re

import yaml

# gen.py's module (run as __main__, so not importable by name): set by gen_sdk.
gen = None
IMPLEMENTED = set()


def load_spec():
    for path in sorted(glob.glob(os.path.join(gen.ROOT, "Generators", "defs", "*.yaml"))):
        with open(path) as f:
            for item in yaml.safe_load(f) or []:
                if "sdk" in item:
                    return item["sdk"]
    raise SystemExit("sdk.yaml: no sdk item")


class SDK:
    def __init__(self, spec):
        self.spec = spec
        self.records = list(spec["records"])
        self.objects = {}  # any name -> the reference type
        self.object_types = []
        for names in spec["objects"]:
            if isinstance(names, dict):
                for n in names["from"]:
                    self.objects[n] = names["ref"]
                continue
            self.object_types.append(names)
            for n in names:
                self.objects[n] = n
        self.callbacks = list(spec["callbacks"])
        self.pb_records = list(spec.get("pb_records") or [])
        self.pb_unions = dict(spec.get("pb_unions") or {})
        self.buffers = spec.get("buffers") or {}
        self.native_handles = spec.get("native_handles") or {}
        self.sizes = spec.get("sizes") or {}
        self.arrays = spec.get("arrays") or {}
        self.ignore = spec.get("ignore") or {}
        self.const = spec.get("const") or {}
        self.hand_records = list(spec.get("hand_records") or [])
        self.typedefs = spec.get("typedefs") or {}
        self.opaque_fields = spec.get("opaque_fields") or {}
        self.refcons = spec.get("refcons") or {}
        self.arg_types = spec.get("arg_types") or {}
        # records whose converters sdk_*.c call (kept native handles, hand records' members)
        self.exported = set(spec.get("exported_records") or [])
        for how in self.native_handles.values():
            for v in how.values():
                if isinstance(v, dict):
                    self.exported.add(v["rec"])
        self.errors = []

    # ---- types ----

    def chain(self, t):
        return gen.typedef_chain(t)

    def object_of(self, t):
        """The reference type a definition type is (by its own name or a
        typedef it goes through), or None."""
        for n in self.chain(t):
            if n in self.objects:
                return self.objects[n]
        return None

    def record_of(self, t):
        for n in self.chain(t):
            if n in self.records or n in self.pb_records or n in self.pb_unions or n in self.hand_records:
                return n
        return None

    def is_string(self, t):
        for n in self.chain(t):
            if re.match(r"^(Const)?Str\d+(Param)?$", n) or n in ("StringPtr", "ConstStringPtr"):
                return True
        return False

    def scalar_type(self, t):
        names = self.chain(t)
        for special in ("Boolean", "OSErr", "DescType", "AEKeyword", "AEEventClass", "AEEventID", "AEReturnID",
                        "AETransactionID", "ScriptCode", "NavDialogOptionFlags", "NavAskSaveChangesAction",
                        "NavAskSaveChangesResult", "NavAskDiscardChangesResult", "NavTranslationOptions",
                        "OSType", "ResType"):
            if special in names:
                return special
        ti = gen.type_info(t)
        if not ti.scalar or ti.ptr:
            return None
        return {(1, True): "SInt8", (1, False): "UInt8", (2, True): "SInt16", (2, False): "UInt16",
                (4, True): "SInt32", (4, False): "UInt32"}[(ti.size, ti.signed)]

    def classify(self, raw, fname, aname):
        """How an argument of definition type raw travels: (kind, native
        type, extra)."""
        raw = (self.arg_types.get(fname) or {}).get(aname, raw)
        t = gen.clean(raw)
        const = bool(re.search(r"\bconst\b", raw)) or any(n.startswith("Const") for n in self.chain(t)) \
            or aname in (self.const.get(fname) or [])
        if aname in (self.ignore.get(fname) or []):
            return ("ignore", "void *", None)
        if aname in (self.refcons.get(fname) or []):
            # pointer-wide for the program, a token for the Toolbox
            return ("refcon_ptr", "SRefCon *", None) if t.endswith("*") and t != "void*" and t != "void *" \
                else ("refcon", "SRefCon", None)
        if fname in self.arrays and aname in self.arrays[fname]:
            a = self.arrays[fname][aname]
            return ("array", "const " + a["type"] + " *", a)
        if fname in self.buffers and aname in self.buffers[fname]:
            return ("buffer", "const void *", self.buffers[fname][aname])
        if aname in (self.native_handles.get(fname) or {}):
            how = self.native_handles[fname][aname]
            if isinstance(how, dict):  # copied in and back, as its record says
                return ("native_handle", how.get("type", "Handle"), how)
            return ("native_handle", "Handle", {"rec": how})
        if aname in (self.sizes.get(fname) or []):
            # a byte count the classic interfaces spell Size (a long here)
            if t.endswith("*"):
                return ("scalar_ptr", "Size *", ("Size", 4))
            return ("scalar", "Size", None)
        if t in self.callbacks:
            return ("callback", t, None)
        obj = self.object_of(t)
        if obj:
            return ("ref", obj, None)
        if self.is_string(t):
            return ("pstr_in" if const else "pstr_out", "ConstStr255Param" if const else "StringPtr", None)
        rec = self.record_of(t)
        if rec:
            ti = gen.type_info(t)
            if ti.ptr:
                return ("rec_ptr", ("const " if const else "") + rec + " *", (rec, const))
            if ti.size <= 4:
                return ("rec_val", rec, rec)
            return ("rec_ptr", "const " + rec + " *", (rec, True))
        if not t.endswith("*") and self.chain(t)[-1].endswith("*"):
            t = self.chain(t)[-1]  # a pointer type's name (CInfoPBPtr)
        if t.endswith("*"):
            pointee = t[:-1].strip()
            if pointee in self.callbacks:
                return ("callback_ptr", pointee + " *", pointee)
            obj = self.object_of(pointee)
            if obj:
                return ("ref_ptr", obj + " *", obj)
            rec = self.record_of(pointee)
            if rec:
                return ("rec_ptr", ("const " if const else "") + rec + " *", (rec, const))
            st = self.scalar_type(pointee) if pointee not in ("void", "char") else None
            if st:
                return ("scalar_ptr", st + " *", (st, gen.type_info(pointee).size))
            raise ValueError(f"{aname}: pointer type {raw}")
        st = self.scalar_type(t)
        if st:
            return ("scalar", st, None)
        raise ValueError(f"{aname}: type {raw}")

    def native_return(self, raw):
        t = gen.clean(raw)
        obj = self.object_of(t)
        if obj:
            return ("ref", obj)
        if t in self.callbacks:
            return ("callback", t)
        st = self.scalar_type(t)
        if st:
            return ("scalar", st)
        raise ValueError(f"return type {raw}")


# --------------------------------------------------------------------------
# Records

def c_field_type(sdk, raw):
    """A record field's host type: (C type, array length or None, element
    size); arrays may be spelt through a typedef (Str63, SFTypeList)."""
    t = gen.clean(raw)
    for n in [t] + sdk.chain(t)[1:]:
        m = re.match(r"^(.*)\[(\w+)\]$", n)
        if m:
            k = gen.constants.get(m.group(2), m.group(2))
            k = int(k, 0) if isinstance(k, str) else int(k)
            return (sdk.scalar_type(m.group(1)), k, gen.type_info(m.group(1)).size)
    rec = sdk.record_of(t)
    if rec:
        return (rec, None, None)
    return (sdk.scalar_type(t), None, None)


# Pointer fields of the File Manager's parameter blocks (pb_records): host
# pointers in the native record.  A name is copied in and back by the
# converters; the rest are the calls' own business (sdk_files.c).
PB_POINTERS = {"ioNamePtr": "StringPtr", "ioNewName": "StringPtr", "qLink": "void *", "ioCmdAddr": "Ptr",
               "ioCompletion": "IOCompletionUPP", "ioMisc": "Ptr", "ioBuffer": "Ptr"}


def gen_records(sdk):
    h, c = [], []
    host = sdk.spec.get("host_records") or []
    pb = sdk.pb_records
    in_pack = False
    for rec in sdk.hand_records:
        # the struct is BlueBoxSDK.h's and the converters sdk_*.c's
        h.append(f"typedef struct {rec} {rec};\n")
        c.append(f"enum {{ {rec}_guest_size = {gen.struct_layout(rec)[1]} }};\n")
    if sdk.hand_records:
        h.append("\n")
    for rec in sdk.records + pb + list(sdk.pb_unions):
        is_pb = rec in pb or rec in sdk.pb_unions
        if is_pb and not in_pack:
            h.append("/* The File Manager's parameter blocks: laid out as on a 68k Mac (two-byte\n"
                     " * alignment, as Apple's headers have them on every processor), so the\n"
                     " * members of a union line up as they did; pointers are host pointers.\n"
                     " * An asynchronous call completes before it returns and then calls\n"
                     " * ioCompletion, a host function, with the parameter block. */\n"
                     "typedef void (*IOCompletionProcPtr)(void *paramBlock);\n"
                     "typedef IOCompletionProcPtr IOCompletionUPP;\n"
                     "#pragma pack(push, 2)\n\n")
            in_pack = True
        if rec in sdk.pb_unions:
            members = gen.member_list(gen.structs[rec]["members"])
            h.append(f"typedef union {rec} {{\n")
            for m in members:
                if gen.clean(m["type"]) in pb:  # (a driver's CntrlParam is not the File Manager's)
                    h.append(f"    {gen.clean(m['type'])} {m['name']};\n")
            h.append(f"}} {rec};\n\n")
            c.append(f"enum {{ {rec}_guest_size = {gen.struct_layout(rec)[1]} }};\n")
            how = sdk.pb_unions[rec] or {}
            if how.get("by"):
                # Which member a block is, by a flag in their common part.
                mtypes = {m["name"]: gen.clean(m["type"]) for m in members}
                lay = {n: o for n, o, _ in gen.struct_layout(mtypes[how["clear"]])[0]}
                off = lay[how["by"]]
                c.append(f"static void put_{rec}(sdk_frame *f, gaddr g, const {rec} *n)\n{{\n"
                         f"    if ((uint8_t)n->{how['clear']}.{how['by']} & {how['bit']})\n"
                         f"        put_{mtypes[how['set']]}(f, g, &n->{how['set']});\n    else\n"
                         f"        put_{mtypes[how['clear']]}(f, g, &n->{how['clear']});\n}}\n\n")
                c.append(f"static void get_{rec}(gaddr g, {rec} *n)\n{{\n"
                         f"    if (rd8(g + {off}u) & {how['bit']})\n"
                         f"        get_{mtypes[how['set']]}(g, &n->{how['set']});\n    else\n"
                         f"        get_{mtypes[how['clear']]}(g, &n->{how['clear']});\n}}\n\n")
            if rec in sdk.exported:
                c.append(f"void sdk_put_{rec}(sdk_frame *f, gaddr g, const {rec} *n) {{ put_{rec}(f, g, n); }}\n"
                         f"void sdk_get_{rec}(gaddr g, {rec} *n) {{ get_{rec}(g, n); }}\n\n")
            continue
        fields = gen.member_list(gen.structs[rec]["members"])
        layout = {n: (o, ti) for n, o, ti in gen.struct_layout(rec)[0]}
        size = gen.struct_layout(rec)[1]
        if rec in host:
            h.append("#ifndef __MACTYPES__ /* else MacTypes.h's, the same */\n")
        h.append(f"typedef struct {rec} {{\n")
        frame = "sdk_frame *f, " if is_pb else ""
        put = [f"static void put_{rec}({frame}gaddr g, const {rec} *n)\n{{\n"]
        get = [f"static void get_{rec}(gaddr g, {rec} *n)\n{{\n"]
        names = []
        opaque = sdk.opaque_fields.get(rec) or {}
        for m in fields:
            name = m["name"]
            off, ti = layout[name]
            if name in opaque:
                # the program's own: not given to the Toolbox, kept as it was
                h.append(f"    {opaque[name]} {name};\n")
                put.append(f"    wr32(g + {off}u, 0); /* {name}: the program's */\n")
                continue
            if is_pb and ti.ptr:
                ptype = PB_POINTERS.get(name)
                if not ptype:
                    raise ValueError(f"{rec}.{name}: a pointer field")
                h.append(f"    {ptype} {name};\n")
                if ptype == "StringPtr":
                    names.append(name)
                    put.append(f"    wr32(g + {off}u, sdk_pstr_in(f, n->{name}));\n")
                    get.append(f"    if (n->{name} && rd32(g + {off}u))\n        sdk_pstr_out(rd32(g + {off}u), n->{name});\n")
                continue
            ctype, n, esize = c_field_type(sdk, m["type"])
            if n:
                w = {1: "8", 2: "16", 4: "32"}[esize]
                h.append(f"    {ctype} {name}[{n}];\n")
                put.append(f"    for (int i = 0; i < {n}; i++)\n        wr{w}(g + {off}u + (uint32_t)i * {esize}u, (uint{w}_t)n->{name}[i]);\n")
                get.append(f"    for (int i = 0; i < {n}; i++)\n        n->{name}[i] = ({ctype})rd{w}(g + {off}u + (uint32_t)i * {esize}u);\n")
                if ti.size != n * esize:
                    raise ValueError(f"{rec}.{name}: array size")
            elif rec in host:
                h.append(f"    short {name};\n")
                w = {1: "8", 2: "16", 4: "32"}[ti.size]
                put.append(f"    wr{w}(g + {off}u, (uint{w}_t)n->{name});\n")
                get.append(f"    n->{name} = (short)rd{w}(g + {off}u);\n")
            elif sdk.object_of(gen.clean(m["type"])):
                # a reference the record holds (an AEDesc's dataHandle)
                ref = sdk.object_of(gen.clean(m["type"]))
                h.append(f"    {ref} {name};\n")
                put.append(f"    wr32(g + {off}u, SDK_G(n->{name}));\n")
                get.append(f"    n->{name} = ({ref})SDK_N(rd32(g + {off}u));\n")
            elif ctype in sdk.records:
                h.append(f"    {ctype} {name};\n")
                put.append(f"    put_{ctype}(g + {off}u, &n->{name});\n")
                get.append(f"    get_{ctype}(g + {off}u, &n->{name});\n")
            else:
                if not ctype:
                    raise ValueError(f"{rec}.{name}: type {m['type']}")
                h.append(f"    {ctype} {name};\n")
                w = {1: "8", 2: "16", 4: "32"}[ti.size]
                put.append(f"    wr{w}(g + {off}u, (uint{w}_t)n->{name});\n")
                get.append(f"    n->{name} = ({ctype})rd{w}(g + {off}u);\n")
        h.append(f"}} {rec};\n")
        h.append("#endif\n\n" if rec in host else "\n")
        for td in sdk.typedefs.get(rec) or []:
            h.append(td + "\n")
        if sdk.typedefs.get(rec):
            h.append("\n")
        put.append("}\n\n")
        get.append("}\n\n")
        c.append(f"enum {{ {rec}_guest_size = {size} }};\n")
        c += put + get
        if rec in sdk.exported:
            # for the hand-written calls that keep a copy (sdk_print.c)
            c.append(f"void sdk_put_{rec}(gaddr g, const {rec} *n) {{ put_{rec}(g, n); }}\n"
                     f"void sdk_get_{rec}(gaddr g, {rec} *n) {{ get_{rec}(g, n); }}\n"
                     f"const unsigned sdk_guest_size_{rec} = {size};\n\n")
    if in_pack:
        h.append("#pragma pack(pop)\n\n")
        for alias, target in (sdk.spec.get("pb_pointers") or {}).items():
            h.append(f"typedef {target} *{alias};\n")
        h.append("\n")
    return "".join(h), "".join(c)


# --------------------------------------------------------------------------
# Functions

def find_function(name):
    found = [f for f in gen.functions if f.get("name") == name]
    if not found:
        raise ValueError("no definition")
    return found[-1]


def guest_of(kind, expr):
    return f"SDK_G({expr})"


def gen_function(sdk, name):
    fn = find_function(name)
    if name not in IMPLEMENTED:
        raise ValueError("no tb_ routine implements it")
    sig = gen.signature(fn)
    if sig["conv"] != "stack":
        raise ValueError("register-based call")
    tb_params = gen.c_params(sig)
    args = fn.get("args") or []
    params, pre, post, call = [], [], [], []
    for i, a in enumerate(args):
        an = a.get("name") or f"arg{i}"
        kind, ntype, extra = sdk.classify(a["type"], name, an)
        tb_type = tb_params[i].rsplit(" ", 1)[0]
        g = f"g_{an}"
        if kind == "ignore":
            params.append(f"void *{an}")
            pre.append(f"    (void){an};\n")
            call.append("0")
        elif kind == "scalar":
            params.append(f"{ntype} {an}")
            call.append(f"({tb_type}){an}")
        elif kind in ("ref", "callback"):
            params.append(f"{ntype} {an}")
            call.append(f"SDK_G({an})")
        elif kind == "pstr_in":
            params.append(f"{ntype} {an}")
            pre.append(f"    gaddr {g} = sdk_pstr_in(&sdk_fr, {an});\n")
            call.append(g)
        elif kind == "pstr_out":
            params.append(f"{ntype} {an}")
            pre.append(f"    gaddr {g} = sdk_pstr_in(&sdk_fr, {an});\n")
            post.append(f"    sdk_pstr_out({g}, {an});\n")
            call.append(g)
        elif kind == "buffer":
            params.append(f"{ntype} {an}")
            call.append(g)
            # the length expression may use arguments not yet declared in
            # C order: computed after all parameters are known (below)
            pre.append(("buffer", an, extra))
        elif kind == "native_handle":
            # a handle of the program's (host memory): a guest copy for the
            # call, converted as its record says, and copied back when the
            # call may change it
            params.append(f"{ntype} {an}")
            rec = extra["rec"]
            pre.append(f"    gaddr {g} = sdk_{rec}_handle_in((Handle){an});\n")
            if extra.get("inout"):
                post.append(f"    sdk_{rec}_handle_out((Handle){an}, {g});\n")
            else:
                post.append(f"    if ({g})\n        tb_DisposeHandle({g});\n")
            call.append(g)
        elif kind == "refcon":
            params.append(f"{ntype} {an}")
            call.append(f"({tb_type})sdk_refcon_in({an})")
        elif kind == "refcon_ptr":
            params.append(f"{ntype}{an}")
            pre.append(f"    gaddr {g} = {an} ? sdk_alloc(&sdk_fr, 4) : 0;\n    if ({an})\n        wr32({g}, sdk_refcon_in(*{an}));\n")
            post.append(f"    if ({an})\n        *{an} = sdk_refcon_out(rd32({g}));\n")
            call.append(g)
        elif kind == "array":
            # scalars in host order, each written big-endian
            size = gen.type_info(extra["type"]).size
            w = {1: "8", 2: "16", 4: "32"}[size]
            params.append(f"{ntype}{an}")
            pre.append(("array", an, (extra["count"], size, w)))
            call.append(g)
        elif kind == "rec_val":
            params.append(f"{ntype} {an}")
            pre.append(f"    gaddr {g} = sdk_alloc(&sdk_fr, {ntype}_guest_size);\n    put_{ntype}({g}, &{an});\n")
            size = gen.struct_layout(ntype)[1]
            call.append(f"rd32({g})" if size == 4 else f"rd16({g})")
        elif kind == "rec_ptr":
            rec, const = extra
            params.append(f"{ntype}{an}")
            fr = "&sdk_fr, " if rec in sdk.pb_records or rec in sdk.pb_unions else ""
            pre.append(f"    gaddr {g} = {an} ? sdk_alloc(&sdk_fr, {rec}_guest_size) : 0;\n    if ({an})\n        put_{rec}({fr}{g}, {an});\n")
            if not const:
                post.append(f"    if ({an})\n        get_{rec}({g}, {an});\n")
            call.append(g)
        elif kind == "callback_ptr":
            params.append(f"{ntype}{an}")
            pre.append(f"    gaddr {g} = {an} ? sdk_alloc(&sdk_fr, 4) : 0;\n")
            post.append(f"    if ({an})\n        *{an} = ({extra})SDK_N(rd32({g}));\n")
            call.append(g)
        elif kind == "ref_ptr":
            params.append(f"{ntype}{an}")
            pre.append(f"    gaddr {g} = {an} ? sdk_alloc(&sdk_fr, 4) : 0;\n    if ({an})\n        wr32({g}, SDK_G(*{an}));\n")
            post.append(f"    if ({an})\n        *{an} = ({extra})SDK_N(rd32({g}));\n")
            call.append(g)
        elif kind == "scalar_ptr":
            st, size = extra
            w = {1: "8", 2: "16", 4: "32"}[size]
            params.append(f"{ntype}{an}")
            pre.append(f"    gaddr {g} = {an} ? sdk_alloc(&sdk_fr, 4) : 0;\n    if ({an})\n        wr{w}({g}, (uint{w}_t)*{an});\n")
            post.append(f"    if ({an})\n        *{an} = ({st})rd{w}({g});\n")
            call.append(g)
        else:
            raise ValueError(f"{an}: {kind}")
    lines = []
    for p in pre:
        if isinstance(p, tuple) and p[0] == "array":
            _, an, (count, size, w) = p
            lines.append(f"    int n_{an} = {an} && ({count}) > 0 ? (int)({count}) : 0;\n"
                         f"    gaddr g_{an} = {an} ? sdk_alloc(&sdk_fr, (size_t)(n_{an} ? n_{an} : 1) * {size}u) : 0;\n"
                         f"    for (int i = 0; i < n_{an}; i++)\n"
                         f"        wr{w}(g_{an} + (uint32_t)i * {size}u, (uint{w}_t){an}[i]);\n")
        elif isinstance(p, tuple):
            _, an, expr = p
            lines.append(f"    gaddr g_{an} = sdk_buf_in(&sdk_fr, {an}, {expr});\n")
        else:
            lines.append(p)
    ret = fn.get("return")
    rkind = None
    rtype = "void"
    if ret and gen.clean(ret) != "void":
        rkind, rtype = sdk.native_return(ret)
    proto = f"{rtype} {name}({', '.join(params) or 'void'})"
    body = [proto + "\n{\n", "    sdk_frame sdk_fr;\n", f"    sdk_enter(&sdk_fr, \"{name}\");\n"] + lines
    tb_call = f"tb_{name}({', '.join(call)})"
    if rkind is None:
        body.append(f"    {tb_call};\n")
    else:
        body.append(f"    {gen.c_return(sig)} tbres = {tb_call};\n")
    body += post
    body.append("    sdk_leave(&sdk_fr);\n")
    if rkind in ("ref", "callback"):
        body.append(f"    return ({rtype})SDK_N(tbres);\n")
    elif rkind == "scalar":
        body.append(f"    return ({rtype})tbres;\n")
    body.append("}\n\n")
    return proto + ";\n", "".join(body)


# --------------------------------------------------------------------------
# Callbacks: a native for each procedure type, reached through a slot's
# 68k stub (sdk_runtime.c); Pascal arguments off the 68k stack.

def gen_callback(sdk, upp, index):
    fp = None
    for path in sorted(glob.glob(os.path.join(gen.DEFS, "*.yaml"))) + \
            sorted(glob.glob(os.path.join(gen.ROOT, "Generators", "defs", "*.yaml"))):
        with open(path) as f:
            for item in yaml.safe_load(f) or []:
                v = item.get("funptr") if isinstance(item, dict) else None
                if v and v.get("name") == upp:
                    fp = v
    if not fp:
        raise ValueError(f"{upp}: no funptr definition")
    base = upp[:-3] if upp.endswith("UPP") else upp
    procptr = base + "ProcPtr"
    args = fp.get("args") or []
    nparams, pops, pre, post, call = [], [], [], [], []
    for i, a in enumerate(args):
        an = a.get("name") or f"arg{i}"
        kind, ntype, extra = sdk.classify(a["type"], upp, an)
        ti = gen.type_info(a["type"])
        slot = 4 if (ti.ptr or not ti.scalar or ti.size == 4) else 2
        if slot == 4:
            pops.append(f"    uint32_t a_{an} = cpu_pop32(c);\n")
        elif ti.size == 1:
            pops.append(f"    uint32_t a_{an} = (uint32_t)(cpu_pop16(c) >> 8);\n")
        else:
            pops.append(f"    uint32_t a_{an} = cpu_pop16(c);\n")
        if kind == "scalar":
            nparams.append(f"{ntype} {an}")
            call.append(f"({ntype})a_{an}")
        elif kind == "refcon":
            nparams.append(f"{ntype} {an}")
            call.append(f"sdk_refcon_out(a_{an})")
        elif kind in ("ref", "callback"):
            nparams.append(f"{ntype} {an}")
            call.append(f"({ntype})SDK_N(a_{an})")
        elif kind == "ref_ptr":
            nparams.append(f"{ntype}{an}")
            pre.append(f"    {extra} n_{an} = a_{an} ? ({extra})SDK_N(rd32(a_{an})) : NULL;\n")
            post.append(f"    if (a_{an})\n        wr32(a_{an}, SDK_G(n_{an}));\n")
            call.append(f"a_{an} ? &n_{an} : NULL")
        elif kind == "rec_ptr":
            rec, const = extra
            nparams.append(f"{ntype}{an}")
            pre.append(f"    {rec} n_{an};\n")
            if rec in sdk.pb_records or rec in sdk.pb_unions:
                # A parameter block (a file filter's): a copy for the native,
                # its name in a string of the native's own; what the native
                # changes in it is not given back.
                path = (sdk.pb_unions[rec]["clear"] + ".") if rec in sdk.pb_unions else ""
                pre.append(f"    Str255 nm_{an};\n    memset(&n_{an}, 0, sizeof n_{an});\n"
                           f"    nm_{an}[0] = 0;\n    n_{an}.{path}ioNamePtr = nm_{an};\n")
                const = True
            pre.append(f"    if (a_{an})\n        get_{rec}(a_{an}, &n_{an});\n")
            if not const:
                post.append(f"    if (a_{an})\n        put_{rec}(a_{an}, &n_{an});\n")
            call.append(f"a_{an} ? &n_{an} : NULL")
        elif kind == "scalar_ptr":
            st, size = extra
            w = {1: "8", 2: "16", 4: "32"}[size]
            nparams.append(f"{ntype}{an}")
            pre.append(f"    {st} n_{an} = a_{an} ? ({st})rd{w}(a_{an}) : 0;\n")
            post.append(f"    if (a_{an})\n        wr{w}(a_{an}, (uint{w}_t)n_{an});\n")
            call.append(f"a_{an} ? &n_{an} : NULL")
        else:
            raise ValueError(f"{upp}.{an}: {kind} in a callback")
    ret = fp.get("return")
    rtype = "void"
    rti = None
    if ret and gen.clean(ret) != "void":
        _, rtype = sdk.native_return(ret)
        rti = gen.type_info(ret)
    h = [f"typedef {rtype} (*{procptr})({', '.join(nparams) or 'void'});\n",
         f"typedef struct Opaque{upp} *{upp};\n",
         f"{upp} New{upp}({procptr} proc);\n",
         f"void Dispose{upp}({upp} upp);\n\n"]
    c = [f"static void cbnative_{upp}(cpu68k *c, uint16_t trapword)\n{{\n",
         "    (void)trapword;\n",
         f"    {procptr} proc = ({procptr})sdk_callback_proc({index}, (int)(c->d[0] & 0xFFFF));\n",
         "    uint32_t ret = cpu_pop32(c);\n"]
    c += list(reversed(pops))
    # (on whichever thread the Toolbox calls it from: a host panel's asks
    # while the machine's thread waits in the call)
    c.append("    sdk_owner saved = sdk_callback_enter();\n")
    c += pre
    cl = f"proc({', '.join(call)})"
    if rti is None:
        c.append(f"    if (proc)\n        {cl};\n")
    else:
        c.append(f"    {rtype} r = proc ? {cl} : 0;\n")
    c += post
    c.append("    sdk_callback_leave(saved);\n")
    if rti is not None:
        if rti.size == 1:
            c.append("    wr16(c->a[7], (uint16_t)((r ? 1u : 0u) << 8));\n" if rtype == "Boolean"
                     else "    wr16(c->a[7], (uint16_t)((uint8_t)r << 8));\n")
        elif rti.size == 2:
            c.append("    wr16(c->a[7], (uint16_t)r);\n")
        else:
            c.append("    wr32(c->a[7], (uint32_t)r);\n")
    c.append("    cpu_push32(c, ret);\n}\n\n")
    c.append(f"{upp} New{upp}({procptr} proc)\n{{\n"
             f"    return ({upp})SDK_N(sdk_callback_new({index}, (void (*)(void))proc));\n}}\n\n")
    c.append(f"void Dispose{upp}({upp} upp)\n{{\n    sdk_callback_dispose({index}, SDK_G(upp));\n}}\n\n")
    return "".join(h), "".join(c), f"cbnative_{upp}"


# --------------------------------------------------------------------------
# The File Manager's parameter block calls: <Name>Sync, <Name>Async and the
# classic <Name>(pb, async).  The block is copied into a guest one, the call
# made synchronously, and the block copied back; an asynchronous call then
# calls its ioCompletion (a host function) before it returns.

PB_CHUNK = 1 << 16  # a read or write goes through a guest buffer this big


def gen_pb_call(sdk, name, how):
    if name not in IMPLEMENTED:
        raise ValueError("no tb_ routine implements it")
    rec = how["rec"]
    member = how.get("member")
    mtypes = {m["name"]: gen.clean(m["type"]) for m in gen.member_list(gen.structs[rec]["members"])} \
        if rec in sdk.pb_unions else {}
    if member:
        mrec, acc = mtypes[member], f"pb->{member}"
    elif rec in sdk.pb_unions:  # converted by its flag; the common part through the first member
        first = sdk.pb_unions[rec]["clear"]
        mrec, acc = mtypes[first], f"pb->{first}"
    else:
        mrec, acc = rec, "(*pb)"
    lay = {n: o for n, o, _ in gen.struct_layout(mrec)[0]}
    size = gen.struct_layout(rec)[1]
    conv = mrec if member else rec
    target = f"&{acc}" if member else "pb"
    misc = how.get("misc")
    buf = how.get("buffer")
    b = [f"static OSErr pb_{name}({rec} *pb, Boolean async)\n{{\n",
         "    if (!pb)\n        return paramErr;\n",
         "    sdk_frame sdk_fr;\n", f"    sdk_enter(&sdk_fr, \"{name}\");\n",
         f"    gaddr g = sdk_alloc(&sdk_fr, {size});\n", f"    gmemset(g, 0, {size});\n",
         f"    put_{conv}(&sdk_fr, g, {target});\n"]
    # ioMisc is the I/O member's (at the same place in all of them); a call
    # that also takes a directory's ID converts the file member and this.
    moff = gen.struct_layout("IOParam")[0]
    moff = {n: o for n, o, _ in moff}["ioMisc"]
    macc = "pb->ioParam" if rec in sdk.pb_unions and "ioMisc" not in lay else acc
    if misc and "ioMisc" in lay and lay["ioMisc"] != moff:
        raise ValueError("ioMisc elsewhere")
    if misc == "int":
        b.append(f"    wr32(g + {moff}u, (uint32_t)(uintptr_t){macc}.ioMisc);\n")
    elif misc == "name":
        b.append(f"    wr32(g + {moff}u, sdk_pstr_in(&sdk_fr, (StringPtr){macc}.ioMisc));\n")
    elif misc == "fsspec":
        b.append(f"    gaddr gs = sdk_alloc(&sdk_fr, FSSpec_guest_size);\n    wr32(g + {moff}u, gs);\n")
    elif misc:
        raise ValueError(f"misc {misc}")
    if buf == "volparms":
        # The volume's parameters: a guest buffer of the Mac's 20 bytes,
        # then the program's host GetVolParmsInfoBuffer made from them.
        bo, ro, ao = lay["ioBuffer"], lay["ioReqCount"], lay["ioActCount"]
        b.append(f"    char *hb = {acc}.ioBuffer;\n"
                 f"    long want = {acc}.ioReqCount > 0 ? {acc}.ioReqCount : 0;\n"
                 f"    gaddr gb = sdk_alloc(&sdk_fr, 20);\n"
                 f"    gmemset(gb, 0, 20);\n"
                 f"    wr32(g + {bo}u, gb);\n    wr32(g + {ro}u, 20);\n"
                 f"    OSErr e = tb_{name}(g, false);\n")
    elif buf:
        # Through a guest buffer a piece at a time: the first piece where
        # the block says, the rest from the mark.
        bo, ro, ao, po = lay["ioBuffer"], lay["ioReqCount"], lay["ioActCount"], lay["ioPosMode"]
        b.append(f"    char *hb = {acc}.ioBuffer;\n"
                 f"    long want = {acc}.ioReqCount > 0 ? {acc}.ioReqCount : 0, done = 0;\n"
                 f"    uint32_t chunk = want < {PB_CHUNK} ? (uint32_t)(want ? want : 1) : {PB_CHUNK}u;\n"
                 f"    gaddr gb = sdk_alloc(&sdk_fr, chunk);\n"
                 f"    OSErr e = noErr;\n"
                 f"    do {{\n"
                 f"        uint32_t n = (uint32_t)(want - done < (long)chunk ? want - done : (long)chunk);\n"
                 f"        wr32(g + {bo}u, gb);\n        wr32(g + {ro}u, n);\n")
        if buf == "write":
            b.append(f"        if (n && hb)\n            gput(gb, hb + done, n);\n")
        b.append(f"        e = tb_{name}(g, false);\n"
                 f"        uint32_t got = rd32(g + {ao}u);\n")
        if buf == "read":
            b.append(f"        if (got && hb)\n            gget(hb + done, gb, got);\n")
        b.append(f"        done += got;\n"
                 f"        if (e || got < n)\n            break;\n"
                 f"        wr16(g + {po}u, (uint16_t)(rd16(g + {po}u) & ~3u)); /* on from the mark */\n"
                 f"        wr32(g + {lay['ioPosOffset']}u, 0);\n"
                 f"    }} while (done < want);\n")
    else:
        b.append(f"    OSErr e = tb_{name}(g, false);\n")
    b.append(f"    get_{conv}(g, {target});\n")
    if buf == "volparms":
        b.append(f"    {acc}.ioBuffer = hb;\n    {acc}.ioReqCount = (SInt32)want;\n"
                 f"    {acc}.ioActCount = e || !hb ? 0 : (SInt32)sdk_volparms_out(hb, want, gb);\n")
    elif buf:
        b.append(f"    {acc}.ioBuffer = hb;\n    {acc}.ioReqCount = (SInt32)want;\n    {acc}.ioActCount = (SInt32)done;\n")
    if misc == "int":
        b.append(f"    {macc}.ioMisc = (Ptr)(intptr_t)(int32_t)rd32(g + {moff}u);\n")
    elif misc == "fsspec":
        b.append(f"    if ({macc}.ioMisc)\n        get_FSSpec(gs, (FSSpec *){macc}.ioMisc);\n")
    b.append(f"    {acc}.ioResult = e;\n    sdk_leave(&sdk_fr);\n"
             f"    if (async && {acc}.ioCompletion)\n        {acc}.ioCompletion(pb);\n"
             "    return e;\n}\n\n")
    ptr = f"{rec} *"
    h = [f"OSErr {name}Sync({ptr}pb);\n", f"OSErr {name}Async({ptr}pb);\n",
         f"OSErr {name}({ptr}pb, Boolean async);\n"]
    b.append(f"OSErr {name}Sync({ptr}pb) {{ return pb_{name}(pb, false); }}\n"
             f"OSErr {name}Async({ptr}pb) {{ return pb_{name}(pb, true); }}\n"
             f"OSErr {name}({ptr}pb, Boolean async) {{ return pb_{name}(pb, async); }}\n\n")
    return "".join(h), "".join(b)


# --------------------------------------------------------------------------
# Accessors

def gen_accessor(sdk, a):
    rec, field = a["field"].split(".")
    layout = {n: (o, ti) for n, o, ti in gen.struct_layout(rec)[0]}
    raw = next(m["type"] for m in gen.member_list(gen.structs[rec]["members"]) if m["name"] == field)
    off, ti = layout[field]
    of = a["of"]
    deref = a.get("deref", False)
    base = [f"    gaddr p = SDK_G(o);\n"]
    if deref:
        base.append("    p = p ? rd32(p) : 0;\n")
    t = gen.clean(raw)
    rec2 = sdk.record_of(t)
    obj = sdk.object_of(t)
    h, c = [], []
    if rec2:
        h.append(f"{rec2} *{a['get']}({of} o, {rec2} *out);\n")
        c.append(f"{rec2} *{a['get']}({of} o, {rec2} *out)\n{{\n" + "".join(base) +
                 f"    if (p && out)\n        get_{rec2}(p + {off}u, out);\n    return out;\n}}\n\n")
        if a.get("set"):
            h.append(f"void {a['set']}({of} o, const {rec2} *v);\n")
            c.append(f"void {a['set']}({of} o, const {rec2} *v)\n{{\n" + "".join(base) +
                     f"    if (p && v)\n        put_{rec2}(p + {off}u, v);\n}}\n\n")
        return "".join(h), "".join(c)
    w = {1: "8", 2: "16", 4: "32"}[ti.size]
    if obj:
        rtype, conv, back = obj, f"({obj})SDK_N(rd32(p + {off}u))", "SDK_G(v)"
    else:
        rtype = sdk.scalar_type(t)
        if not rtype:
            raise ValueError(f"{rec}.{field}: type {raw}")
        conv, back = f"({rtype})rd{w}(p + {off}u)", f"(uint{w}_t)v"
    h.append(f"{rtype} {a['get']}({of} o);\n")
    c.append(f"{rtype} {a['get']}({of} o)\n{{\n" + "".join(base) + f"    return p ? {conv} : 0;\n}}\n\n")
    if a.get("set"):
        h.append(f"void {a['set']}({of} o, {rtype} v);\n")
        c.append(f"void {a['set']}({of} o, {rtype} v)\n{{\n" + "".join(base) +
                 f"    if (p)\n        wr{w}(p + {off}u, {back});\n}}\n\n")
    return "".join(h), "".join(c)


# --------------------------------------------------------------------------

def gen_sdk(genmod):
    global gen
    gen = genmod
    out = os.path.join(gen.ROOT, "Sources", "BlueBoxSDK")
    global IMPLEMENTED
    IMPLEMENTED = gen.implemented_names()
    sdk = SDK(load_spec())
    head = [gen.HEADER.replace("Defs/multiversal", "Defs/multiversal and Generators/defs/sdk.yaml"),
            "/* Included by BlueBoxSDK.h, after the basic types. */\n",
            "#ifndef BLUEBOXSDK_GEN_H\n#define BLUEBOXSDK_GEN_H\n\n"]
    body = [gen.HEADER.replace("Defs/multiversal", "Defs/multiversal and Generators/defs/sdk.yaml"),
            "#include <string.h>\n\n#include \"sdk_internal.h\"\n\n"]

    head.append("/* ---- References to the Toolbox's objects (opaque: guest addresses) ---- */\n\n")
    for names in sdk.object_types:
        head.append(f"typedef struct Opaque{names[0]} *{names[0]};\n")
        for alias in names[1:]:
            head.append(f"typedef {names[0]} {alias};\n")
    head.append("\n/* ---- Records, in host byte order ---- */\n\n")
    rh, rc = gen_records(sdk)
    head.append(rh)
    body.append(rc)

    head.append("/* ---- Procedures the Toolbox calls ---- */\n\n")
    natives = []
    for i, upp in enumerate(sdk.callbacks):
        ch, cc, nat = gen_callback(sdk, upp, i)
        head.append(ch)
        body.append(cc)
        natives.append((upp, nat))
    body.append("const sdk_callback_kind sdk_callback_kinds[] = {\n")
    for upp, nat in natives:
        body.append(f"    {{ \"native {upp}\", {nat} }},\n")
    body.append("};\nconst int sdk_callback_kind_count = %d;\n\n" % len(natives))

    count = 0
    for group, names in sdk.spec["functions"].items():
        head.append(f"/* ---- {group} ---- */\n\n")
        for name in names:
            try:
                p, c = gen_function(sdk, name)
            except (KeyError, ValueError) as e:
                sdk.errors.append(f"{name}: {e}")
                continue
            head.append(p)
            body.append(c)
            count += 1
        head.append("\n")

    pbc = sdk.spec.get("pb_calls") or {}
    if pbc:
        head.append("/* ---- The File Manager's parameter block calls ---- */\n\n")
    for name, how in pbc.items():
        try:
            ph, pc = gen_pb_call(sdk, name, how)
        except (KeyError, ValueError) as e:
            sdk.errors.append(f"{name}: {e}")
            continue
        head.append(ph)
        body.append(pc)
        count += 3
    head.append("\n")

    head.append("/* ---- Accessors ---- */\n\n")
    for a in sdk.spec.get("accessors") or []:
        try:
            ah, ac = gen_accessor(sdk, a)
        except (KeyError, ValueError, StopIteration) as e:
            sdk.errors.append(f"{a.get('get')}: {e}")
            continue
        head.append(ah)
        body.append(ac)
    head.append("\n#endif\n")

    if sdk.errors:
        raise SystemExit("sdk.yaml: cannot marshal:\n  " + "\n  ".join(sdk.errors))
    # The hand records' guest layouts, for their converters (sdk_nav.c).
    lay = [gen.HEADER.replace("Defs/multiversal", "Defs/multiversal and Generators/defs/sdk.yaml"),
           "#ifndef SDK_LAYOUTS_GEN_H\n#define SDK_LAYOUTS_GEN_H\n\n"]
    for rec in sdk.hand_records:
        fields, size = gen.struct_layout(rec)[:2]
        lay.append(f"/* {rec} */\nenum {{\n    {rec}_g_size = {size},\n")
        lay += [f"    {rec}_g_{n} = {o},\n" for n, o, _ in fields]
        lay.append("};\n\n")
    lay.append("#endif\n")
    gen.write(os.path.join(out, "sdk_layouts_gen.h"), "".join(lay))
    gen.write(os.path.join(out, "include", "BlueBoxSDK_gen.h"), "".join(head))
    gen.write(os.path.join(out, "sdk_gen.c"), "".join(body))
    return count
