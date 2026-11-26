#!/usr/bin/env python3
"""TEXT_ID_FIELDS 双向对拍：Kotlin 映射 ↔ 离线导出映射 ↔ 离线表 JSON 内容。

校验三件事（全部离线完成，不需要设备）：
1. `module/app/src/main/java/com/inotia4/qol/RawStaticData.kt` 的 `TEXT_ID_FIELDS`
   与 `scripts/data/export_tables.py` 的映射逐表逐偏移一致（运行时注入与离线
   导出必须同源，否则 raw 直读表 JSON 与离线参考 JSON 字段集漂移）。
2. `apk/static-data/json/tables/<T>.json` 中每个 `text_<offset>` 字段的值等于
   按 raw（game.dat + memorytext_zhhans）重导出的文本（命中规则：文本 id 在
   范围内且记录非空）。
3. 离线 JSON 中不存在映射之外的 text_* 字段。

用法：
    uv run python scripts/data/check_text_fields.py
"""
from __future__ import annotations

import json
import re
import struct
import sys
from pathlib import Path

SCRIPTS_DATA = Path(__file__).resolve().parent
sys.path.insert(0, str(SCRIPTS_DATA))
sys.path.insert(0, str(SCRIPTS_DATA / "vendor"))

from export_tables import TEXT_ID_FIELDS  # noqa: E402
from inotia_resources import (  # noqa: E402
    TABLE_NAMES,
    parse_excel_tables,
    parse_memorytext_blob,
    parse_table_records,
)

ROOT = SCRIPTS_DATA.parents[1]
RAW_DIR = ROOT / "apk" / "static-data" / "raw"
JSON_TABLES_DIR = ROOT / "apk" / "static-data" / "json" / "tables"
KOTLIN_FILE = (
    ROOT / "module" / "app" / "src" / "main" / "java" / "com" / "inotia4" / "qol"
    / "RawStaticData.kt"
)

_KOTLIN_ENTRY_RE = re.compile(r'"([A-Z0-9_]+)"\s+to\s+intArrayOf\(([\d, ]*)\)')


def parse_kotlin_fields(text: str) -> dict[str, list[int]]:
    """抓取 RawStaticData.kt 的 TEXT_ID_FIELDS 块内条目。"""
    start = text.index("val TEXT_ID_FIELDS = mapOf(")
    end = text.index(")", text.index("intArrayOf", start))
    # 块终点：mapOf( 之后第一个单独的 `)` 行
    block_end = text.index("\n    )", start)
    block = text[start:block_end]
    fields: dict[str, list[int]] = {}
    for match in _KOTLIN_ENTRY_RE.finditer(block):
        offsets = [int(v) for v in match.group(2).split(",") if v.strip()]
        fields[match.group(1)] = offsets
    return fields


def expected_text(record: bytes, offsets: list[int], text_records: list[str]) -> dict[str, str]:
    out: dict[str, str] = {}
    for off in offsets:
        if off + 2 > len(record):
            continue
        tid = struct.unpack_from("<H", record, off)[0]
        if 0 <= tid < len(text_records) and text_records[tid]:
            out[f"text_{off}"] = text_records[tid]
    return out


def main() -> int:
    kotlin_fields = parse_kotlin_fields(KOTLIN_FILE.read_text(encoding="utf-8"))

    failures: list[str] = []

    if kotlin_fields != TEXT_ID_FIELDS:
        only_kotlin = sorted(set(kotlin_fields) - set(TEXT_ID_FIELDS))
        only_python = sorted(set(TEXT_ID_FIELDS) - set(kotlin_fields))
        mismatched = sorted(
            t for t in set(kotlin_fields) & set(TEXT_ID_FIELDS)
            if kotlin_fields[t] != TEXT_ID_FIELDS[t]
        )
        if only_kotlin:
            failures.append(f"仅 Kotlin 有映射: {only_kotlin}")
        if only_python:
            failures.append(f"仅离线导出有映射: {only_python}")
        if mismatched:
            failures.append(
                f"偏移不一致: {[(t, kotlin_fields[t], TEXT_ID_FIELDS[t]) for t in mismatched]}"
            )

    text_records = parse_memorytext_blob(
        (RAW_DIR / "memorytext_zhhans.dat.bin").read_bytes()
    )
    blob = (RAW_DIR / "game.dat.bin").read_bytes()
    tables = parse_excel_tables(blob)

    checked_records = 0
    for name, offsets in sorted(TEXT_ID_FIELDS.items()):
        path = JSON_TABLES_DIR / f"{name}.json"
        if not path.is_file():
            failures.append(f"{name}: 离线 JSON 缺失 {path.relative_to(ROOT)}")
            continue
        index = next(i for i, n in TABLE_NAMES.items() if n == name)
        parsed = parse_table_records(tables[index])
        if parsed is None:
            failures.append(f"{name}: raw 表解析为空，无法对拍")
            continue
        record_count, record_size, body = parsed
        offline = json.loads(path.read_text(encoding="utf-8"))
        offline_records = offline.get("records", [])
        if len(offline_records) != min(record_count, len(body) // record_size):
            failures.append(
                f"{name}: 记录数不一致 offline={len(offline_records)} "
                f"raw={min(record_count, len(body) // record_size)}"
            )
            continue
        injected = 0
        for i, entry in enumerate(offline_records):
            rec = body[i * record_size:(i + 1) * record_size]
            want = expected_text(rec, offsets, text_records)
            got = {k: v for k, v in entry.items() if k.startswith("text_")}
            unknown = set(got) - {f"text_{o}" for o in offsets}
            if unknown:
                failures.append(f"{name}[{i}]: 映射外 text 字段 {sorted(unknown)}")
            if got != want:
                failures.append(
                    f"{name}[{i}]: text 字段不一致 want_keys={sorted(want)} got_keys={sorted(got)}"
                )
                continue
            injected += len(want)
            checked_records += 1
        print(f"  {name}: records={len(offline_records)} offsets={offsets} injected={injected}")

    if failures:
        print(f"\nFAIL: {len(failures)} 处不一致")
        for line in failures[:20]:
            print(f"  - {line}")
        return 1
    print(f"\nOK: Kotlin 映射 {len(kotlin_fields)} 表与离线导出一致；"
          f"{checked_records} 条记录 text_<offset> 与 raw 重导出一致")
    return 0


if __name__ == "__main__":
    sys.exit(main())
