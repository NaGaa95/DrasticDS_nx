#!/usr/bin/env python3
"""Compile the GPU's 3D shaders (source/gpu3d) for OpenGL ES, Vulkan and Deko3D into one C header."""
from __future__ import annotations
import argparse
from pathlib import Path
import subprocess
import tempfile

PROGRAMS = (
    ("polygon_vertex", "vert", ("polygon.vert",), ""),
    ("solid_fragment", "frag", ("common.glsl", "polygon.frag"), "#define SOLID\n"),
    ("blend_fragment", "frag", ("common.glsl", "polygon.frag"), ""),
    ("screen_vertex", "vert", ("screen.vert",), ""),
    ("screen_fragment", "frag", ("common.glsl", "screen.frag"), ""),
)

PROLOGUES = {
    "gl": """#version 320 es
precision highp float;
precision highp int;
precision highp sampler2D;
precision highp sampler2DArray;
precision highp usampler2D;
#define CONSTANTS(n) layout(std140, binding = n)
#define TEXTURE(n) layout(binding = n)
#define VERTEX_INDEX gl_VertexID
#define CLIP(p) vec4(p.x, -p.y, p.z * 2.0 - p.w, p.w)
""",
    "vk": """#version 450
#define CONSTANTS(n) layout(std140, set = 0, binding = n)
#define TEXTURE(n) layout(set = 0, binding = n + 2)
#define VERTEX_INDEX gl_VertexIndex
#define CLIP(p) vec4(p.x, -p.y, p.z, p.w)
""",
    "dk": """#version 460
#define CONSTANTS(n) layout(std140, binding = n)
#define TEXTURE(n) layout(binding = n)
#define VERTEX_INDEX gl_VertexID
#define CLIP(p) p
""",
}


def compose(source: Path, api: str, files: tuple[str, ...], defines: str) -> str:
    return PROLOGUES[api] + "#define FRAGMENT_POSITION gl_FragCoord.xy\n" + defines + "".join(
        (source / name).read_text(encoding="utf-8") for name in files)


def run(command: list[str], name: str) -> None:
    result = subprocess.run(command, capture_output=True, text=True)
    if result.returncode:
        raise SystemExit(f"{name}: compilation failed\n{result.stdout}{result.stderr}")


def array(kind: str, name: str, values, per_line: int, form: str) -> str:
    rows = (", ".join(form.format(v) for v in values[i:i + per_line]) for i in range(0, len(values), per_line))
    return f"static const {kind} {name}[] = {{\n" + "".join(f"  {row},\n" for row in rows) + "};\n"


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--output", type=Path, required=True, help="the header to write")
    parser.add_argument("--glslang", type=Path)
    parser.add_argument("--uam", type=Path)
    args = parser.parse_args()
    source = Path(__file__).resolve().parents[1] / "source" / "gpu3d"
    text = {"gl": "", "vk": "", "dk": ""}
    with tempfile.TemporaryDirectory(prefix="drastic-gpu3d-") as temp:
        for name, stage, files, defines in PROGRAMS:
            data = compose(source, "gl", files, defines).encode() + b"\0"
            text["gl"] += array("char", f"gpu3d_gl_{name}", data, 24, "{}")
            for api, tool in (("vk", args.glslang), ("dk", args.uam)):
                if not tool:
                    continue
                shader, output = Path(temp) / f"{name}.{stage}", Path(temp) / f"{name}.{api}"
                shader.write_text(compose(source, api, files, defines), encoding="utf-8", newline="\n")
                if api == "vk":
                    run([str(tool), "-V", "-S", stage, "-o", str(output), str(shader)], name)
                    raw = output.read_bytes()
                    words = [int.from_bytes(raw[i:i + 4], "little") for i in range(0, len(raw), 4)]
                    text[api] += array("uint32_t", f"gpu3d_vk_{name}", words, 8, "0x{:08x}")
                else:
                    run([str(tool), "-s", stage, "-o", str(output), str(shader)], name)
                    text[api] += "__attribute__((aligned(256)))\n" + array(
                        "uint8_t", f"gpu3d_dk_{name}", output.read_bytes(), 24, "{}")
    args.output.parent.mkdir(parents=True, exist_ok=True)
    args.output.write_text(
        "#pragma once\n#include <stdint.h>\n" +
        "".join(f"\n#ifdef GPU3D_SHADERS_{api.upper()}\n{body}#endif\n" for api, body in text.items()),
        encoding="utf-8", newline="\n")


if __name__ == "__main__":
    main()
