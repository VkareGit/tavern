#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Unit tests of stubs/stubgen.py: type mapping, defaults, stored fields, classification, diff, install."""

import copy
import json
import sys
import tempfile
import unittest
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parent))

import stubgen  # noqa: E402

SNAPSHOT = HERE.parent / "imports" / "current.json"
CF_PATH = "/System/Library/Frameworks/CoreFoundation.framework/CoreFoundation"


def prim(name, **extra):
    return {"type": name, "kind": "primitive", **extra}


def imp(module, entry, ret, params=(), assembly="Test.dll", owner="Test.Native", charset="NotSpec"):
    return {
        "assembly": assembly, "module": module, "entry_point": entry,
        "flags": {"no_mangle": False, "charset": charset, "set_last_error": False, "callconv": "Winapi"},
        "managed": {"type": owner, "method": entry, "token": "0x06000001", "preserve_sig": True},
        "signature": {"return": ret, "params": [dict(p, name=f"p{i}") for i, p in enumerate(params)]},
    }


def listing(imports, valuetypes=None):
    return {"managed_dir": "x", "assemblies_read": 1, "errors": [], "import_count": len(imports),
            "libraries": {}, "imports": imports, "valuetypes": valuetypes or {}}


def write_json(directory, name, data):
    path = Path(directory) / name
    path.write_text(json.dumps(data), encoding="utf-8")
    return path


class TypeMapping(unittest.TestCase):
    def setUp(self):
        self.mapper = stubgen.TypeMapper({
            "E.Small": {"kind": "enum", "underlying": "byte", "assembly": "a"},
            "S.Range": {"kind": "struct", "layout": "Sequential", "assembly": "a",
                        "fields": [{"name": "Location", "type": "IntPtr"}, {"name": "Length", "type": "IntPtr"}]},
            "S.Odd": {"kind": "struct", "layout": "Explicit", "assembly": "a", "fields": []},
        })

    def text(self, entry, charset="NotSpec"):
        return self.mapper.map(entry, charset).text

    def test_primitives(self):
        self.assertEqual(self.text(prim("bool")), "int32_t")  # Win32 BOOL
        self.assertEqual(self.text(prim("bool", marshal={"native": "I1"})), "int8_t")
        self.assertEqual(self.text(prim("IntPtr")), "intptr_t")
        self.assertEqual(self.text(prim("ulong")), "uint64_t")
        self.assertEqual(self.text(prim("double")), "double")
        self.assertEqual(self.text(prim("string")), "char *")
        self.assertEqual(self.text(prim("string", marshal={"native": "LPWStr"})), "uint16_t *")
        self.assertEqual(self.text(prim("string"), charset="Unicode"), "uint16_t *")

    def test_value_types(self):
        self.assertEqual(self.text({"type": "E.Small", "kind": "valuetype"}), "uint8_t")
        self.assertEqual(self.text({"type": "System.Runtime.InteropServices.HandleRef", "kind": "valuetype"}),
                         "void *")
        self.assertEqual(self.text({"type": "S.Range", "kind": "valuetype"}), "vt_S_Range")
        self.assertIn("intptr_t f_Location;", self.mapper.structs["S.Range"])
        with self.assertRaises(stubgen.TableError):
            self.text({"type": "S.Odd", "kind": "valuetype"})
        with self.assertRaises(stubgen.TableError):
            self.text({"type": "S.Unknown", "kind": "valuetype"})

    def test_byref_out_pointee(self):
        out_int = self.mapper.map({"type": "int&", "kind": "byref", "out": True}, "NotSpec")
        self.assertEqual((out_int.text, out_int.pointee.text), ("void *", "int32_t"))
        out_bool = self.mapper.map({"type": "bool&", "kind": "byref", "out": True}, "NotSpec")
        self.assertEqual(out_bool.pointee.text, "int32_t")
        out_struct = self.mapper.map({"type": "S.Range&", "kind": "byref", "out": True}, "NotSpec")
        self.assertIsNone(out_struct.pointee)  # structs are never zeroed through a guess
        self.assertEqual(self.text({"type": "Some.Delegate", "kind": "class"}), "void *")

    def test_merge_overload_returns(self):
        merge = stubgen.merge_returns
        void, ptr = stubgen.CType("void", "void"), stubgen.CType("pointer", "void *")
        u32, iptr = stubgen.CType("int", "uint32_t"), stubgen.CType("int", "intptr_t")
        self.assertEqual(merge("f", [void, ptr]).text, "void *")
        self.assertEqual(merge("f", [u32, iptr]).text, "int64_t")
        self.assertEqual(merge("f", [void, void]).text, "void")
        with self.assertRaises(stubgen.TableError):
            merge("f", [stubgen.CType("struct", "vt_A", "A"), stubgen.CType("struct", "vt_B", "B")])


