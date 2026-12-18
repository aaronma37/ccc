#!/usr/bin/env python3
"""
ccc Offline .ccclg POD Log Decoder (zero third-party dependencies).

Reads the boot-only self-describing header of a .ccclg v2 log file (which embeds
each contract's canonical IDL schema + SHA-256) and decodes raw memcpy POD
packets using standard C ABI struct layout & alignment rules.
"""

import argparse
import json
import re
import struct
import sys

PRIMITIVES = {
    "i8":  ("b", 1, 1),
    "u8":  ("B", 1, 1),
    "bool":("?", 1, 1),
    "i16": ("h", 2, 2),
    "u16": ("H", 2, 2),
    "i32": ("i", 4, 4),
    "u32": ("I", 4, 4),
    "f32": ("f", 4, 4),
    "i64": ("q", 8, 8),
    "u64": ("Q", 8, 8),
    "f64": ("d", 8, 8),
    # Layer 1.5 built-in frozen POD primitives
    "TimestampNs": ("Q", 8, 8),
}

BUILTIN_STRUCTS = {
    "Vec3f": [("x", "f32", None), ("y", "f32", None), ("z", "f32", None)],
    "Quatf": [("w", "f32", None), ("x", "f32", None), ("y", "f32", None), ("z", "f32", None)],
}


def align_up(offset, align):
    return (offset + align - 1) & ~(align - 1)


def parse_canonical_schema(schema_text):
    """Parse canonical IDL schema lines into {struct_name: [(field, base_type, arr_len)]}."""
    structs = dict(BUILTIN_STRUCTS)
    for line in schema_text.splitlines():
        line = line.strip()
        if not line.startswith("data:"):
            continue
        m = re.match(r"^data:(\w+)\{(.*)\}$", line)
        if not m:
            continue
        sname, body = m.group(1), m.group(2)
        fields = []
        for item in body.split(";"):
            item = item.strip()
            if not item:
                continue
            fm = re.match(r"^(\w+):(\w+)(?:\[(\d+)\])?$", item)
            if not fm:
                continue
            fname, ftype, arr = fm.group(1), fm.group(2), fm.group(3)
            fields.append((fname, ftype, int(arr) if arr else None))
        structs[sname] = fields
    return structs


def type_layout(tname, structs):
    """Return (size, align) for a primitive or struct under standard C ABI rules."""
    if tname in PRIMITIVES:
        _, sz, al = PRIMITIVES[tname]
        return sz, al
    if tname in structs:
        offset = 0
        max_align = 1
        for _, ftype, arr_len in structs[tname]:
            fsz, fal = type_layout(ftype, structs)
            max_align = max(max_align, fal)
            offset = align_up(offset, fal)
            offset += fsz * (arr_len if arr_len is not None else 1)
        return align_up(offset, max_align), max_align
    raise ValueError(f"Unknown type in canonical schema: {tname}")


def decode_value(buf, offset, tname, structs):
    if tname in PRIMITIVES:
        fmt, sz, al = PRIMITIVES[tname]
        offset = align_up(offset, al)
        val = struct.unpack_from("<" + fmt, buf, offset)[0]
        return val, offset + sz
    if tname in structs:
        _, al = type_layout(tname, structs)
        offset = align_up(offset, al)
        start = offset
        obj = {}
        for fname, ftype, arr_len in structs[tname]:
            fsz, fal = type_layout(ftype, structs)
            offset = align_up(offset, fal)
            if arr_len is not None:
                arr = []
                for _ in range(arr_len):
                    v, offset = decode_value(buf, offset, ftype, structs)
                    arr.append(v)
                obj[fname] = arr
            else:
                v, offset = decode_value(buf, offset, ftype, structs)
                obj[fname] = v
        total_sz, _ = type_layout(tname, structs)
        return obj, start + total_sz
    raise ValueError(f"Unknown type: {tname}")


def find_struct_for_size(structs, elem_size):
    """Find the contract data struct whose C sizeof matches elem_size."""
    candidates = []
    for sname in structs:
        if sname in BUILTIN_STRUCTS:
            continue
        sz, _ = type_layout(sname, structs)
        if sz == elem_size:
            candidates.append(sname)
    return candidates[-1] if candidates else None


def read_u32(f):
    return struct.unpack("<I", f.read(4))[0]


def read_u64(f):
    return struct.unpack("<Q", f.read(8))[0]


def read_str(f):
    n = read_u32(f)
    return f.read(n).decode("utf-8")


def decode_ccclg(path):
    with open(path, "rb") as f:
        magic = f.read(4)
        if magic != b"CCCL":
            raise ValueError(f"Not a .ccclg file (magic={magic!r})")
        version = read_u32(f)
        if version != 2:
            raise ValueError(f"Unsupported .ccclg version: {version}")

        schema_count = read_u32(f)
        schemas = []
        for _ in range(schema_count):
            name = read_str(f)
            ver = read_str(f)
            sha256 = f.read(32).hex()
            canon = read_str(f)
            structs = parse_canonical_schema(canon)
            schemas.append({
                "name": name,
                "version": ver,
                "sha256": sha256,
                "canonical_schema": canon,
                "structs": structs,
            })

        stream_count = read_u32(f)
        streams = {}
        for _ in range(stream_count):
            src_node = read_str(f)
            src_port = read_str(f)
            schema_idx = read_u32(f)
            elem_size = read_u32(f)
            streams[(src_node, src_port)] = (schema_idx, elem_size)

        pkt_count = read_u64(f)
        packets = []
        for _ in range(pkt_count):
            tick = read_u64(f)
            ts_ns = read_u64(f)
            src_node = read_str(f)
            src_port = read_str(f)
            dlen = read_u32(f)
            raw = f.read(dlen)

            decoded = None
            struct_name = None
            contract_ref = None
            key = (src_node, src_port)
            if key in streams:
                sidx, esz = streams[key]
                sch = schemas[sidx]
                contract_ref = f"{sch['name']}@{sch['version']}"
                struct_name = find_struct_for_size(sch["structs"], esz)
                if struct_name and len(raw) == esz:
                    decoded, _ = decode_value(raw, 0, struct_name, sch["structs"])

            packets.append({
                "tick": tick,
                "timestamp_ns": ts_ns,
                "src_node": src_node,
                "src_port": src_port,
                "contract": contract_ref,
                "struct": struct_name,
                "bytes": dlen,
                "data": decoded,
            })

        return schemas, packets


def main():
    ap = argparse.ArgumentParser(description="Decode self-describing ccc .ccclg POD logs")
    ap.add_argument("log_file", help="Path to .ccclg file")
    ap.add_argument("--json", action="store_true", help="Output decoded log as JSON")
    args = ap.parse_args()

    schemas, packets = decode_ccclg(args.log_file)
    if args.json:
        out = {
            "schemas": [
                {k: v for k, v in s.items() if k != "structs"}
                for s in schemas
            ],
            "packets": packets,
        }
        print(json.dumps(out, indent=2))
    else:
        print(f"CCCL v2: {len(schemas)} schema(s), {len(packets)} packet(s)")
        for s in schemas:
            print(f"  Schema: {s['name']}@{s['version']} sha256={s['sha256'][:16]}...")
        for p in packets:
            print(f"  [tick={p['tick']} ts={p['timestamp_ns']}ns] "
                  f"{p['src_node']}.{p['src_port']} ({p['contract']} {p['struct']}): {p['data']}")


if __name__ == "__main__":
    main()
