#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""List every native function the game's managed assemblies import (P/Invoke).

Reads the ECMA-335 metadata of each .dll in a directory (by default the game's
Bin/Hearthstone_Data/Managed) and prints JSON with:

  imports    one entry per ImplMap row: assembly, native module name, entry
             point, managed method, P/Invoke flags and the decoded managed
             signature (with parameter names, [In]/[Out] and marshalling)
  libraries  the same imports grouped by native module name
  valuetypes every enum or struct used by value in an import signature,
             resolved across all assemblies in the directory (enum underlying
             type, struct fields and explicit layout)

Pure standard library; no third-party packages. The metadata layout follows
ECMA-335 6th edition, partition II, chapters 22-24.

Usage: list_native_imports.py [MANAGED_DIR] [--assembly NAME ...]
"""

import argparse
import glob
import json
import os
import struct
import sys

# --------------------------------------------------------------------------
# Table schema (ECMA-335 II.22). Column kinds:
#   u1/u2/u4      fixed-size integers
#   str/guid/blob heap indexes
#   t:<id>        simple index into table <id>
#   c:<name>      coded index
# --------------------------------------------------------------------------

T_MODULE, T_TYPEREF, T_TYPEDEF, T_FIELDPTR, T_FIELD, T_METHODPTR, T_METHOD = 0, 1, 2, 3, 4, 5, 6
T_PARAMPTR, T_PARAM, T_FIELDMARSHAL, T_CLASSLAYOUT, T_MODULEREF = 7, 8, 0x0D, 0x0F, 0x1A
T_TYPESPEC, T_IMPLMAP, T_ASSEMBLY, T_NESTEDCLASS = 0x1B, 0x1C, 0x20, 0x29

SCHEMA = {
    0x00: [("Generation", "u2"), ("Name", "str"), ("Mvid", "guid"), ("EncId", "guid"), ("EncBaseId", "guid")],
    0x01: [("ResolutionScope", "c:ResolutionScope"), ("TypeName", "str"), ("TypeNamespace", "str")],
    0x02: [("Flags", "u4"), ("TypeName", "str"), ("TypeNamespace", "str"), ("Extends", "c:TypeDefOrRef"),
           ("FieldList", "t:4"), ("MethodList", "t:6")],
    0x03: [("Field", "t:4")],
    0x04: [("Flags", "u2"), ("Name", "str"), ("Signature", "blob")],
    0x05: [("Method", "t:6")],
    0x06: [("RVA", "u4"), ("ImplFlags", "u2"), ("Flags", "u2"), ("Name", "str"), ("Signature", "blob"),
           ("ParamList", "t:8")],
    0x07: [("Param", "t:8")],
    0x08: [("Flags", "u2"), ("Sequence", "u2"), ("Name", "str")],
    0x09: [("Class", "t:2"), ("Interface", "c:TypeDefOrRef")],
    0x0A: [("Class", "c:MemberRefParent"), ("Name", "str"), ("Signature", "blob")],
    0x0B: [("Type", "u2"), ("Parent", "c:HasConstant"), ("Value", "blob")],
    0x0C: [("Parent", "c:HasCustomAttribute"), ("Type", "c:CustomAttributeType"), ("Value", "blob")],
    0x0D: [("Parent", "c:HasFieldMarshal"), ("NativeType", "blob")],
    0x0E: [("Action", "u2"), ("Parent", "c:HasDeclSecurity"), ("PermissionSet", "blob")],
    0x0F: [("PackingSize", "u2"), ("ClassSize", "u4"), ("Parent", "t:2")],
    0x10: [("Offset", "u4"), ("Field", "t:4")],
    0x11: [("Signature", "blob")],
    0x12: [("Parent", "t:2"), ("EventList", "t:20")],
    0x13: [("Event", "t:20")],
    0x14: [("EventFlags", "u2"), ("Name", "str"), ("EventType", "c:TypeDefOrRef")],
    0x15: [("Parent", "t:2"), ("PropertyList", "t:23")],
    0x16: [("Property", "t:23")],
    0x17: [("Flags", "u2"), ("Name", "str"), ("Type", "blob")],
    0x18: [("Semantics", "u2"), ("Method", "t:6"), ("Association", "c:HasSemantics")],
    0x19: [("Class", "t:2"), ("MethodBody", "c:MethodDefOrRef"), ("MethodDeclaration", "c:MethodDefOrRef")],
    0x1A: [("Name", "str")],
    0x1B: [("Signature", "blob")],
    0x1C: [("MappingFlags", "u2"), ("MemberForwarded", "c:MemberForwarded"), ("ImportName", "str"),
           ("ImportScope", "t:26")],
    0x1D: [("RVA", "u4"), ("Field", "t:4")],
    0x1E: [("Token", "u4"), ("FuncCode", "u4")],
    0x1F: [("Token", "u4")],
    0x20: [("HashAlgId", "u4"), ("Major", "u2"), ("Minor", "u2"), ("Build", "u2"), ("Revision", "u2"),
           ("Flags", "u4"), ("PublicKey", "blob"), ("Name", "str"), ("Culture", "str")],
    0x21: [("Processor", "u4")],
    0x22: [("OSPlatformId", "u4"), ("OSMajor", "u4"), ("OSMinor", "u4")],
    0x23: [("Major", "u2"), ("Minor", "u2"), ("Build", "u2"), ("Revision", "u2"), ("Flags", "u4"),
           ("PublicKeyOrToken", "blob"), ("Name", "str"), ("Culture", "str"), ("HashValue", "blob")],
    0x24: [("Processor", "u4"), ("AssemblyRef", "t:35")],
    0x25: [("OSPlatformId", "u4"), ("OSMajor", "u4"), ("OSMinor", "u4"), ("AssemblyRef", "t:35")],
    0x26: [("Flags", "u4"), ("Name", "str"), ("HashValue", "blob")],
    0x27: [("Flags", "u4"), ("TypeDefId", "u4"), ("TypeName", "str"), ("TypeNamespace", "str"),
           ("Implementation", "c:Implementation")],
    0x28: [("Offset", "u4"), ("Flags", "u4"), ("Name", "str"), ("Implementation", "c:Implementation")],
    0x29: [("NestedClass", "t:2"), ("EnclosingClass", "t:2")],
    0x2A: [("Number", "u2"), ("Flags", "u2"), ("Owner", "c:TypeOrMethodDef"), ("Name", "str")],
    0x2B: [("Method", "c:MethodDefOrRef"), ("Instantiation", "blob")],
    0x2C: [("Owner", "t:42"), ("Constraint", "c:TypeDefOrRef")],
}

# Coded index tag tables (ECMA-335 II.24.2.6). None marks an unused tag.
CODED = {
    "TypeDefOrRef": [0x02, 0x01, 0x1B],
    "HasConstant": [0x04, 0x08, 0x17],
    "HasCustomAttribute": [0x06, 0x04, 0x01, 0x02, 0x08, 0x09, 0x0A, 0x00, 0x0E, 0x17, 0x14, 0x11, 0x1A,
                           0x1B, 0x20, 0x23, 0x26, 0x27, 0x28, 0x2A, 0x2C, 0x2B],
    "HasFieldMarshal": [0x04, 0x08],
    "HasDeclSecurity": [0x02, 0x06, 0x20],
    "MemberRefParent": [0x02, 0x01, 0x1A, 0x06, 0x1B],
    "HasSemantics": [0x14, 0x17],
    "MethodDefOrRef": [0x06, 0x0A],
    "MemberForwarded": [0x04, 0x06],
    "Implementation": [0x26, 0x23, 0x27],
    "CustomAttributeType": [None, None, 0x06, 0x0A, None],
    "ResolutionScope": [0x00, 0x1A, 0x23, 0x01],
    "TypeOrMethodDef": [0x02, 0x06],
}

ELEMENT = {0x01: "void", 0x02: "bool", 0x03: "char", 0x04: "sbyte", 0x05: "byte", 0x06: "short",
           0x07: "ushort", 0x08: "int", 0x09: "uint", 0x0A: "long", 0x0B: "ulong", 0x0C: "float",
           0x0D: "double", 0x0E: "string", 0x16: "TypedReference", 0x18: "IntPtr", 0x19: "UIntPtr",
           0x1C: "object"}

NATIVE = {0x02: "Bool", 0x03: "I1", 0x04: "U1", 0x05: "I2", 0x06: "U2", 0x07: "I4", 0x08: "U4",
          0x09: "I8", 0x0A: "U8", 0x0B: "R4", 0x0C: "R8", 0x0F: "Currency", 0x13: "BStr", 0x14: "LPStr",
          0x15: "LPWStr", 0x16: "LPTStr", 0x17: "ByValTStr", 0x19: "IUnknown", 0x1A: "IDispatch",
          0x1B: "Struct", 0x1C: "Interface", 0x1D: "SafeArray", 0x1E: "ByValArray", 0x1F: "SysInt",
          0x20: "SysUInt", 0x22: "VBByRefStr", 0x23: "AnsiBStr", 0x24: "TBStr", 0x25: "VariantBool",
          0x26: "FunctionPtr", 0x28: "AsAny", 0x2A: "LPArray", 0x2B: "LPStruct", 0x2C: "CustomMarshaler",
          0x2D: "Error", 0x2E: "IInspectable", 0x2F: "HString", 0x30: "LPUTF8Str"}

CHARSET = {0x0: "NotSpec", 0x2: "Ansi", 0x4: "Unicode", 0x6: "Auto"}
CALLCONV = {0x100: "Winapi", 0x200: "Cdecl", 0x300: "StdCall", 0x400: "ThisCall", 0x500: "FastCall"}


class MetadataError(Exception):
    pass


def compressed_uint(data, pos):
    """Decode an ECMA-335 compressed unsigned integer (II.23.2)."""
    b0 = data[pos]
    if b0 & 0x80 == 0:
        return b0, pos + 1
    if b0 & 0xC0 == 0x80:
        return ((b0 & 0x3F) << 8) | data[pos + 1], pos + 2
    if b0 & 0xE0 == 0xC0:
        return ((b0 & 0x1F) << 24) | (data[pos + 1] << 16) | (data[pos + 2] << 8) | data[pos + 3], pos + 4
    raise MetadataError("invalid compressed integer lead byte 0x%02x" % b0)


class Assembly:
    """One managed PE file with its metadata tables decoded into dicts."""

    def __init__(self, path):
        self.path = path
        self.file = os.path.basename(path)
        with open(path, "rb") as f:
            self.data = f.read()
        self._parse_pe()
        self._parse_metadata()

    # --- PE / CLI header ---------------------------------------------------
    def _parse_pe(self):
        d = self.data
        if d[:2] != b"MZ":
            raise MetadataError("not a PE file")
        pe = struct.unpack_from("<I", d, 0x3C)[0]
        if d[pe:pe + 4] != b"PE\0\0":
            raise MetadataError("missing PE signature")
        nsec = struct.unpack_from("<H", d, pe + 6)[0]
        opt_size = struct.unpack_from("<H", d, pe + 20)[0]
        opt = pe + 24
        magic = struct.unpack_from("<H", d, opt)[0]
        dd = opt + (96 if magic == 0x10B else 112)
        cli_rva, cli_size = struct.unpack_from("<II", d, dd + 14 * 8)
        if cli_rva == 0:
            raise MetadataError("no CLI header (native PE)")
        self.sections = []
        sec = opt + opt_size
        for i in range(nsec):
            vsize, va, rsize, raw = struct.unpack_from("<IIII", d, sec + i * 40 + 8)
            self.sections.append((va, max(vsize, rsize), raw))
        cli = self.rva(cli_rva)
        md_rva, md_size = struct.unpack_from("<II", d, cli + 8)
        self.md = self.rva(md_rva)
        self.md_size = md_size

    def rva(self, rva):
        for va, size, raw in self.sections:
            if va <= rva < va + size:
                return rva - va + raw
        raise MetadataError("RVA 0x%x outside every section" % rva)

    # --- metadata root and streams -----------------------------------------
    def _parse_metadata(self):
        d, base = self.data, self.md
        if struct.unpack_from("<I", d, base)[0] != 0x424A5342:
            raise MetadataError("bad metadata signature")
        vlen = struct.unpack_from("<I", d, base + 12)[0]
        p = base + 16 + vlen
        nstreams = struct.unpack_from("<H", d, p + 2)[0]
        p += 4
        self.streams = {}
        for _ in range(nstreams):
            off, size = struct.unpack_from("<II", d, p)
            p += 8
            end = d.index(b"\0", p)
            name = d[p:end].decode("ascii")
            p = (end + 4) & ~3
            # The first stream of a given name wins, as in the CLR loader.
            self.streams.setdefault(name, (base + off, size))
        tables = self.streams.get("#~") or self.streams.get("#-")
        if not tables:
            raise MetadataError("no metadata table stream")
        self._parse_tables(*tables)

    def _parse_tables(self, off, size):
        d = self.data
        heap_sizes = d[off + 6]
        valid = struct.unpack_from("<Q", d, off + 8)[0]
        p = off + 24
        self.rows = [0] * 64
        for i in range(64):
            if valid >> i & 1:
                self.rows[i] = struct.unpack_from("<I", d, p)[0]
                p += 4
        if heap_sizes & 0x40:  # extra data (seen in some obfuscated files)
            p += 4
        str_size = 4 if heap_sizes & 1 else 2
        guid_size = 4 if heap_sizes & 2 else 2
        blob_size = 4 if heap_sizes & 4 else 2

        def coded_size(name):
            tags = CODED[name]
            bits = (len(tags) - 1).bit_length()
            limit = 1 << (16 - bits)
            return 2 if all(t is None or self.rows[t] < limit for t in tags) else 4

        def col_size(kind):
            if kind in ("u1", "u2", "u4"):
                return int(kind[1])
            if kind == "str":
                return str_size
            if kind == "guid":
                return guid_size
            if kind == "blob":
                return blob_size
            if kind.startswith("t:"):
                return 2 if self.rows[int(kind[2:])] < 0x10000 else 4
            return coded_size(kind[2:])

        self.tables = {}
        for tid in range(64):
            if not self.rows[tid]:
                continue
            if tid not in SCHEMA:
                raise MetadataError("table 0x%02x present but unknown" % tid)
            cols = [(n, k, col_size(k)) for n, k in SCHEMA[tid]]
            rsize = sum(c[2] for c in cols)
            rows = []
            for r in range(self.rows[tid]):
                q = p + r * rsize
                row = {}
                for name, kind, cs in cols:
                    v = int.from_bytes(d[q:q + cs], "little")
                    q += cs
                    if kind.startswith("c:"):
                        tags = CODED[kind[2:]]
                        bits = (len(tags) - 1).bit_length()
                        tag = v & ((1 << bits) - 1)
                        v = (tags[tag] if tag < len(tags) else None, v >> bits)
                    row[name] = v
                rows.append(row)
            self.tables[tid] = rows
            p += rsize * self.rows[tid]

    # --- heaps --------------------------------------------------------------
    def string(self, idx):
        off, _ = self.streams["#Strings"]
        start = off + idx
        return self.data[start:self.data.index(b"\0", start)].decode("utf-8", "replace")

    def blob(self, idx):
        off, size = self.streams["#Blob"]
        length, p = compressed_uint(self.data, off + idx)
        return self.data[p:p + length]

    def row(self, tid, idx):
        """1-based row lookup; returns None for a null or out-of-range index."""
        rows = self.tables.get(tid, [])
        return rows[idx - 1] if 0 < idx <= len(rows) else None

    # --- names --------------------------------------------------------------
    def typedef_name(self, idx):
        t = self.row(T_TYPEDEF, idx)
        if t is None:
            return "?"
        # Some types in the game's assemblies have an empty name; keep them
        # unique and readable by naming them after their metadata token.
        name = self.string(t["TypeName"]) or "<unnamed 0x%08x>" % (0x02000000 | idx)
        ns = self.string(t["TypeNamespace"])
        enclosing = self.nesting.get(idx)
        if enclosing:
            return self.typedef_name(enclosing) + "/" + name
        return ns + "." + name if ns else name

    def typeref_name(self, idx):
        t = self.row(T_TYPEREF, idx)
        if t is None:
            return "?"
        name = self.string(t["TypeName"])
        ns = self.string(t["TypeNamespace"])
        scope_tab, scope_idx = t["ResolutionScope"]
        if scope_tab == T_TYPEREF and scope_idx:
            return self.typeref_name(scope_idx) + "/" + name
        return ns + "." + name if ns else name

    def tdor_name(self, tab, idx):
        if tab == T_TYPEDEF:
            return self.typedef_name(idx)
        if tab == T_TYPEREF:
            return self.typeref_name(idx)
        if tab == T_TYPESPEC:
            spec = self.row(T_TYPESPEC, idx)
            if spec:
                try:
                    return self.decode_type(self.blob(spec["Signature"]), 0)[0]["name"]
                except (MetadataError, IndexError):
                    return "?typespec"
        return "?"

    def index(self):
        """Build the lookups the import listing needs."""
        self.nesting = {r["NestedClass"]: r["EnclosingClass"] for r in self.tables.get(T_NESTEDCLASS, [])}
        types = self.tables.get(T_TYPEDEF, [])
        methods = self.rows[T_METHOD]
        self.method_owner = {}
        for i, t in enumerate(types):
            first = t["MethodList"]
            last = types[i + 1]["MethodList"] if i + 1 < len(types) else methods + 1
            for m in range(first, last):
                self.method_owner[m] = i + 1
        self.marshal = {}
        for r in self.tables.get(T_FIELDMARSHAL, []):
            self.marshal[r["Parent"]] = self.blob(r["NativeType"])
        self.layout = {r["Parent"]: r for r in self.tables.get(T_CLASSLAYOUT, [])}
        mr = self.tables.get(T_MODULEREF, [])
        self.modulerefs = [self.string(r["Name"]) for r in mr]

    # --- signatures ---------------------------------------------------------
    def decode_type(self, sig, p):
        """Decode one Type at sig[p]; returns ({name, kind, ref?}, new_pos)."""
        et = sig[p]
        p += 1
        if et in ELEMENT:
            return {"name": ELEMENT[et], "kind": "primitive"}, p
        if et in (0x0F, 0x10):  # PTR, BYREF
            inner, p = self.decode_type(sig, p)
            suffix = "*" if et == 0x0F else "&"
            return {"name": inner["name"] + suffix, "kind": "pointer" if et == 0x0F else "byref",
                    "element": inner}, p
        if et in (0x11, 0x12):  # VALUETYPE, CLASS
            coded, p = compressed_uint(sig, p)
            tab = [T_TYPEDEF, T_TYPEREF, T_TYPESPEC][coded & 3] if coded & 3 < 3 else None
            name = self.tdor_name(tab, coded >> 2)
            return {"name": name, "kind": "valuetype" if et == 0x11 else "class"}, p
        if et in (0x13, 0x1E):  # VAR, MVAR
            n, p = compressed_uint(sig, p)
            return {"name": ("!" if et == 0x13 else "!!") + str(n), "kind": "generic"}, p
        if et == 0x1D:  # SZARRAY
            inner, p = self.decode_type(sig, p)
            return {"name": inner["name"] + "[]", "kind": "array", "element": inner}, p
        if et == 0x14:  # ARRAY
            inner, p = self.decode_type(sig, p)
            rank, p = compressed_uint(sig, p)
            nsizes, p = compressed_uint(sig, p)
            for _ in range(nsizes):
                _, p = compressed_uint(sig, p)
            nlo, p = compressed_uint(sig, p)
            for _ in range(nlo):
                _, p = compressed_uint(sig, p)
            return {"name": inner["name"] + "[" + "," * (rank - 1) + "]", "kind": "array", "element": inner}, p
        if et == 0x15:  # GENERICINST
            base, p = self.decode_type(sig, p)
            n, p = compressed_uint(sig, p)
            args = []
            for _ in range(n):
                a, p = self.decode_type(sig, p)
                args.append(a["name"])
            return {"name": base["name"] + "<" + ",".join(args) + ">", "kind": base["kind"]}, p
        if et == 0x1B:  # FNPTR
            _, p = self.decode_method_sig(sig, p)
            return {"name": "fnptr", "kind": "fnptr"}, p
        if et in (0x1F, 0x20):  # CMOD_REQD, CMOD_OPT: skip the modifier
            _, p = compressed_uint(sig, p)
            return self.decode_type(sig, p)
        if et == 0x45:  # PINNED
            return self.decode_type(sig, p)
        raise MetadataError("unknown element type 0x%02x" % et)

    def decode_method_sig(self, sig, p=0):
        conv = sig[p]
        p += 1
        if conv & 0x10:
            _, p = compressed_uint(sig, p)
        count, p = compressed_uint(sig, p)
        ret, p = self.decode_type(sig, p)
        params = []
        for _ in range(count):
            if sig[p] == 0x41:  # SENTINEL
                p += 1
            t, p = self.decode_type(sig, p)
            params.append(t)
        return {"has_this": bool(conv & 0x20), "return": ret, "params": params}, p


def native_type(blob):
    if not blob:
        return None
    code = blob[0]
    out = {"native": NATIVE.get(code, "0x%02x" % code)}
    try:
        if code == 0x2A and len(blob) > 1:  # LPArray: element type, optional size param / size
            out["element"] = NATIVE.get(blob[1], "0x%02x" % blob[1])
            p = 2
            if p < len(blob):
                out["size_param_index"], p = compressed_uint(blob, p)
            if p < len(blob):
                out["size_const"], p = compressed_uint(blob, p)
        elif code in (0x1E, 0x17) and len(blob) > 1:  # ByValArray / ByValTStr
            out["size_const"], p = compressed_uint(blob, 1)
            if code == 0x1E and p < len(blob):
                out["element"] = NATIVE.get(blob[p], "0x%02x" % blob[p])
    except (IndexError, MetadataError):
        out["raw"] = blob.hex()
    return out


def describe_import(asm, row):
    tab, midx = row["MemberForwarded"]
    flags = row["MappingFlags"]
    module = asm.modulerefs[row["ImportScope"] - 1] if 0 < row["ImportScope"] <= len(asm.modulerefs) else None
    entry = {
        "assembly": asm.file,
        "module": module,
        "entry_point": asm.string(row["ImportName"]),
        "flags": {
            "no_mangle": bool(flags & 0x1),
            "charset": CHARSET[flags & 0x6],
            "set_last_error": bool(flags & 0x40),
            "callconv": CALLCONV.get(flags & 0x700, "0x%x" % (flags & 0x700)),
        },
    }
    if tab != T_METHOD:
        entry["managed"] = {"forwarded_table": tab, "row": midx}
        return entry
    m = asm.row(T_METHOD, midx)
    owner = asm.method_owner.get(midx)
    entry["managed"] = {
        "type": asm.typedef_name(owner) if owner else None,
        "method": asm.string(m["Name"]),
        "token": "0x%08x" % (0x06000000 | midx),
        "preserve_sig": bool(m["ImplFlags"] & 0x80),
    }
    # Parameter rows of this method: ParamList up to the next method's ParamList.
    methods = asm.tables[T_METHOD]
    first = m["ParamList"]
    last = methods[midx]["ParamList"] if midx < len(methods) else asm.rows[T_PARAM] + 1
    prow = {}
    for pi in range(first, last):
        pr = asm.row(T_PARAM, pi)
        if pr is not None:
            prow[pr["Sequence"]] = (pi, pr)
    try:
        sig, _ = asm.decode_method_sig(asm.blob(m["Signature"]))
    except (MetadataError, IndexError) as e:
        entry["signature_error"] = str(e)
        return entry

    def param_info(seq, t):
        info = {"type": t["name"], "kind": t["kind"]}
        if seq in prow:
            pi, pr = prow[seq]
            if seq:
                info["name"] = asm.string(pr["Name"])
            if pr["Flags"] & 0x1:
                info["in"] = True
            if pr["Flags"] & 0x2:
                info["out"] = True
            nt = asm.marshal.get((T_PARAM, pi))
            if nt is not None:
                info["marshal"] = native_type(nt)
        return info

    entry["signature"] = {
        "return": param_info(0, sig["return"]),
        "params": [param_info(i + 1, t) for i, t in enumerate(sig["params"])],
    }
    return entry


def valuetype_names(imports):
    names = set()

    def walk(t):
        if t.get("kind") == "valuetype":
            names.add(t["type"])

    for imp in imports:
        sig = imp.get("signature")
        if not sig:
            continue
        walk(sig["return"])
        for p in sig["params"]:
            walk(p)
            # by-ref and pointer element types
            base = p["type"].rstrip("&*")
            if base != p["type"] and base not in ELEMENT.values():
                names.add(base)
    return names


def describe_valuetypes(assemblies, wanted):
    """Resolve enums and structs by full name across all assemblies."""
    out = {}
    for asm in assemblies:
        for i, t in enumerate(asm.tables.get(T_TYPEDEF, [])):
            idx = i + 1
            full = asm.typedef_name(idx)
            if full not in wanted or full in out:
                continue
            base_tab, base_idx = t["Extends"]
            base = asm.tdor_name(base_tab, base_idx) if base_idx else None
            types = asm.tables[T_TYPEDEF]
            ffirst = t["FieldList"]
            flast = types[idx]["FieldList"] if idx < len(types) else asm.rows[T_FIELD] + 1
            fields = []
            for fi in range(ffirst, flast):
                f = asm.row(T_FIELD, fi)
                if f is None or f["Flags"] & 0x10:  # static
                    continue
                try:
                    sig = asm.blob(f["Signature"])
                    ftype, _ = asm.decode_type(sig, 1)
                    fname = ftype["name"]
                except (MetadataError, IndexError):
                    fname = "?"
                fd = {"name": asm.string(f["Name"]), "type": fname}
                nt = asm.marshal.get((T_FIELD, fi))
                if nt is not None:
                    fd["marshal"] = native_type(nt)
                fields.append(fd)
            if base == "System.Enum":
                underlying = next((f["type"] for f in fields if f["name"] == "value__"), None)
                out[full] = {"kind": "enum", "underlying": underlying, "assembly": asm.file}
            else:
                layout = {0x0: "Auto", 0x8: "Sequential", 0x10: "Explicit"}.get(t["Flags"] & 0x18, "?")
                d = {"kind": "struct", "layout": layout, "fields": fields, "assembly": asm.file}
                cl = asm.layout.get(idx)
                if cl:
                    d["pack"] = cl["PackingSize"]
                    d["size"] = cl["ClassSize"]
                out[full] = d
    for name in wanted:
        out.setdefault(name, {"kind": "unresolved"})
    return dict(sorted(out.items()))


def main():
    here = os.path.dirname(os.path.abspath(__file__))
    default = os.path.join(here, "..", "reference", "game", "Bin", "Hearthstone_Data", "Managed")
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("managed_dir", nargs="?", default=default)
    ap.add_argument("--assembly", action="append", help="only list imports of this file name")
    args = ap.parse_args()

    assemblies, errors = [], []
    for path in sorted(glob.glob(os.path.join(args.managed_dir, "*.dll"))):
        try:
            a = Assembly(path)
            a.index()
            assemblies.append(a)
        except (MetadataError, struct.error, IndexError, ValueError) as e:
            errors.append({"assembly": os.path.basename(path), "error": str(e)})

    imports = []
    for a in assemblies:
        if args.assembly and a.file not in args.assembly:
            continue
        for row in a.tables.get(T_IMPLMAP, []):
            imports.append(describe_import(a, row))

    libraries = {}
    for imp in imports:
        lib = libraries.setdefault(imp["module"], {"assemblies": [], "functions": []})
        if imp["assembly"] not in lib["assemblies"]:
            lib["assemblies"].append(imp["assembly"])
        if imp["entry_point"] not in lib["functions"]:
            lib["functions"].append(imp["entry_point"])
    for lib in libraries.values():
        lib["functions"].sort()

    result = {
        "managed_dir": os.path.abspath(args.managed_dir),
        "assemblies_read": len(assemblies),
        "errors": errors,
        "import_count": len(imports),
        "libraries": dict(sorted(libraries.items(), key=lambda kv: str(kv[0]))),
        "imports": imports,
        "valuetypes": describe_valuetypes(assemblies, valuetype_names(imports)),
    }
    json.dump(result, sys.stdout, indent=1)
    sys.stdout.write("\n")


if __name__ == "__main__":
    main()