class Generate(unittest.TestCase):
    def generate(self, imports, valuetypes=None):
        with tempfile.TemporaryDirectory() as directory:
            path = write_json(directory, "imports.json", listing(imports, valuetypes))
            manifest = stubgen.generate(path, Path(directory) / "out")
            sources = {p.name: p.read_text() for p in (Path(directory) / "out" / "src").glob("*.c")}
            dllmap = (Path(directory) / "out" / "dllmap.xml").read_text()
        return manifest, sources, dllmap

    def test_unknown_function_gets_default_and_warning(self):
        manifest, sources, dllmap = self.generate([
            imp(CF_PATH, "CFRelease", prim("void"), [prim("IntPtr")]),
            imp(CF_PATH, "CFBrandNewFunction", prim("bool"), [{"type": "int&", "kind": "byref", "out": True}]),
        ])
        exports = manifest["libraries"]["CoreFoundation"]["exports"]
        self.assertEqual(exports, {"CFRelease": "table", "CFBrandNewFunction": "default"})
        source = sources["CoreFoundation.c"]
        self.assertIn('__asm__("CFBrandNewFunction")', source)
        self.assertIn("WARNING CoreFoundation: first call of CFBrandNewFunction, which the behaviour table "
                      "does not know; returning false and zeroing its [Out] arguments", source)
        self.assertIn("if (a0) *(int32_t *)a0 = 0;", source)
        self.assertIn('first call of CFRelease (behaviour table)', source)
        self.assertIn(f'<dllmap dll="{CF_PATH}" target="CoreFoundation" os="!windows"/>', dllmap)
        self.assertTrue(any("no longer imported" in w and "CFDataGetBytePtr" in w for w in manifest["warnings"]))

    def test_patched_module_name_maps_to_the_same_stand_in(self):
        manifest, _, dllmap = self.generate([imp("CoreFoundation.so", "CFRelease", prim("void"))])
        self.assertEqual(manifest["libraries"]["CoreFoundation"]["modules"], ["CoreFoundation.so"])
        self.assertIn('<dllmap dll="CoreFoundation.so" target="CoreFoundation" os="!windows"/>', dllmap)

    def test_plain_plugin_name_needs_no_dllmap(self):
        manifest, _, dllmap = self.generate([imp("OSXWindowManagement", "DisableTabBar", prim("void"))])
        self.assertEqual(manifest["libraries"]["OSXWindowManagement"]["dllmap"], [])
        self.assertEqual(dllmap.strip(), "")

    def test_module_classification(self):
        manifest, sources, dllmap = self.generate([
            imp("/System/Library/Frameworks/Metal.framework/Metal", "MTLCreateSystemDefaultDevice", prim("IntPtr")),
            imp("libsomething.so.1", "something", prim("int")),
            imp("libc", "getpid", prim("int")),
        ])
        self.assertIn("Metal", manifest["libraries"])
        self.assertEqual(manifest["libraries"]["Metal"]["how"], "unclassified macOS path")
        self.assertIn('target="Metal"', dllmap)
        self.assertNotIn("something", json.dumps(manifest["libraries"]))
        self.assertEqual(manifest["not_stubbed"]["libsomething.so.1"], "unclassified")
        self.assertIn("libc", manifest["not_stubbed"])
        warnings = "\n".join(manifest["warnings"])
        self.assertIn("Metal.framework", warnings)
        self.assertIn("'libsomething.so.1' is not in the behaviour table and gets no stand-in", warnings)

    def test_struct_return_and_parameter(self):
        valuetypes = {"T.Op": {"kind": "struct", "layout": "Sequential", "assembly": "a",
                               "fields": [{"name": "token", "type": "ulong"}]}}
        manifest, sources, _ = self.generate(
            [imp("UniSdkMacPlugins", "makeOp", {"type": "T.Op", "kind": "valuetype"},
                 [{"type": "T.Op", "kind": "valuetype"}])], valuetypes)
        source = sources["UniSdkMacPlugins.c"]
        self.assertIn("uint64_t f_token;", source)
        self.assertIn("return (vt_T_Op){0};", source)
        self.assertIn("returning a zeroed struct", source)

    def test_stored_listing_is_fully_classified(self):
        """Every module of the stored game listing is classified: --strict passes."""
        with tempfile.TemporaryDirectory() as directory:
            manifest = stubgen.generate(SNAPSHOT, Path(directory))
        self.assertEqual(manifest["warnings"], [])
        data = json.loads(SNAPSHOT.read_text())
        for module, info in data["libraries"].items():
            name, how = stubgen.classify(module, stubgen.load_table())
            self.assertNotIn(how, ("unclassified", "unclassified macOS path"), module)
            if name:
                self.assertEqual(set(info["functions"]), set(manifest["libraries"][name]["exports"]), module)


