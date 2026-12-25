#!/usr/bin/env python3
"""把 data/models.json 内嵌成 src/models_data.h（C 字符串字面量）。

用法：python3 tools/gen_models.py
改完 data/models.json 后运行；Makefile 已把它加进生成依赖，make 会自动重建。
"""
import json
import os
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SRC = os.path.join(ROOT, "data", "models.json")
DST = os.path.join(ROOT, "src", "models_data.h")


def main() -> int:
    with open(SRC, "r", encoding="utf-8") as f:
        data = json.load(f)
    # 校验：id 必填且唯一；match 数组可省（缺省用 id）
    ids = set()
    for m in data.get("models", []):
        mid = m.get("id")
        if not mid:
            print("models.json: 有条目缺少 id", file=sys.stderr)
            return 1
        if mid in ids:
            print(f"models.json: id 重复 {mid}", file=sys.stderr)
            return 1
        ids.add(mid)

    text = json.dumps(data, ensure_ascii=False, indent=2)
    lines = text.splitlines()
    with open(DST, "w", encoding="utf-8") as out:
        out.write("/* 自动生成：data/models.json -> src/models_data.h\n")
        out.write(" * 改数据请改 data/models.json 后运行 python3 tools/gen_models.py。 */\n")
        out.write("#ifndef PW_MODELS_DATA_H\n#define PW_MODELS_DATA_H\n\n")
        out.write("static const char PW_MODELS_JSON[] =\n")
        for i, line in enumerate(lines):
            esc = line.replace("\\", "\\\\").replace('"', '\\"')
            out.write('    "%s\\n"' % esc)
            if i == len(lines) - 1:
                out.write(";\n")
            else:
                out.write("\n")
        out.write("\n#endif /* PW_MODELS_DATA_H */\n")
    print(f"已生成 {DST}（{len(data.get('models', []))} 个型号）")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
