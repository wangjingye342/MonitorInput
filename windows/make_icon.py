# make_icon.py - 生成 app.ico（深色圆角底 + 白色双向箭头），供 windres 嵌入 exe
from PIL import Image, ImageDraw

S = 1024  # 先画大图再缩小，得到平滑边缘


def draw_icon(size):
    img = Image.new("RGBA", (size, size), (0, 0, 0, 0))
    d = ImageDraw.Draw(img)
    pad = int(size * 0.06)
    r = int(size * 0.22)
    d.rounded_rectangle([pad, pad, size - pad - 1, size - pad - 1], radius=r, fill=(32, 38, 48, 255))

    def arrow(y, direction):
        """direction=1 向右, -1 向左"""
        cx = size / 2
        w = size * 0.46          # 箭头总长
        th = size * 0.075        # 箭杆粗细
        head = size * 0.20       # 箭头三角长度
        hh = size * 0.15         # 箭头三角半高
        x0 = cx - w / 2
        x1 = cx + w / 2
        if direction > 0:
            shaft = [(x0, y - th / 2), (x1 - head, y - th / 2), (x1 - head, y - hh), (x1, y),
                     (x1 - head, y + hh), (x1 - head, y + th / 2), (x0, y + th / 2)]
        else:
            shaft = [(x1, y - th / 2), (x0 + head, y - th / 2), (x0 + head, y - hh), (x0, y),
                     (x0 + head, y + hh), (x0 + head, y + th / 2), (x1, y + th / 2)]
        d.polygon(shaft, fill=(255, 255, 255, 255))

    arrow(size * 0.385, 1)
    arrow(size * 0.615, -1)
    return img


big = draw_icon(S)
big.save("app.ico", format="ICO",
         sizes=[(16, 16), (24, 24), (32, 32), (48, 48), (64, 64), (128, 128), (256, 256)])
big.resize((256, 256), Image.LANCZOS).save("icon_big.png")
print("app.ico 已生成")
