#!/usr/bin/env python3
"""Compile open MAKO compute shaders (source/lsfg/shaders) to Deko3D DKSH into one C header."""
from __future__ import annotations
import argparse
from pathlib import Path
import subprocess
import tempfile

PROGRAMS = (
    ("scale", "mako_scale_csh.glsl", ""),
    ("smaa_edges", "mako_smaa_csh.glsl", "#define MAKO_SMAA_EDGES 1\n"),
    ("smaa_weights", "mako_smaa_csh.glsl", "#define MAKO_SMAA_WEIGHTS 1\n"),
    ("smaa_blend", "mako_smaa_csh.glsl", "#define MAKO_SMAA_BLEND 1\n"),
)


def insert_define(src: str, define: str) -> str:
    if not define:
        return src
    first_nl = src.find("\n")
    if first_nl >= 0 and src.startswith("#version"):
        return src[: first_nl + 1] + define + src[first_nl + 1 :]
    return define + src


def run(command: list[str], name: str) -> None:
    result = subprocess.run(command, capture_output=True, text=True)
    if result.returncode:
        raise SystemExit(f"mako_{name}: compilation failed\n{result.stdout}{result.stderr}")


def array(name: str, data: bytes, per_line: int = 24) -> str:
    rows = (", ".join(str(b) for b in data[i : i + per_line]) for i in range(0, len(data), per_line))
    return (
        "__attribute__((aligned(256)))\n"
        f"static const uint8_t {name}[] = {{\n"
        + "".join(f"  {row},\n" for row in rows)
        + "};\n"
    )


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--output", type=Path, required=True, help="header path to write")
    parser.add_argument("--uam", type=Path, required=True, help="path to uam")
    args = parser.parse_args()
    source_dir = Path(__file__).resolve().parents[1] / "source" / "lsfg" / "shaders"
    parts = ["#pragma once\n#include <stdint.h>\n\n"]
    with tempfile.TemporaryDirectory(prefix="drastic-mako-") as temp:
        for name, filename, define in PROGRAMS:
            glsl = insert_define((source_dir / filename).read_text(encoding="utf-8"), define)
            src_path = Path(temp) / f"mako_{name}.comp"
            out_path = Path(temp) / f"mako_{name}.dksh"
            src_path.write_text(glsl, encoding="utf-8", newline="\n")
            run([str(args.uam), "-s", "comp", "-o", str(out_path), str(src_path)], name)
            parts.append(array(f"mako_dk_{name}", out_path.read_bytes()))
    args.output.parent.mkdir(parents=True, exist_ok=True)
    args.output.write_text("".join(parts), encoding="utf-8", newline="\n")


if __name__ == "__main__":
    main()