HANDLE = {"type": "System.Runtime.InteropServices.HandleRef", "kind": "valuetype"}
STORE = "blz_commerce_sdk_plugin"
P = "CSharp_BlizzardfCommerce_"


def accessors(member, value, returned=None):
    """The SWIG setter and getter of one struct member."""
    return [imp(STORE, f"{P}{member}_set___", prim("void"), [HANDLE, value]),
            imp(STORE, f"{P}{member}_get___", returned or value, [HANDLE])]


class StoredFields(unittest.TestCase):
    """SWIG accessor pairs become stored fields (stubgen.py, Field accessors)."""

    def generate(self, imports):
        with tempfile.TemporaryDirectory() as directory:
            path = write_json(directory, "imports.json", listing(imports))
            manifest = stubgen.generate(path, Path(directory) / "out")
            source = (Path(directory) / "out" / "src" / f"{STORE}.c").read_text()
        library = manifest["libraries"][STORE]
        return library["exports"], library.get("stored_fields", {}), source

    def test_pairs_by_name_with_types_from_both_declarations(self):
        exports, storage, source = self.generate(
            accessors("thing_t_count", prim("int")) + accessors("thing_t_name", prim("string"))
            + accessors("thing_t_size", prim("ulong")) + accessors("thing_t_ready", prim("bool"))
            + accessors("thing_t_child", HANDLE, prim("IntPtr")) + accessors("thing_t_ratio", prim("double")))
        fields = storage["fields"]
        kinds = {name[len(P):]: (f["kind"], f["set_type"], f["get_type"]) for name, f in fields.items()}
        self.assertEqual(kinds, {
            "thing_t_count": ("integer", "int32_t", "int32_t"),
            "thing_t_name": ("string", "char *", "char *"),
            "thing_t_size": ("integer", "uint64_t", "uint64_t"),
            "thing_t_ready": ("integer", "int32_t", "int32_t"),  # Win32 BOOL, as Mono marshals it
            "thing_t_child": ("pointer", "void *", "intptr_t"),
            "thing_t_ratio": ("float", "double", "double"),
        })
        self.assertEqual(set(exports.values()), {"field"})
        self.assertEqual(len({f["member"] for f in fields.values()}), 6)
        self.assertIn('#include "stub_fields.h"', source)
        member = fields[P + "thing_t_count"]["member"]
        self.assertIn(f"tavern_field_set_bits((const void *)(uintptr_t)a0, {member}, (uint64_t)a1);", source)
        self.assertIn(f"return (int32_t)tavern_field_get_bits((const void *)(uintptr_t)a0, {member});", source)
        self.assertIn("tavern_field_set_text(", source)
        self.assertIn("return tavern_field_get_text(", source)
        self.assertIn("tavern_double_of_bits(", source)
        self.assertIn(f"first call of {P}thing_t_count_get___ (a stored field, returning what "
                      f"{P}thing_t_count_set___ wrote)", source)

    def test_what_cannot_be_typed_keeps_the_default(self):
        exports, storage, source = self.generate(
            accessors("thing_t_mixed", prim("int"), prim("long"))
            + accessors("thing_t_wide", prim("string", marshal={"native": "LPWStr"}))
            + [imp(STORE, f"{P}CONSTANT_get___", prim("string")),
               imp(STORE, f"{P}thing_t_lonely_set___", prim("void"), [HANDLE, prim("int")]),
               imp(STORE, f"{P}thing_t_extra_set___", prim("void"), [HANDLE, prim("int"), prim("int")]),
               imp(STORE, f"{P}thing_t_extra_get___", prim("int"), [HANDLE])])
        self.assertEqual(storage["fields"], {})
        skipped = storage["skipped"]
        self.assertIn("the setter takes int (int32_t), the getter returns long (int64_t)", skipped[P + "thing_t_mixed"])
        self.assertIn("uint16_t *", skipped[P + "thing_t_wide"])
        self.assertIn("getter without a setter", skipped[P + "CONSTANT_get___"])
        self.assertIn("setter without a getter", skipped[P + "thing_t_lonely_set___"])
        self.assertIn("3 parameter(s), 2 expected", skipped[P + "thing_t_extra"])
        self.assertEqual(set(exports.values()), {"default"})
        self.assertNotIn("stub_fields.h", source)

    def test_overloads_must_agree(self):
        same = accessors("thing_t_count", prim("int"))
        other = [dict(item, assembly="Other.dll") for item in accessors("thing_t_count", prim("uint"))]
        _, storage, _ = self.generate(same + other)
        self.assertIn("overloads declare it differently", storage["skipped"][P + "thing_t_count"])
        twice = [dict(item, assembly="Other.dll") for item in same]
        _, storage, _ = self.generate(same + twice)
        self.assertIn(P + "thing_t_count", storage["fields"])

    def test_constructor_and_destructor_of_a_struct_with_fields(self):
        exports, storage, source = self.generate(
            accessors("thing_t_count", prim("int"))
            + [imp(STORE, f"{P}new_thing_t___", prim("IntPtr")),
               imp(STORE, f"{P}delete_thing_t___", prim("void"), [HANDLE]),
               imp(STORE, f"{P}new_other_t___", prim("IntPtr")),
               imp(STORE, f"{P}new_thingArray___", prim("IntPtr"), [prim("int")])])
        self.assertEqual(storage["objects"], {"new": [f"{P}new_thing_t___"], "delete": [f"{P}delete_thing_t___"]})
        self.assertEqual(exports[f"{P}new_thing_t___"], "object")
        self.assertEqual(exports[f"{P}new_other_t___"], "default")  # no fields of other_t
        self.assertEqual(exports[f"{P}new_thingArray___"], "default")
        self.assertIn("return (intptr_t)tavern_object_new();", source)
        self.assertIn("tavern_object_delete((const void *)(uintptr_t)a0);", source)

    def test_table_entry_wins(self):
        """A getter or setter the behaviour table describes stays the table's."""
        extra = f"""
[library.{STORE}.function.{P}thing_t_count_get___]
source = "test"
prototype = "int32_t {P}thing_t_count_get___(void *object)"
body = "    (void)object;\\n    return 7;"
"""
        with tempfile.TemporaryDirectory() as directory:
            table_path = Path(directory) / "table.toml"
            table_path.write_text(stubgen.TABLE.read_text() + extra)
            path = write_json(directory, "imports.json", listing(accessors("thing_t_count", prim("int"))))
            manifest = stubgen.generate(path, Path(directory) / "out", table_path)
        library = manifest["libraries"][STORE]
        self.assertEqual(library["exports"][f"{P}thing_t_count_get___"], "table")
        self.assertEqual(library["exports"][f"{P}thing_t_count_set___"], "default")
        self.assertIn("in the behaviour table", library["stored_fields"]["skipped"][f"{P}thing_t_count_set___"])

    def test_stored_listing(self):
        """The real listing: every _get___/_set___ is a stored field or skipped with a reason."""
        with tempfile.TemporaryDirectory() as directory:
            manifest = stubgen.generate(SNAPSHOT, Path(directory))
        library = manifest["libraries"][STORE]
        storage = library["stored_fields"]
        accessor_names = {n for n in library["exports"] if n.endswith(("_get___", "_set___"))}
        stored = {n for f in storage["fields"].values() for n in (f["get"], f["set"])}
        skipped = {n for n in storage["skipped"]}
        self.assertEqual(accessor_names - stored, {n for n in accessor_names if n in skipped
                                                   or n[:-len("_get___")] in skipped})
        self.assertGreater(len(storage["fields"]), 100)
        for name, reason in storage["skipped"].items():
            self.assertTrue(reason, name)


