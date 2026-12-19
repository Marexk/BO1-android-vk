"""Stage MisaDev4 sources for the ARMv7 Clang build without changing the checkout."""
from pathlib import Path
import sys

source = Path(sys.argv[1]).resolve()
target = Path(__file__).resolve().parents[1] / "build" / "misa-layout"
patches = {
    "src/game_mp/g_scr_main_mp.h": (
        b"enum objectiveState_t;", b"enum objectiveState_t : __int32;"
    ),
    # Clang reuses tail padding in this runtime-only class (not a FastFile struct).
    "src/physics/phys_colgeom.h": (
        b"static_assert(sizeof(gjk_partition_t) == 112);",
        b"static_assert(sizeof(gjk_partition_t) == 96);"
    ),
}
for name, dest in (("src", "engine"), ("tl", "tl"), ("DemonWare", "DemonWare")):
    root = source / name
    if not root.is_dir():
        sys.exit(f"Missing engine directory: {root}")
    for path in root.rglob("*"):
        if not path.is_file():
            continue
        data = path.read_bytes()
        key = path.relative_to(source).as_posix()
        if key in patches:
            old, new = patches.pop(key)
            if data.count(old) != 1:
                sys.exit(f"Unexpected engine revision in {key}")
            data = data.replace(old, new)
        out = target / dest / path.relative_to(root)
        if not out.exists() or out.read_bytes() != data:
            out.parent.mkdir(parents=True, exist_ok=True)
            out.write_bytes(data)
if patches:
    sys.exit(f"Missing engine headers: {list(patches)}")
