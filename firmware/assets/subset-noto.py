from pathlib import Path
import argparse
from fontTools.ttLib import TTFont
from fontTools import subset

parser = argparse.ArgumentParser(description="Build the Y1 Noto Sans CJK SC font subset")
parser.add_argument("collection", type=Path, help="Path to NotoSansCJK-Regular.ttc")
collection = parser.parse_args().collection
font = TTFont(collection, fontNumber=2)
assert " SC" in font["name"].getDebugName(1), font["name"].getDebugName(1)
characters = set(range(32, 0x2500)) | set(range(0x3000, 0x3100)) | set(range(0xff00, 0xffef))
for high in range(0xa1, 0xf8):
    for low in range(0xa1, 0xff):
        try:
            characters.add(ord(bytes((high, low)).decode("gb2312")))
        except UnicodeDecodeError:
            pass
options = subset.Options()
options.layout_features = []
subsetter = subset.Subsetter(options=options)
subsetter.populate(unicodes=characters)
subsetter.subset(font)
out = Path(__file__).with_name("noto_sc.otf")
font.save(out)
print(out, out.stat().st_size, len(font.getBestCmap()))
