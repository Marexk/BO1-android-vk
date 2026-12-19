import sys, struct

spv_path, out_hdr, sym_name = sys.argv[1], sys.argv[2], sys.argv[3]
data = open(spv_path, "rb").read()
assert len(data) % 4 == 0, "SPIR-V size must be multiple of 4"
words = struct.unpack(f"<{len(data)//4}I", data)

with open(out_hdr, "w", encoding="utf-8") as f:
    f.write("#pragma once\n#include <cstdint>\n\n")
    f.write(f"alignas(4) static const uint32_t {sym_name}[] = {{\n")
    for i in range(0, len(words), 8):
        chunk = ", ".join(f"0x{w:08x}u" for w in words[i:i+8])
        f.write(f"    {chunk},\n")
    f.write("};\n")
