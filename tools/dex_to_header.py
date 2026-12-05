#!/usr/bin/env python3
import sys
from pathlib import Path

def main() -> int:
    if len(sys.argv) != 3:
        print(f"Usage: {sys.argv[0]} <input.dex> <output.h>", file=sys.stderr)
        return 1

    dex_path = Path(sys.argv[1])
    out_path = Path(sys.argv[2])
    data = dex_path.read_bytes()

    out_path.parent.mkdir(parents=True, exist_ok=True)
    lines = [
        "#pragma once",
        "#include <cstddef>",
        "#include <cstdint>",
        "",
        f"static const uint8_t kOverlayDexBytes[{len(data)}] = {{",
    ]
    for i in range(0, len(data), 16):
        chunk = ", ".join(f"0x{b:02x}" for b in data[i:i+16])
        lines.append(f"    {chunk},")
    lines.append("};")
    lines.append(f"static constexpr size_t kOverlayDexSize = {len(data)};")
    lines.append("")

    out_path.write_text("\n".join(lines), encoding="utf-8")
    print(f"Generated {out_path} ({len(data)} bytes)")
    return 0

if __name__ == "__main__":
    raise SystemExit(main())
