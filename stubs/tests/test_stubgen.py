#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Unit tests of stubs/stubgen.py: type mapping, defaults, classification, diff, install."""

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
