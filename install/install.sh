#!/bin/bash
# kfish 安装脚本
set -e

echo "=== kfish 安装开始 ==="

# 1. 安装内核模块
MODULE_DIR="/lib/modules/$(uname -r)/kfish"
echo "[1/4] 安装内核模块..."
mkdir -p "$MODULE_DIR"
cp kernel-module/kfish.ko "$MODULE_DIR/"
depmod -a

# 2. 安装kfish shell（含五个内核builtin）
echo "[2/4] 安装kfish shell..."
if [ -f fish-shell/target/release/kfish ]; then
    install -m 755 fish-shell/target/release/kfish /usr/local/bin/kfish
    ln -sf /usr/local/bin/kfish /usr/local/bin/fish
    echo "  已安装到 /usr/local/bin/kfish (fish别名)"
fi

# 3. 安装systemd服务
echo "[3/4] 安装开机加载服务..."
cp install/kfish.service /etc/systemd/system/
systemctl daemon-reload
systemctl enable kfish.service

# 4. 立即加载模块
echo "[4/4] 加载模块..."
systemctl start kfish || insmod "$MODULE_DIR/kfish.ko" || true

echo "=== kfish 安装完成 ==="
echo "  - 模块: $MODULE_DIR/kfish.ko"
echo "  - Shell: /usr/local/bin/kfish"
echo "  - 加载模块: sudo systemctl start kfish"
echo "  - 或: sudo insmod $MODULE_DIR/kfish.ko"
