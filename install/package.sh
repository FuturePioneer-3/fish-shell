#!/bin/bash
# kfish 打包脚本 - 生成 pkg.tar.zst / tar.zst / zst 三种格式
set -e

KFISH_ROOT="$(cd "$(dirname "$0")/.." && pwd)"
PKG_DIR="$KFISH_ROOT/pkg"
OUT_DIR="$KFISH_ROOT/dist"
VER="0.1.0"
PKGNAME="kfish-${VER}"
STAGE="/tmp/kfish-pack-$$"

mkdir -p "$OUT_DIR" "$STAGE/usr/local/bin" "$STAGE/usr/local/share/kfish" \
         "$STAGE/usr/lib/modules/$(uname -r)/kfish" "$STAGE/etc/systemd/system"

echo "=== kfish 打包开始 ==="

# 1. 复制内容到stage目录
echo "[1/4] 整理打包文件..."
cp "$KFISH_ROOT/kernel-module/kfish.ko" "$STAGE/usr/lib/modules/$(uname -r)/kfish/"
cp "$KFISH_ROOT/fish-shell/target/release/kfish" "$STAGE/usr/local/bin/kfish"
ln -sf kfish "$STAGE/usr/local/bin/fish"
cp "$KFISH_ROOT/install/kfish.service" "$STAGE/etc/systemd/system/"
cp "$KFISH_ROOT/README.md" "$STAGE/usr/local/share/kfish/"
chmod -R a+rX "$STAGE"

# 2. 生成 tar.zst (tar + zstd)
echo "[2/4] 生成 tar.zst..."
tar --sort=name --mtime='2026-01-01' --owner=0 --group=0 \
    -C "$STAGE" -cf "$OUT_DIR/${PKGNAME}.tar" .
zstd -q -19 -f "$OUT_DIR/${PKGNAME}.tar" -o "$OUT_DIR/${PKGNAME}.tar.zst"
rm -f "$OUT_DIR/${PKGNAME}.tar"
echo "  -> $OUT_DIR/${PKGNAME}.tar.zst"

# 3. 生成纯 zst (zstd压缩的tar)
echo "[3/4] 生成 zst..."
tar --sort=name --mtime='2026-01-01' --owner=0 --group=0 \
    -C "$STAGE" --zstd -cf "$OUT_DIR/${PKGNAME}.zst"
echo "  -> $OUT_DIR/${PKGNAME}.zst"

# 4. 生成 pkg (Arch包)
echo "[4/4] 生成 pkg.tar.zst..."
cd "$STAGE"
tar --sort=name --mtime='2026-01-01' --owner=0 --group=0 \
    --zstd -cf "$OUT_DIR/${PKGNAME}-1-x86_64.pkg.tar.zst" .
echo "  -> $OUT_DIR/${PKGNAME}-1-x86_64.pkg.tar.zst"

rm -rf "$STAGE"
echo ""
echo "=== 打包完成！产物在 $OUT_DIR ==="
ls -lh "$OUT_DIR"