class Diff(unittest.TestCase):
    def diff(self, old, new):
        with tempfile.TemporaryDirectory() as directory:
            return stubgen.diff(write_json(directory, "old.json", old), write_json(directory, "new.json", new))

    def test_added_removed_changed(self):
        base = [
            imp(CF_PATH, "CFRelease", prim("void"), [prim("IntPtr")]),
            imp(CF_PATH, "CFGone", prim("void")),
            imp("NativeApiMac", "T5_Dispose", prim("void")),
        ]
        newer = copy.deepcopy(base[:1]) + [
            imp(CF_PATH, "CFNew", prim("IntPtr")),
            imp("NativeApiMac", "T5_Dispose", prim("int")),
            imp("BrandNewPlugin", "bnp_init", prim("void")),
        ]
        newer[0]["signature"]["params"].append(dict(prim("int"), name="extra"))
        report = self.diff(listing(base), listing(newer))["libraries"]
        cf = report["CoreFoundation"]
        self.assertEqual((cf["added"], cf["removed"], list(cf["changed"])), (["CFNew"], ["CFGone"], ["CFRelease"]))
        self.assertEqual(cf["table_entries_affected"], ["CFRelease"])
        self.assertIn("int extra", cf["changed"]["CFRelease"]["new"][0])
        self.assertEqual(list(report["NativeApiMac"]["changed"]), ["T5_Dispose"])
        self.assertEqual(report["BrandNewPlugin"]["library"], "added")
        self.assertEqual(report["BrandNewPlugin"]["classified"], "unclassified")

    def test_module_rename_inside_one_stand_in(self):
        report = self.diff(listing([imp("CoreFoundation.so", "CFRelease", prim("void"))]),
                           listing([imp(CF_PATH, "CFRelease", prim("void"))]))["libraries"]
        self.assertEqual(report["CoreFoundation"]["modules"], {"old": ["CoreFoundation.so"], "new": [CF_PATH]})
        self.assertEqual(report["CoreFoundation"]["changed"], {})

    def test_stored_listing_against_itself(self):
        self.assertEqual(stubgen.diff(SNAPSHOT, SNAPSHOT), {"libraries": {}})

    def test_a_fresh_listing_with_managed_names_equals_the_stored_one(self):
        """tools/list_native_imports.py names each import's managed type and
        method; the stored listing does not (snapshot drops them), and the diff
        does not tell the two apart."""
        stored = json.loads(SNAPSHOT.read_text(encoding="utf-8"))
        self.assertFalse([item for item in stored["imports"] if "managed" in item])
        fresh = copy.deepcopy(stored)
        for item in fresh["imports"]:
            item["managed"] = {"type": "Some.Type", "method": item["entry_point"], "token": "0x06000001", "preserve_sig": True}
        with tempfile.TemporaryDirectory() as directory:
            fresh_path = write_json(directory, "fresh.json", fresh)
            self.assertEqual(stubgen.diff(SNAPSHOT, fresh_path), {"libraries": {}})
            stubgen.snapshot(fresh_path, Path(directory) / "stored.json")
            again = json.loads((Path(directory) / "stored.json").read_text(encoding="utf-8"))
        self.assertEqual(again["imports"], stored["imports"])


