"""Embed the offline transfer page in the application slot."""

from pathlib import Path
import zlib

Import("env")

project = Path(env.subst("$PROJECT_DIR"))
target = Path(env.subst("$BUILD_DIR")) / "web_data.h"
assets_dir = project / "assets"
off_image = (assets_dir / "default-off.gray").read_bytes()


def dither_image(gray, width=568, height=758):
    # The embedded default uses the same ordered dither as uploaded images.
    bayer = ((0, 8, 2, 10), (12, 4, 14, 6), (3, 11, 1, 9), (15, 7, 13, 5))
    luminance = (0, 255, 85, 170)
    width_bytes = width // 4
    lookup = [
        [sum(int(luminance[(packed >> (6 - 2 * x)) & 3] > threshold * 16 + 8)
             << (6 - 2 * x) for x, threshold in enumerate(row)) for packed in range(256)]
        for row in bayer
    ]
    return bytes(lookup[(i // width_bytes) % 4][packed] for i, packed in enumerate(gray))


for name, raw in (
    ("unifont.z", (assets_dir / "unifont.bin").read_bytes()),
    ("default-off.z", off_image),
    ("default-off-dither.z", dither_image(off_image)),
    ("default-lock.z", (assets_dir / "default-lock.gray").read_bytes()),
    ("default-lock-dither.z", dither_image((assets_dir / "default-lock.gray").read_bytes()[:568 * 758 // 4])),
    ("default-cover.z", (assets_dir / "default-cover.gray").read_bytes()),
    ("default-cover-dither.z", dither_image((assets_dir / "default-cover.gray").read_bytes(), 104, 141)),
):
    compressed = assets_dir / name
    data = zlib.compress(raw, 9)
    if not compressed.exists() or compressed.read_bytes() != data:
        compressed.write_bytes(data)

web = project.parent / "web"
assets = {
    "WebPage": web / "index.html",
    "EpubImages": (web / "epub/jszip.min.js").read_bytes() + b";\n" +
                  (web / "epub/prepare.js").read_bytes() + b"\nwindow.prepareEpubImages = prepareEpub;\n",
    "FontBake": web / "font/font-bake.mjs",
    "TxtToc": web / "txt-toc.mjs",
}
declarations = []
for name, path in assets.items():
    data = path if isinstance(path, bytes) else path.read_bytes()
    lines = [
        ", ".join(f"0x{byte:02x}" for byte in data[index:index + 24])
        for index in range(0, len(data), 24)
    ]
    declarations.append(f"const uint8_t {name}[] PROGMEM = {{\n" + ",\n".join(lines) + "\n};\n")
source = "\n".join(declarations)
target.parent.mkdir(parents=True, exist_ok=True)
if not target.exists() or target.read_text(encoding="ascii") != source:
    target.write_text(source, encoding="ascii")
env.Append(CPPPATH=[str(target.parent)])
