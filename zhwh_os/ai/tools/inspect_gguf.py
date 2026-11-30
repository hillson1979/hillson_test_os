#!/usr/bin/env python3
"""Read-only GGUF metadata and tensor-index validator.

This utility parses only the GGUF header, metadata, and tensor directory. It
never reads tensor payloads, so it is suitable for inspecting multi-GB models.
"""

from __future__ import annotations

import argparse
import collections
import os
import struct
import sys


GGUF_VALUE_FORMATS = {
    0: ("UINT8", "B"),
    1: ("INT8", "b"),
    2: ("UINT16", "H"),
    3: ("INT16", "h"),
    4: ("UINT32", "I"),
    5: ("INT32", "i"),
    6: ("FLOAT32", "f"),
    7: ("BOOL", "?"),
    10: ("UINT64", "Q"),
    11: ("INT64", "q"),
    12: ("FLOAT64", "d"),
}

GGML_TYPES = {
    0: ("F32", 4, 1),
    1: ("F16", 2, 1),
    2: ("Q4_0", 18, 32),
    3: ("Q4_1", 20, 32),
    6: ("Q5_0", 22, 32),
    7: ("Q5_1", 24, 32),
    8: ("Q8_0", 34, 32),
    9: ("Q8_1", 36, 32),
    10: ("Q2_K", 84, 256),
    11: ("Q3_K", 110, 256),
    12: ("Q4_K", 144, 256),
    13: ("Q5_K", 176, 256),
    14: ("Q6_K", 210, 256),
    15: ("Q8_K", 292, 256),
    30: ("BF16", 2, 1),
}

MAX_STRING_BYTES = 16 * 1024 * 1024
MAX_METADATA_ITEMS = 2_000_000
MAX_TENSORS = 1_000_000


class GGUFError(Exception):
    """Invalid or unsupported GGUF data."""


class Reader:
    def __init__(self, stream):
        self.stream = stream

    def read_exact(self, size: int) -> bytes:
        data = self.stream.read(size)
        if len(data) != size:
            raise GGUFError(
                f"truncated file at offset {self.stream.tell()}: "
                f"wanted {size} bytes, got {len(data)}"
            )
        return data

    def unpack(self, fmt: str):
        return struct.unpack("<" + fmt, self.read_exact(struct.calcsize("<" + fmt)))[0]

    def string(self) -> str:
        size = self.unpack("Q")
        if size > MAX_STRING_BYTES:
            raise GGUFError(f"unreasonable string length {size}")
        return self.read_exact(size).decode("utf-8", errors="replace")

    def value(self, value_type: int):
        if value_type == 8:
            return self.string()
        if value_type == 9:
            element_type = self.unpack("I")
            count = self.unpack("Q")
            if count > MAX_METADATA_ITEMS:
                raise GGUFError(f"unreasonable metadata array length {count}")
            if element_type == 8:
                return [self.string() for _ in range(count)]
            if element_type == 9 or element_type not in GGUF_VALUE_FORMATS:
                raise GGUFError(f"unsupported metadata array element type {element_type}")
            fmt = GGUF_VALUE_FORMATS[element_type][1]
            item_size = struct.calcsize("<" + fmt)
            raw = self.read_exact(count * item_size)
            return [item[0] for item in struct.iter_unpack("<" + fmt, raw)]
        if value_type not in GGUF_VALUE_FORMATS:
            raise GGUFError(f"unknown metadata value type {value_type}")
        return self.unpack(GGUF_VALUE_FORMATS[value_type][1])