class Install(unittest.TestCase):
    CONFIG = '<configuration>\n\t<dllmap dll="libc" target="libc.so.6" os="!windows"/>\n</configuration>\n'

    def test_install_is_idempotent_and_keeps_the_rest(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            built, game = root / "built", root / "game"
            (built / "lib").mkdir(parents=True)
            (built / "lib" / "libCoreFoundation.so").write_bytes(b"\x7fELF test")
            (built / "manifest.json").write_text(json.dumps(
                {"libraries": {"CoreFoundation": {"file": "libCoreFoundation.so"}}}))
            (built / "dllmap.xml").write_text(f'<dllmap dll="{CF_PATH}" target="CoreFoundation" os="!windows"/>\n')
            (game / stubgen.PLUGINS).mkdir(parents=True)
            config = game / stubgen.MONO_CONFIG
            config.parent.mkdir(parents=True)
            config.write_text(self.CONFIG)
            stubgen.install(built, game)
            first = config.read_text()
            stubgen.install(built, game)
            self.assertEqual(config.read_text(), first)
            self.assertEqual(first.count(stubgen.BLOCK_BEGIN), 1)
            self.assertTrue(first.startswith("<configuration>\n\t" + stubgen.BLOCK_BEGIN))
            self.assertIn(f'dll="{CF_PATH}"', first)
            stripped = first.replace(first[first.index("\n\t" + stubgen.BLOCK_BEGIN):
                                           first.index(stubgen.BLOCK_END) + len(stubgen.BLOCK_END)], "")
            self.assertEqual(stripped, self.CONFIG)
            self.assertEqual((game / stubgen.PLUGINS / "libCoreFoundation.so").read_bytes(), b"\x7fELF test")


if __name__ == "__main__":
    unittest.main()
