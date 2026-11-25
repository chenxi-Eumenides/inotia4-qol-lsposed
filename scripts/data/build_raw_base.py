#!/usr/bin/env python3
"""生成模块内置静态数据 raw 基线（docs/refactor/static-data-raw.md §存储布局）。

输入（apk/static-data/raw/，已解码的 *.dat.bin）：
- game.dat.bin                -> tables/<TABLE>.bin（游戏原始表 blob，u32 count + u16 size + body，原样）
- memorytext_zhhans.dat.bin   -> text/zh-Hans.bin（原始 blob 原样）
- memorytext_en.dat.bin       -> text/en.bin（原始 blob 原样）
- m<id>.dat.bin（416 个）     -> maps/m<id>.qmap（QMAP1）
- eventdata.dat.bin           -> eventdata.bin（原始 blob 原样）

输出：module/app/src/main/assets/static-raw/base/（manifest.json + 上述资产）。

QMAP1 布局：
  magic "QMAP1"（5 字节）
  u8 width, u8 height
  u16 LE blocking_count
  u8 matrix[4096]
  u16 LE exit_count
  exit_count * { u8 x, u8 y, u8 target_x, u8 target_y, u8 target_map_id }

maps/index.bin 布局（QMIX1，供宿主一次读取后按 offset 切片）：
  magic "QMIX1"（5 字节）
  u32 LE count
  count * { u32 LE map_id, u32 LE data_offset（从 index 文件起始）, u32 LE data_size }
  拼接全部 QMAP1 原始字节（按 map_id 升序）
  单文件 maps/m<id>.qmap 仍保留，作为单地图回退路径。

运行：uv run python scripts/data/build_raw_base.py
"""
from __future__ import annotations

import hashlib
import json
import sys
from pathlib import Path

SCRIPT_DIR = Path(__file__).resolve().parent
sys.path.insert(0, str(SCRIPT_DIR))
sys.path.insert(0, str(SCRIPT_DIR / "vendor"))

from inotia_resources import (  # noqa: E402
    TABLE_NAMES,
    parse_excel_tables,
    parse_memorytext_blob,
    parse_table_records,
)
from export_map_tiles import parse_map_tiles  # noqa: E402

ROOT = SCRIPT_DIR.parents[1]
RAW_DIR = ROOT / "apk" / "static-data" / "raw"
CONTAINER_DIR = ROOT / "apk" / "decoded" / "original" / "assets" / "common" / "game_res"
OUT_DIR = ROOT / "module" / "app" / "src" / "main" / "assets" / "static-raw" / "base"

BASE_NAME = "original-v1.3.2"
TEXT_SOURCES = {
    "zh-Hans": "memorytext_zhhans.dat.bin",
    "en": "memorytext_en.dat.bin",
}
MATRIX_BYTES = 64 * 64


