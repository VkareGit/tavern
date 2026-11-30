#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""List Hearthstone's local options without running the game (Python 3).

Read Option descriptions, ClientOption membership, and OptionDataTables' two
literal map initializers. Labels, useful ranges and runtime exceptions come
from the code that reads each option (SoundManager, the graphics and options
menu classes of Assembly-CSharp.dll), read by hand. --all-client also lists
non-editable/internal keys, for inventory only. JSON goes to stdout.
"""

import argparse
import hashlib
import json
import struct
import sys
from io import BytesIO
from pathlib import Path

from list_native_imports import Assembly, MetadataError, compressed_uint

REVIEWED_DLL = 'c737364fc27559f2eaedec18cde3046369d54c5c61c43835dc7184b94468174d'
BOOLEAN = [False, True]
VOLUME = {"min": 0, "max": 1}
DIMENSION = {"min": 400, "unit": "pixels", "pair": "supported display mode"}
# Each row describes the file value. The application field distinguishes keys
# that work in options.txt from keys requiring another startup mechanism.
SETTINGS = {
    "GFX_TARGET_FRAME_RATE": ("Frame rate limit", {"min": 1, "max": 2147483647, "special": [-1]}, "options"),
    "GFX_VSYNC": ("Vertical sync interval", [0, 1, 2, 3, 4], "options"),
    "GFX_QUALITY": ("Graphics quality", {"0": "Low", "1": "Medium", "2": "High"}, "options"),
    "GFX_FULLSCREEN": ("Fullscreen", BOOLEAN, "unity-startup"),
    "GFX_WIDTH": ("Window width", DIMENSION, "unity-startup"),
    "GFX_HEIGHT": ("Window height", DIMENSION, "unity-startup"),
    "GFX_MSAA": ("Allow camera MSAA", {"off": 0, "on": 1, "test": "> 0"}, "options"),
    "SOUND_VOLUME": ("Master volume", VOLUME, "options"),
    "MUSIC_VOLUME": ("Music volume", VOLUME, "options"),
    "SOUND_EFFECT_VOLUME": ("Sound effects volume", VOLUME, "options"),
    "DIALOG_VOLUME": ("Dialogue volume", VOLUME, "options"),
    "AMBIENCE_VOLUME": ("Ambience volume", VOLUME, "options"),
    "SOUND_MONO_ENABLED": ("Mono audio", BOOLEAN, "options"),
    "BACKGROUND_SOUND": ("Play sound in background", BOOLEAN, "options"),
    "SOUND": ("Sound enabled", BOOLEAN, "reset-at-public-startup"),
    "MUSIC": ("Music enabled", BOOLEAN, "reset-at-public-startup"),
    "SCREEN_SHAKE_ENABLED": ("Screen shake", BOOLEAN, "options"),
    "STREAMER_MODE": ("Streamer mode", BOOLEAN, "options"),
    "SIGNATURE_DISPLAY_PREFERENCE": ("Signature card text", {
        "0": "Always off", "1": "Rarely", "2": "Dynamic", "3": "Always on"}, "options"),
    "SPJ_NARRATIVE_AUTOPLAY": ("Autoplay narrative sequences", BOOLEAN, "options"),
}

# Missing or context-dependent values as seen by the consumer, distinct from
# the literal defaults map. A null default means the game decides at runtime.
RUNTIME_DEFAULTS = {
    "GFX_TARGET_FRAME_RATE": (60, "Written by GraphicsManager when missing."),
    "GFX_VSYNC": (None, "1 if target FPS equals integer display Hz and is not 30, otherwise 0."),
    "GFX_FULLSCREEN": (True, "Options fallback is true. Initial fullscreen state comes from Unity."),
    "GFX_WIDTH": (None, "Unity starts the window. The menu falls back to Screen.currentResolution.width."),
    "GFX_HEIGHT": (None, "Unity starts the window. The menu falls back to Screen.currentResolution.height."),
    "GFX_MSAA": (None, "Camera permission defaults to false on Low, true on Medium/High."),
}

CLR_TYPES = {"Boolean": "bool", "Int32": "int", "Single": "float",
             "Int64": "long", "UInt64": "ulong", "String": "string"}


def members(assembly, typename, table, column):
    types = assembly.tables[2]
    for index, row in enumerate(types):
        if assembly.typedef_name(index + 1) == typename:
            stop = types[index + 1][column] if index + 1 < len(types) else assembly.rows[table] + 1
            return {assembly.string(assembly.row(table, i)["Name"]): i
                    for i in range(row[column], stop)}
    raise MetadataError(f"Missing {typename}")


def descriptions(assembly):
    constructors = set()
    for index, row in enumerate(assembly.tables[10], 1):
        table, owner = row["Class"]
        if (table == 1 and assembly.typeref_name(owner) == "System.ComponentModel.DescriptionAttribute"
                and assembly.string(row["Name"]) == ".ctor"):
            constructors.add((10, index))
    result = {}
    for row in assembly.tables[12]:
        table, field = row["Parent"]
        if table == 4 and row["Type"] in constructors:
            blob = assembly.blob(row["Value"])
            size, start = compressed_uint(blob, 2)
            result[field] = blob[start:start + size].decode("utf-8")
    return result


def read_initializer(assembly):
    """Decode only the literal IL emitted for the two dictionary initializers."""
    method = members(assembly, "OptionDataTables", 6, "MethodList")[".cctor"]
    start = assembly.rva(assembly.row(6, method)["RVA"])
    header_size = (assembly.data[start + 1] >> 4) * 4
    code_size, = struct.unpack_from("<I", assembly.data, start + 4)
    start += header_size
    il = BytesIO(assembly.data[start:start + code_size])

    def expect(opcode):
        if il.read(1) != bytes([opcode]):
            raise MetadataError(f"Unexpected OptionDataTables IL at {il.tell() - 1:#x}")

    def token():
        value, = struct.unpack("<I", il.read(4))
        return value >> 24, value & 0xffffff

    def literal(opcode):
        if 0x15 <= opcode <= 0x1e:  # ldc.i4.m1 through ldc.i4.8
            return opcode - 0x16
        formats = {0x1f: "b", 0x20: "i", 0x22: "f"}
        if opcode in formats:
            fmt = "<" + formats[opcode]
            return struct.unpack(fmt, il.read(struct.calcsize(fmt)))[0]
        if opcode == 0x72:  # ldstr
            table, index = token()
            if table != 0x70:
                raise MetadataError("Expected a user string")
            size, pos = compressed_uint(assembly.data, assembly.streams["#US"][0] + index)
            return assembly.data[pos:pos + size - 1].decode("utf-16-le")
        raise MetadataError(f"Unsupported option literal at {il.tell() - 1:#x}")

    maps = {}
    for map_name in ("s_typeMap", "s_defaultsMap"):
        expect(0x73)  # newobj
        token()
        entries = {}
        while (op := il.read(1)) == b"\x25":  # dup
            key = literal(il.read(1)[0])
            if map_name == "s_typeMap":
                expect(0xd0)  # ldtoken
                table, index = token()
                value = CLR_TYPES[assembly.tdor_name(table, index).removeprefix("System.")]
                expect(0x28)  # Type.GetTypeFromHandle
                token()
                expect(0x6f)
            else:
                value = literal(il.read(1)[0])
                op = il.read(1)
                if op == b"\x6a":  # conv.i8
                    op = il.read(1)
                if op == b"\x8c":  # box
                    token()
                    op = il.read(1)
                if op != b"\x6f":
                    raise MetadataError("Expected Add after option default")
            table, method = token()
            if table != 10 or assembly.string(assembly.row(table, method)["Name"]) != "Add":
                raise MetadataError("Expected option map Add")
            entries[key] = value
        if op != b"\x80":  # stsfld
            raise MetadataError(f"Expected assignment of {map_name}")
        table, field = token()
        if table != 4 or assembly.string(assembly.row(table, field)["Name"]) != map_name:
            raise MetadataError(f"Missing {map_name}")
        maps[map_name] = entries
    expect(0x2a)  # ret
    return maps["s_typeMap"], maps["s_defaultsMap"]


def generate(game_dir, all_client):
    path = game_dir / "Bin/Hearthstone_Data/Managed/Assembly-CSharp.dll"
    assembly = Assembly(path)
    assembly.index()
    names = descriptions(assembly)
    fields = members(assembly, "Option", 4, "FieldList")
    clients = members(assembly, "ClientOption", 4, "FieldList")
    ids = {r["Parent"][1]: int.from_bytes(assembly.blob(r["Value"]), "little", signed=True)
           for r in assembly.tables[11] if r["Parent"][0] == 4}
    types, defaults = read_initializer(assembly)
    keys = []
    for symbol in (clients if all_client else SETTINGS):
        if symbol in {"value__", "INVALID"}:
            continue
        if symbol not in clients:
            raise MetadataError(f"{symbol} is no longer a client option")
        field = fields[symbol]
        key = ids[field]
        kind = types[key]
        default = defaults.get(key)
        if default is not None and kind == "bool":
            default = bool(default)
        record = {"name": names[field], "type": kind, "default": default, "scope": "client"}
        if symbol in SETTINGS:
            label, allowed, application = SETTINGS[symbol]
            record.update(label=label, allowed_values=allowed, application=application)
            if symbol in RUNTIME_DEFAULTS:
                record["default"], record["default_rule"] = RUNTIME_DEFAULTS[symbol]
        keys.append(record)
    digest = hashlib.sha256(assembly.data).hexdigest()
    return {"assembly_sha256": digest, "annotations_reviewed_for_sha256": REVIEWED_DLL, "keys": keys}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("game_dir", type=Path, help="Directory containing Bin/Hearthstone_Data")
    parser.add_argument("--all-client", action="store_true", help="Include all mapped local options")
    args = parser.parse_args()
    try:
        result = generate(args.game_dir, args.all_client)
    except (OSError, MetadataError, KeyError, IndexError, struct.error, UnicodeError) as exc:
        parser.exit(1, f"Cannot read game options: {exc}\n")
    if result["assembly_sha256"] != REVIEWED_DLL:
        print("Game assembly changed; review annotated ranges and consumer behavior.", file=sys.stderr)
    print(json.dumps(result, ensure_ascii=False, indent=2, allow_nan=False))


if __name__ == "__main__":
    main()
