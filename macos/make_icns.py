# make_icns.py - 生成 macOS 的 AppIcon.icns
# 视觉沿用 Windows 版的「深色圆角 + 双向箭头」，箭头改用面板的琥珀强调色
import io
import struct
from PIL import Image, ImageDraw

S = 4096          # 4x 超采样（1024 逻辑尺寸）
BASE = 1024
K = S / BASE


def px(v):
    return int(round(v * K))


def make_icon():
    img = Image.new("RGBA", (S, S), (0, 0, 0, 0))

    # macOS Big Sur 起的图标安全区：圆角方块约占画布 80%
    margin = px(100)
    side = S - margin * 2
    radius = int(side * 0.2237)

    box = [margin, margin, margin + side - 1, margin + side - 1]

    # 竖向渐变底：#2E3440 -> #12151B
    top, bot = (46, 52, 64), (18, 21, 27)
    grad = Image.new("RGB", (S, S))
    gd = ImageDraw.Draw(grad)
    for y in range(S):
        t = y / (S - 1)
        gd.line([(0, y), (S, y)],
                fill=tuple(int(top[i] + (bot[i] - top[i]) * t) for i in range(3)))

    mask = Image.new("L", (S, S), 0)
    ImageDraw.Draw(mask).rounded_rectangle(box, radius=radius, fill=255)
    img.paste(grad, (0, 0), mask)

    d = ImageDraw.Draw(img)

    # 顶部内高光，模拟玻璃边缘
    d.rounded_rectangle([box[0] + px(2), box[1] + px(2), box[2] - px(2), box[3] - px(2)],
                        radius=radius - px(2), outline=(255, 255, 255, 26), width=px(3))

    AMBER = (255, 176, 32, 255)

    def arrow(y, direction):
        """direction=1 向右, -1 向左"""
        cx = S / 2
        w = side * 0.56
        th = side * 0.082
        head = side * 0.21
        hh = side * 0.155
        x0, x1 = cx - w / 2, cx + w / 2
        if direction > 0:
            pts = [(x0, y - th / 2), (x1 - head, y - th / 2), (x1 - head, y - hh),
                   (x1, y), (x1 - head, y + hh), (x1 - head, y + th / 2), (x0, y + th / 2)]
        else:
            pts = [(x1, y - th / 2), (x0 + head, y - th / 2), (x0 + head, y - hh),
                   (x0, y), (x0 + head, y + hh), (x0 + head, y + th / 2), (x1, y + th / 2)]
        d.polygon(pts, fill=AMBER)

    cy = S / 2
    arrow(cy - side * 0.145, 1)
    arrow(cy + side * 0.145, -1)

    return img


def write_icns(path, big):
    sizes = [
        ("icp4", 16), ("icp5", 32), ("icp6", 64),
        ("ic07", 128), ("ic08", 256), ("ic09", 512), ("ic10", 1024),
        ("ic11", 32), ("ic12", 64), ("ic13", 256), ("ic14", 512),
    ]
    entries = []
    for typ, sz in sizes:
        buf = io.BytesIO()
        big.resize((sz, sz), Image.LANCZOS).save(buf, "PNG")
        entries.append((typ.encode(), buf.getvalue()))

    total = 8 + sum(8 + len(data) for _, data in entries)
    out = bytearray(b"icns")
    out += struct.pack(">I", total)
    for typ, data in entries:
        out += typ + struct.pack(">I", 8 + len(data)) + data
    open(path, "wb").write(out)
    return total


big = make_icon()
big.resize((256, 256), Image.LANCZOS).save("icon_preview.png")
size = write_icns("AppIcon.icns", big)
print(f"AppIcon.icns 已生成: {size} bytes")