def parse(path: str):
    file_size = os.path.getsize(path)
    with open(path, "rb") as stream:
        reader = Reader(stream)
        magic = reader.read_exact(4)
        if magic != b"GGUF":
            raise GGUFError(f"bad magic {magic!r}; expected b'GGUF'")
        version = reader.unpack("I")
        if version not in (2, 3):
            raise GGUFError(f"unsupported GGUF version {version}; expected v2 or v3")
        tensor_count = reader.unpack("Q")
        metadata_count = reader.unpack("Q")
        if tensor_count > MAX_TENSORS or metadata_count > MAX_METADATA_ITEMS:
            raise GGUFError("header declares unreasonable tensor or metadata count")

        metadata = {}
        for _ in range(metadata_count):
            key = reader.string()
            value_type = reader.unpack("I")
            metadata[key] = (value_type, reader.value(value_type))

        tensors = []
        for _ in range(tensor_count):
            name = reader.string()
            dimensions = reader.unpack("I")
            if dimensions < 1 or dimensions > 4:
                raise GGUFError(f"tensor {name!r} has invalid dimension count {dimensions}")
            shape = tuple(reader.unpack("Q") for _ in range(dimensions))
            ggml_type = reader.unpack("I")
            offset = reader.unpack("Q")
            tensors.append((name, shape, ggml_type, offset))

        tensor_info_end = stream.tell()
        alignment = metadata.get("general.alignment", (None, 32))[1]
        if not isinstance(alignment, int) or alignment <= 0 or alignment & (alignment - 1):
            raise GGUFError(f"invalid general.alignment value {alignment!r}")
        data_offset = (tensor_info_end + alignment - 1) // alignment * alignment
        data_size = file_size - data_offset
        if data_size < 0:
            raise GGUFError("tensor directory extends beyond end of file")

    ordered = sorted(tensors, key=lambda tensor: tensor[3])
    issues = []
    type_counts = collections.Counter()
    for index, (name, shape, ggml_type, offset) in enumerate(ordered):
        info = GGML_TYPES.get(ggml_type)
        if info is None:
            issues.append(f"{name}: unknown GGML tensor type {ggml_type}; size cannot be verified")
            continue
        type_name, bytes_per_block, elements_per_block = info
        type_counts[type_name] += 1
        element_count = 1
        for dimension in shape:
            element_count *= dimension
        if element_count % elements_per_block:
            issues.append(
                f"{name}: {element_count} elements are not aligned to "
                f"{elements_per_block}-element {type_name} blocks"
            )
            continue
        byte_count = element_count // elements_per_block * bytes_per_block
        next_offset = ordered[index + 1][3] if index + 1 < len(ordered) else data_size
        if offset + byte_count > data_size:
            issues.append(f"{name}: tensor payload extends past end of file")
        if index + 1 < len(ordered) and offset + byte_count > next_offset:
            issues.append(f"{name}: tensor payload overlaps the next tensor")

    return {
        "file_size": file_size,
        "version": version,
        "tensor_count": tensor_count,
        "metadata_count": metadata_count,
        "metadata": metadata,
        "tensors": tensors,
        "tensor_info_end": tensor_info_end,
        "data_offset": data_offset,
        "data_size": data_size,
        "type_counts": type_counts,
        "issues": issues,
    }


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("model", help="path to a GGUF model; opened read-only")
    args = parser.parse_args()
    try:
        result = parse(args.model)
    except (OSError, GGUFError) as error:
        print(f"GGUF check failed: {error}", file=sys.stderr)
        return 1

    metadata = result["metadata"]
    print(f"File: {args.model}")
    print(f"Size: {result['file_size']:,} bytes")
    print(f"GGUF version: {result['version']}")
    print(f"Metadata entries: {result['metadata_count']}")
    print(f"Tensor count: {result['tensor_count']}")
    print(
        f"Tensor data: offset {result['data_offset']:,}, "
        f"{result['data_size']:,} bytes"
    )
    print("\nModel metadata:")
    for key, (_, value) in metadata.items():
        if key in ("tokenizer.ggml.tokens", "tokenizer.ggml.merges"):
            print(f"  {key}: array with {len(value):,} entries")
        elif isinstance(value, list) and len(value) > 12:
            print(f"  {key}: array with {len(value):,} entries")
        else:
            print(f"  {key}: {value}")
    print("\nTensor types:")
    for name, count in sorted(result["type_counts"].items()):
        print(f"  {name}: {count}")
    print("\nTensor index validation:")
    if result["issues"]:
        for issue in result["issues"]:
            print(f"  ERROR: {issue}")
        return 1
    print("  PASS: tensor types, block sizes, offsets, and file bounds are consistent")
    print("  Note: tensor payload bytes were not read or checksum-verified")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
