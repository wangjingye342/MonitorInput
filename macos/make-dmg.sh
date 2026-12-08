#!/usr/bin/env bash
# 把已编译好的 .app 打成 DMG（仅 macOS 可用，依赖 hdiutil）
# 用法: ./build.sh && ./make-dmg.sh
set -euo pipefail
cd "$(dirname "$0")"

APP="MonitorInputMac.app"
VOL="MonitorInput"
ARCH="${ARCH:-arm64}"
DMG="MonitorInputMac-${ARCH}.dmg"
STAGE=".dmg-stage"

if [ ! -d "$APP" ]; then
    echo "找不到 $APP，请先运行 ./build.sh" >&2
    exit 1
fi

echo "==> 准备暂存目录"
rm -rf "$STAGE" "$DMG"
mkdir -p "$STAGE"
cp -R "$APP" "$STAGE/"

# 拖拽安装用的快捷方式
ln -s /Applications "$STAGE/Applications"

# 去掉扩展属性，避免 DMG 里带一堆 ._ 文件
xattr -cr "$STAGE" 2>/dev/null || true

echo "==> 生成 DMG（压缩格式 UDZO）"
hdiutil create \
    -volname "$VOL" \
    -srcfolder "$STAGE" \
    -fs HFS+ \
    -format UDZO \
    -imagekey zlib-level=9 \
    -ov \
    "$DMG" >/dev/null

rm -rf "$STAGE"

echo "==> 校验"
hdiutil verify "$DMG" >/dev/null

SIZE=$(du -h "$DMG" | cut -f1)
echo "==> 完成: $DMG ($SIZE)"
