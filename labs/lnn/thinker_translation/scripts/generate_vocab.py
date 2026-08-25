#!/usr/bin/env python3
"""Convert the training vocabulary JSON into the compact target resource."""

import argparse
import json
import struct
import zlib
from pathlib import Path


MAGIC = b"LNNVOC1\0"
VERSION = 1
HEADER = struct.Struct("<8s10I")


def align(blob: bytearray, alignment: int = 4) -> None:
    blob.extend(b"\0" * ((-len(blob)) % alignment))


def append_u32(blob: bytearray, values: list[int]) -> int:
    align(blob, 4)
    offset = len(blob)
    blob.extend(struct.pack(f"<{len(values)}I", *values))
    return offset


def append_u16(blob: bytearray, values: list[int]) -> int:
    align(blob, 2)
    offset = len(blob)
    blob.extend(struct.pack(f"<{len(values)}H", *values))
    return offset


def make_string_pool(strings: list[str]) -> tuple[list[int], bytes]:
    offsets: list[int] = []
    pool = bytearray()
    for value in strings:
        offsets.append(len(pool))
        pool.extend(value.encode("utf-8"))
        pool.append(0)
    offsets.append(len(pool))
    return offsets, bytes(pool)


def generate(input_path: Path, output_path: Path) -> None:
    with input_path.open("r", encoding="utf-8") as stream:
        vocabulary = json.load(stream)

    source_dict = vocabulary["en_word_dict"]
    target_index = vocabulary["cn_index_dict"]
    if sorted(source_dict.values()) != list(range(len(source_dict))):
        raise ValueError("source vocabulary IDs must be dense")

    target_tokens = [target_index[str(index)] for index in range(len(target_index))]
    source_items = sorted(source_dict.items(), key=lambda item: item[0].encode("utf-8"))
    source_tokens = [item[0] for item in source_items]
    source_ids = [item[1] for item in source_items]
    if len(source_tokens) > 0xFFFF or max(source_ids) > 0xFFFF:
        raise ValueError("source vocabulary does not fit uint16 IDs")

    source_offsets, source_pool = make_string_pool(source_tokens)
    target_offsets, target_pool = make_string_pool(target_tokens)

    resource = bytearray(HEADER.size)
    source_offsets_offset = append_u32(resource, source_offsets)
    source_ids_offset = append_u16(resource, source_ids)
    align(resource, 4)
    source_strings_offset = len(resource)
    resource.extend(source_pool)
    align(resource, 4)
    target_offsets_offset = append_u32(resource, target_offsets)
    target_strings_offset = len(resource)
    resource.extend(target_pool)

    total_size = len(resource)
    payload_crc32 = zlib.crc32(resource[HEADER.size:]) & 0xFFFFFFFF
    HEADER.pack_into(
        resource,
        0,
        MAGIC,
        VERSION,
        total_size,
        len(source_tokens),
        len(target_tokens),
        source_offsets_offset,
        source_ids_offset,
        source_strings_offset,
        target_offsets_offset,
        target_strings_offset,
        payload_crc32,
    )

    output_path.parent.mkdir(parents=True, exist_ok=True)
    output_path.write_bytes(resource)
    print(
        f"generated {output_path}: {total_size} bytes, "
        f"source={len(source_tokens)}, target={len(target_tokens)}, "
        f"crc32=0x{payload_crc32:08x}"
    )


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("input", type=Path, help="vocab.json produced by the training project")
    parser.add_argument("output", type=Path, help="translation_vocab.bin output path")
    args = parser.parse_args()
    generate(args.input, args.output)


if __name__ == "__main__":
    main()