def sha256(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def write_blob(relative: str, data: bytes) -> str:
    path = OUT_DIR / relative
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_bytes(data)
    return sha256(data)


def build_tables() -> tuple[dict, int]:
    blob = (RAW_DIR / "game.dat.bin").read_bytes()
    tables = parse_excel_tables(blob)
    if len(tables) != len(TABLE_NAMES):
        raise ValueError(f"expected {len(TABLE_NAMES)} tables, got {len(tables)}")
    assets: dict = {}
    record_total = 0
    for index in sorted(TABLE_NAMES):
        name = TABLE_NAMES[index]
        table_blob = tables[index]
        parsed = parse_table_records(table_blob)
        # parsed 为 None 时表为空表（count=0 或 size=0），blob 仍原样写出
        record_count, record_size = (parsed[0], parsed[1]) if parsed else (0, 0)
        key = f"tables/{name}"
        digest = write_blob(f"tables/{name}.bin", table_blob)
        # 写出后读回校验 header 与源解析一致
        read_back = (OUT_DIR / f"tables/{name}.bin").read_bytes()
        if read_back != table_blob:
            raise ValueError(f"{key}: written blob differs from source slice")
        re_parsed = parse_table_records(read_back)
        if re_parsed is None:
            if (record_count, record_size) != (0, 0):
                raise ValueError(f"{key}: empty read-back but source header is {record_count}/{record_size}")
        else:
            if (re_parsed[0], re_parsed[1]) != (record_count, record_size):
                raise ValueError(
                    f"{key}: read-back header {re_parsed[0]}/{re_parsed[1]} != source {record_count}/{record_size}"
                )
        assets[key] = {
            "hash": digest,
            "table_index": index,
            "record_count": record_count,
            "record_size": record_size,
        }
        record_total += record_count
    return assets, record_total


def build_texts() -> tuple[dict, int]:
    assets: dict = {}
    record_total = 0
    for lang in sorted(TEXT_SOURCES):
        blob = (RAW_DIR / TEXT_SOURCES[lang]).read_bytes()
        count = len(parse_memorytext_blob(blob))
        digest = write_blob(f"text/{lang}.bin", blob)
        if (OUT_DIR / f"text/{lang}.bin").read_bytes() != blob:
            raise ValueError(f"text/{lang}: written blob differs from source")
        assets[f"text/{lang}"] = {"hash": digest, "count": count}
        record_total += count
    return assets, record_total


def build_maps() -> tuple[dict, int, int]:
    files = sorted(
        (f for f in RAW_DIR.glob("m*.dat.bin") if f.stem[1:].split(".")[0].isdigit()),
        key=lambda p: int(p.stem[1:].split(".")[0]),
    )
    if len(files) != 416:
        raise ValueError(f"expected 416 map files, found {len(files)}")
    assets: dict = {}
    exit_total = 0
    encoded: list[tuple[int, bytes]] = []  # (map_id, qmap bytes)，index 拼接用
    for f in files:
        map_id = int(f.stem[1:].split(".")[0])
        source = f.read_bytes()
        container_path = CONTAINER_DIR / f"m{map_id}.dat.jpg"
        if not container_path.is_file():
            raise ValueError(f"m{map_id}: missing source container {container_path}")
        container = container_path.read_bytes()
        width, height, matrix, blocking_count, exits = parse_map_tiles(source)
        if len(matrix) != MATRIX_BYTES:
            raise ValueError(f"m{map_id}: matrix is {len(matrix)} bytes, expected {MATRIX_BYTES}")
        out = bytearray()
        out += b"QMAP1"
        out.append(width & 0xFF)
        out.append(height & 0xFF)
        out += blocking_count.to_bytes(2, "little")
        out += bytes(matrix)
        out += len(exits).to_bytes(2, "little")
        for e in exits:
            out += bytes((e["x"], e["y"], e["targetX"], e["targetY"], e["targetMapId"]))
        qmap = bytes(out)
        key = f"maps/m{map_id}"
        digest = write_blob(f"maps/m{map_id}.qmap", qmap)
        # QMAP1 反解校验
        check = (OUT_DIR / f"maps/m{map_id}.qmap").read_bytes()
        if check != qmap:
            raise ValueError(f"{key}: written qmap differs from encoded bytes")
        if check[:5] != b"QMAP1":
            raise ValueError(f"{key}: bad magic")
        rw, rh = check[5], check[6]
        rblocking = int.from_bytes(check[7:9], "little")
        rexit_count = int.from_bytes(check[9 + MATRIX_BYTES: 11 + MATRIX_BYTES], "little")
        if (rw, rh, rblocking, rexit_count) != (width, height, blocking_count, len(exits)):
            raise ValueError(
                f"{key}: qmap decode {(rw, rh, rblocking, rexit_count)} != parsed "
                f"{(width, height, blocking_count, len(exits))}"
            )
        expected_len = 11 + MATRIX_BYTES + rexit_count * 5
        if len(check) != expected_len:
            raise ValueError(f"{key}: qmap length {len(check)} != {expected_len}")
        assets[key] = {
            "hash": digest,
            "source_hash": sha256(source),
            "container_hash": sha256(container),
            "width": width,
            "height": height,
            "blocking_count": blocking_count,
            "exit_count": len(exits),
        }
        encoded.append((map_id, qmap))
        exit_total += len(exits)

    # QMIX1 单文件索引：header + 按 map_id 升序拼接的 QMAP1 原始字节
    header = bytearray()
    header += b"QMIX1"
    header += len(encoded).to_bytes(4, "little")
    blob = bytearray()
    offset = 9 + len(encoded) * 12
    for map_id, qmap in encoded:
        header += map_id.to_bytes(4, "little")
        header += offset.to_bytes(4, "little")
        header += len(qmap).to_bytes(4, "little")
        entry = assets[f"maps/m{map_id}"]
        entry["index_offset"] = offset
        entry["index_size"] = len(qmap)
        blob += qmap
        offset += len(qmap)
    index_bytes = bytes(header + blob)
    expected_index_len = 9 + len(encoded) * 12 + sum(len(q) for _, q in encoded)
    if len(index_bytes) != expected_index_len:
        raise ValueError(f"maps/index.bin: length {len(index_bytes)} != {expected_index_len}")
    # 逐条目切片校验：切片字节与单文件一致、SHA-256 与 manifest hash 一致、反解 header 一致
    for i, (map_id, qmap) in enumerate(encoded):
        base = 9 + len(encoded) * 12
        entry_base = 9 + i * 12
        rmap_id = int.from_bytes(index_bytes[entry_base:entry_base + 4], "little")
        roffset = int.from_bytes(index_bytes[entry_base + 4:entry_base + 8], "little")
        rsize = int.from_bytes(index_bytes[entry_base + 8:entry_base + 12], "little")
        if rmap_id != map_id:
            raise ValueError(f"maps/index.bin entry {i}: map_id {rmap_id} != {map_id}")
        slc = index_bytes[roffset:roffset + rsize]
        if slc != qmap:
            raise ValueError(f"maps/index.bin m{map_id}: slice differs from qmap bytes")
        if sha256(slc) != assets[f"maps/m{map_id}"]["hash"]:
            raise ValueError(f"maps/index.bin m{map_id}: slice hash != manifest hash")
        if slc[:5] != b"QMAP1":
            raise ValueError(f"maps/index.bin m{map_id}: bad magic")
        entry = assets[f"maps/m{map_id}"]
        rw, rh = slc[5], slc[6]
        rblocking = int.from_bytes(slc[7:9], "little")
        rexit_count = int.from_bytes(slc[9 + MATRIX_BYTES: 11 + MATRIX_BYTES], "little")
        if (rw, rh, rblocking, rexit_count) != (
            entry["width"], entry["height"], entry["blocking_count"], entry["exit_count"]
        ):
            raise ValueError(f"maps/index.bin m{map_id}: header mismatch vs manifest")
    write_blob("maps/index.bin", index_bytes)
    if (OUT_DIR / "maps/index.bin").read_bytes() != index_bytes:
        raise ValueError("maps/index.bin: written file differs from encoded bytes")
    assets["maps_index"] = {"hash": sha256(index_bytes), "count": len(encoded)}
    return assets, exit_total, len(files)


def build_eventdata() -> dict:
    blob = (RAW_DIR / "eventdata.dat.bin").read_bytes()
    record_count = int.from_bytes(blob[0:4], "little")
    record_size = int.from_bytes(blob[4:6], "little")
    digest = write_blob("eventdata.bin", blob)
    if (OUT_DIR / "eventdata.bin").read_bytes() != blob:
        raise ValueError("eventdata: written blob differs from source")
    return {
        "eventdata": {
            "hash": digest,
            "record_count": record_count,
            "record_size": record_size,
        }
    }


def main() -> None:
    if OUT_DIR.exists():
        for child in sorted(OUT_DIR.rglob("*"), reverse=True):
            if child.is_file():
                child.unlink()
            else:
                child.rmdir()
    OUT_DIR.mkdir(parents=True, exist_ok=True)

    table_assets, record_total = build_tables()
    text_assets, text_total = build_texts()
    map_assets, exit_total, map_total = build_maps()
    event_assets = build_eventdata()

    manifest = {
        "schema": 1,
        "base": BASE_NAME,
        "assets": {**table_assets, **text_assets, **map_assets, **event_assets},
    }
    manifest_bytes = json.dumps(
        manifest, sort_keys=True, ensure_ascii=False, indent=1
    ).encode("utf-8")
    (OUT_DIR / "manifest.json").write_bytes(manifest_bytes)

    # manifest hash 与文件实际 SHA-256 一致性校验
    for key, entry in manifest["assets"].items():
        if key.startswith("tables/"):
            path = OUT_DIR / f"{key}.bin"
        elif key.startswith("text/"):
            path = OUT_DIR / f"{key}.bin"
        elif key.startswith("maps/"):
            path = OUT_DIR / f"{key}.qmap"
        elif key == "maps_index":
            path = OUT_DIR / "maps" / "index.bin"
        else:
            path = OUT_DIR / f"{key}.bin"
        actual = sha256(path.read_bytes())
        if actual != entry["hash"]:
            raise ValueError(f"{key}: manifest hash mismatch: {actual} != {entry['hash']}")

    total_size = sum(p.stat().st_size for p in OUT_DIR.rglob("*") if p.is_file())
    manifest_digest = sha256((OUT_DIR / "manifest.json").read_bytes())
    print(
        f"tables={len(table_assets)} records_total={record_total:,} | "
        f"text: zh-Hans={text_assets['text/zh-Hans']['count']:,} en={text_assets['text/en']['count']:,} | "
        f"maps={map_total} exits_total={exit_total} | eventdata records={event_assets['eventdata']['record_count']:,}"
    )
    print(f"output_total_size={total_size:,} bytes ({total_size / 1024 / 1024:.2f} MiB)")
    print(f"manifest_sha256={manifest_digest}")


if __name__ == "__main__":
    main()
