from pathlib import Path
import struct
codes = []
for hi in range(0x81, 0xff):
    for lo in range(0x40, 0xff):
        if lo == 0x7f:
            continue
        try:
            codes.append(ord(bytes((hi, lo)).decode("gbk")))
        except UnicodeDecodeError:
            codes.append(0xfffd)
Path(__file__).with_name("gbk.bin").write_bytes(struct.pack("<" + "H" * len(codes), *codes))
