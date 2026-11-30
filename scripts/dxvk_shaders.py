"""Generate DXVK's embedded SPIR-V headers with the NDK's glslc + spirv-val.

Equivalent of nfsu2-recompiled ports/dxvk_android/shaders.py, which needs
glslangValidator --vn: here glslc compiles each shader for Vulkan 1.1,
spirv-val validates it, and the header is written as the same
`const uint32_t <stem>[] = {...};` array glslangValidator emits.

  python scripts/dxvk_shaders.py work/dxvk-source
"""
import os, pathlib, struct, subprocess, sys

root = pathlib.Path(sys.argv[1]).resolve()
ndk = pathlib.Path(os.environ.get("ANDROID_NDK", os.path.join(os.environ.get("LOCALAPPDATA", ""), "Android", "Sdk", "ndk", "28.2.13676358")))
tools = ndk / "shader-tools" / "windows-x86_64"
glslc, spirv_val = tools / "glslc.exe", tools / "spirv-val.exe"
out = root / "generated"
out.mkdir(exist_ok=True)
stages = {".comp": "compute", ".frag": "fragment", ".vert": "vertex", ".geom": "geometry"}
count = 0
for directory in ("src/dxvk/shaders", "src/dxvk/hud/shaders", "src/d3d9/shaders"):
    for shader in sorted((root / directory).iterdir()):
        if shader.suffix not in stages:
            continue
        spv = out / (shader.stem + ".spv")
        subprocess.run([str(glslc), "--target-env=vulkan1.1", f"-fshader-stage={stages[shader.suffix]}",
                        "-I", str(shader.parent), str(shader), "-o", str(spv)], check=True)
        subprocess.run([str(spirv_val), "--target-env", "vulkan1.1", str(spv)], check=True)
        words = struct.unpack(f"<{spv.stat().st_size // 4}I", spv.read_bytes())
        lines = [", ".join(f"0x{w:08x}" for w in words[i:i + 8]) for i in range(0, len(words), 8)]
        (out / (shader.stem + ".h")).write_text(
            "#pragma once\n#include <stdint.h>\nconst uint32_t %s[] = {\n\t%s\n};\n" % (shader.stem, ",\n\t".join(lines)))
        count += 1
print(f"{count} built-in shaders generated and validated for Vulkan 1.1")
