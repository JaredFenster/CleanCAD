"""Exact model pixels for UI comparisons, excluding the view cube's small corner overlay.

BMP is written by Qt itself, so these checks need no image-library dependency. D3D11 can vary a few view-cube text pixels
by one shade between otherwise identical frames; the model pixels must still match exactly.
"""
from pathlib import Path
import struct
import cleancad as cc


def capture_model_pixels(path):
    path = str(Path(path).with_suffix(".bmp"))
    cc.app.wait(50)
    cc.app.screenshot(path)
    data = Path(path).read_bytes()
    assert data[:2] == b"BM"
    offset = struct.unpack_from("<I", data, 10)[0]
    width, height = struct.unpack_from("<ii", data, 18)
    bits, compression = struct.unpack_from("<HI", data, 28)
    assert width > 0 and bits in (24, 32) and compression == 0, (width, height, bits, compression)
    pixel = bits // 8
    stride = ((width * bits + 31) // 32) * 4
    rows = []
    for y in range(abs(height)):
        top_y = abs(height) - 1 - y if height > 0 else y
        # The default cube is 150 px, with a 10 px margin. Keep all remaining model pixels, including the rest of each row.
        columns = max(0, width - 180) if top_y < 180 else width
        rows.append(data[offset + y * stride:offset + y * stride + columns * pixel])
    return width, height, bits, b"".join(rows)
