#!/usr/bin/env python3
"""计算 Metalio E-Ink4-Plus 的 LVGL 布局实际像素（UiSx/UiSy）。"""

import argparse
import re
from pathlib import Path

ROOT = Path(__file__).resolve().parents[4]
CONFIG = ROOT / "main/boards/metalio-e-ink4-plus/config.h"
REF_W, REF_H = 480, 800


def read_config():
    values = {}
    if CONFIG.is_file():
        text = CONFIG.read_text(encoding="utf-8", errors="replace")
        for key in ("DISPLAY_WIDTH", "DISPLAY_HEIGHT",
                    "DISPLAY_CONTENT_LEFT_INSET", "DISPLAY_CONTENT_RIGHT_INSET",
                    "DISPLAY_CONTENT_TOP_INSET", "DISPLAY_CONTENT_BOTTOM_INSET"):
            match = re.search(rf"#define\s+{key}\s+(\d+)", text)
            if match:
                values[key] = int(match.group(1))
    defaults = {"DISPLAY_WIDTH": 684, "DISPLAY_HEIGHT": 1216,
                "DISPLAY_CONTENT_LEFT_INSET": 2, "DISPLAY_CONTENT_RIGHT_INSET": 2,
                "DISPLAY_CONTENT_TOP_INSET": 2, "DISPLAY_CONTENT_BOTTOM_INSET": 2}
    return {**defaults, **values}


def uisx(n, content_w):
    return (n * content_w + REF_W // 2) // REF_W


def uisy(n, content_h):
    return (n * content_h + REF_H // 2) // REF_H


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("values", nargs="*", type=int, help="397 逻辑源值，输出 UiSx 与 UiSy 换算")
    parser.add_argument("--sx", action="store_true", help="只输出 UiSx")
    parser.add_argument("--sy", action="store_true", help="只输出 UiSy")
    args = parser.parse_args()

    cfg = read_config()
    w = cfg["DISPLAY_WIDTH"] - cfg["DISPLAY_CONTENT_LEFT_INSET"] - cfg["DISPLAY_CONTENT_RIGHT_INSET"]
    h = cfg["DISPLAY_HEIGHT"] - cfg["DISPLAY_CONTENT_TOP_INSET"] - cfg["DISPLAY_CONTENT_BOTTOM_INSET"]

    print(f"DISPLAY: {cfg['DISPLAY_WIDTH']}x{cfg['DISPLAY_HEIGHT']}  CONTENT: {w}x{h}")
    print(f"UiSx(n) = (n * {w} + 240) / {REF_W};  UiSy(n) = (n * {h} + 400) / {REF_H}")
    if args.values:
        print("src\tUiSx\tUiSy")
        for n in args.values:
            sx, sy = uisx(n, w), uisy(n, h)
            if args.sx:
                print(f"{n}\t{sx}")
            elif args.sy:
                print(f"{n}\t{sy}")
            else:
                print(f"{n}\t{sx}\t{sy}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
