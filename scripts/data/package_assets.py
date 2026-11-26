#!/usr/bin/env python3
"""生成模块内置静态数据资产。

raw 基线方案（docs/refactor/static-data-raw.md）：
- 表/文本/地图/eventdata 全部由 build_raw_base.py 从 apk/static-data/raw 生成到
  module/app/src/main/assets/static-raw/base/。
- 仅保留一个派生回退 JSON：tables/QUESTS.json（QUESTS 仅 Kotlin 派生消费，不在
  100 表 catalog）；MAPINFOBASE 回退已删除，raw 未准备时读取方拿 null，HTTP 返回 503。
"""
from __future__ import annotations

import shutil
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
JSON_DIR = ROOT / "apk" / "static-data" / "json"
ASSET_DIR = ROOT / "module" / "app" / "src" / "main" / "assets"
LEGACY_DIR = ASSET_DIR / "static-data"
FALLBACK_DIR = ASSET_DIR / "static-fallback"
FALLBACK_TABLES = ["QUESTS"]

sys.path.insert(0, str(Path(__file__).resolve().parent))
from build_raw_base import main as build_raw_base  # noqa: E402


def main() -> None:
    build_raw_base()

    if LEGACY_DIR.exists():
        shutil.rmtree(LEGACY_DIR)

    tables_dir = FALLBACK_DIR / "tables"
    if FALLBACK_DIR.exists():
        shutil.rmtree(FALLBACK_DIR)
    tables_dir.mkdir(parents=True)

    for name in FALLBACK_TABLES:
        src = JSON_DIR / "tables" / f"{name}.json"
        if src.exists():
            shutil.copy(src, tables_dir / f"{name}.json")
        else:
            raise SystemExit(f"fallback table missing: {src}")

    total = sum(f.stat().st_size for f in FALLBACK_DIR.rglob("*") if f.is_file())
    print(f"raw base generated; fallback assets: {len(FALLBACK_TABLES)} tables, {total:,} bytes")


if __name__ == "__main__":
    main()
