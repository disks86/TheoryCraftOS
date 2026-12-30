#!/usr/bin/env python3
# Writes the JPEG files of NvTegraJpegTest into tests/data/NvTegra/ (Pillow): one picture per sampling the engine is given, one with restart
# markers, one with optimised Huffman tables, a Motion JPEG frame without DHT (the T.81 K.3 tables), and a progressive file for the CPU.
#   python3 -I src/Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/make_jpeg_test_data.py
import io, os, random
from PIL import Image

root = os.path.dirname(os.path.abspath(__file__))
out = os.path.abspath(os.path.join(root, '..', '..', '..', '..', '..', 'tests', 'data', 'NvTegra'))
os.makedirs(out, exist_ok=True)


def picture(w, h, seed):
    rnd = random.Random(seed)
    im = Image.new('RGB', (w, h))
    px = im.load()
    for y in range(h):
        for x in range(w):
            r = (x * 255) // max(1, w - 1)
            g = (y * 255) // max(1, h - 1)
            b = 255 if ((x // 6) + (y // 6)) % 2 else 40
            n = rnd.randint(-20, 20)
            px[x, y] = (max(0, min(255, r + n)), max(0, min(255, g - n)), max(0, min(255, b + n)))
    return im


def save(name, im, **kw):
    path = os.path.join(out, name)
    im.save(path, 'JPEG', **kw)
    return path


save('jpeg_420.jpg', picture(100, 75, 1), quality=85, subsampling=2)
save('jpeg_422.jpg', picture(99, 64, 2), quality=90, subsampling=1)
save('jpeg_444.jpg', picture(64, 40, 3), quality=92, subsampling=0)
save('jpeg_grey.jpg', picture(77, 50, 4).convert('L'), quality=80)
save('jpeg_restart.jpg', picture(120, 80, 5), quality=75, subsampling=2, restart_marker_blocks=5)
save('jpeg_optimized.jpg', picture(48, 48, 6), quality=70, subsampling=2, optimize=True)
save('jpeg_progressive.jpg', picture(40, 32, 7), quality=80, progressive=True)

# Motion JPEG: a baseline frame with the standard tables, its DHT segments taken out.
buf = io.BytesIO()
picture(64, 48, 8).save(buf, 'JPEG', quality=60, subsampling=2)
data = buf.getvalue()
result = bytearray(data[:2])
i = 2
while i < len(data):
    marker = data[i + 1]
    if marker == 0xda:
        result += data[i:]
        break
    length = (data[i + 2] << 8) | data[i + 3]
    if marker != 0xc4:
        result += data[i:i + 2 + length]
    i += 2 + length
with open(os.path.join(out, 'jpeg_mjpeg.jpg'), 'wb') as f:
    f.write(result)
print('written to', out)
