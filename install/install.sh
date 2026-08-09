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

# 2. 安装用户态工具
echo "[2/4] 安装用户态工具..."
install -m 755 kernel-module/kfish_tool /usr/local/bin/kfish_tool

# 3. 安装fish shell（kfish版）
echo "[3/4] 安装kfish shell..."
if [ -f fish-shell/target/release/fish ]; then
    install -m 755 fish-shell/target/release/fish /usr/local/bin/kfish
    ln -sf /usr/local/bin/kfish /usr/local/bin/fish
    echo "  已安装到 /usr/local/bin/kfish (fish别名)"
fi

# 4. 安装systemd服务
echo "[4/4] 安装开机加载服务..."
cp install/kfish.service /etc/systemd/system/
systemctl daemon-reload
systemctl enable kfish.service

echo "=== kfish 安装完成 ==="
echo "  - 模块: $MODULE_DIR/kfish.ko"
echo "  - 工具: /usr/local/bin/kfish_tool"
echo "  - Shell: /usr/local/bin/kfish"
echo ""
echo "立即加载模块: sudo systemctl start kfish"
echo "或: sudo insmod $MODULE_DIR/kfish.ko"
