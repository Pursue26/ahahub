#!/bin/bash

# ==========================================
# 参数配置区 (Variables)
# ==========================================
# 虚拟机磁盘镜像路径
VM_DISK_IMAGE="/home/aha/pci_study/ubuntu-20.04.6-live-server-amd64.qcow2"
# 安装镜像路径 (仅首次安装使用)
ISO_IMAGE="/home/aha/pci_study/ubuntu-20.04.6-live-server-amd64.iso"

# 虚拟机资源分配
VM_MEMORY="2048"
VM_CPUS="4"

# 网络与端口转发配置
HOST_SSH_PORT="2222"
VM_MAC_ADDR="52:54:00:12:34:56"

# ==========================================
# 检查与准备
# ==========================================
# 遇到错误立即退出
set -e

if [ ! -f "$VM_DISK_IMAGE" ]; then
    echo "错误: 找不到虚拟机磁盘镜像: $VM_DISK_IMAGE"
    exit 1
fi

# ==========================================
# 核心启动命令
# ==========================================
echo "正在启动 QEMU 虚拟机..."
echo "SSH 连接命令: ssh -p ${HOST_SSH_PORT} <用户名>@localhost"
echo "文件传输命令: scp -P ${HOST_SSH_PORT} -r ./<本地文件> <用户名>@localhost:/home/<用户名>/"
echo "--------------------------------------------------------"

sudo qemu-system-x86_64 \
  -m "$VM_MEMORY" -smp "$VM_CPUS" \
  -drive file="$VM_DISK_IMAGE",format=qcow2 \
  -netdev user,id=network0,hostfwd=tcp::${HOST_SSH_PORT}-:22 \
  -device virtio-net-pci,netdev=network0,id=net0,mac="$VM_MAC_ADDR" \
  -device edu \
  -nographic

# ==============================================================================
# 备用参考文档：首次安装与网络配置备忘录
# ==============================================================================
#
# 【1. 首次创建磁盘与安装系统】
# sudo apt install tigervnc-viewer -y
# qemu-img create -f qcow2 $VM_DISK_IMAGE 20G
#
# # 使用 VNC 图形界面启动安装 (需去掉 -nographic，加上 -vnc :0)
# sudo qemu-system-x86_64 -m 2048 -smp 4 -drive file=$VM_DISK_IMAGE,format=qcow2 -cdrom $ISO_IMAGE -vnc :0
# vncviewer 127.0.0.1:5900
#
#
# 【2. 首次进入系统后，配置 SSH 服务】
# sudo apt update
# sudo apt install -y openssh-server
# sudo systemctl start ssh
# sudo systemctl enable ssh
# sudo systemctl status ssh
#
# # 如果状态是 failed，尝试修复主机密钥：
# sudo ssh-keygen -A
# sudo systemctl reset-failed ssh.service
# sudo systemctl start ssh.service
# sudo systemctl status ssh.service
#
#
# 【4. 日常工作流】
# 终端1: 运行此脚本 ./start-vm.sh
# 终端2: 通过 SSH 连接: ssh -p 2222 aha@localhost
# 终端2: 传输代码: scp -P 2222 -r ./qemu-pcie aha@localhost:/home/aha/pci_study/
#
# 【注意：QEMU 退出方法】
# 在 -nographic 模式下，按 Ctrl-A 然后按 X 键即可退出 QEMU。
# ==============================================================================


# ==============================================================================
# 原始脚本
# ==============================================================================
#
#!/bin/bash
# 第一次启动时，安装系统，配置环境，设置用户名密码
# sudo apt install tigervnc-viewer -y
# sudo qemu-img create -f qcow2 ubuntu-20.04.6-live-server-amd64.qcow2 10G
# sudo qemu-system-x86_64 -m 2048 -smp 4 ~/ubuntu-20.04.6-live-server-amd64.qcow2 -cdrom ~/ubuntu-20.04.6-live-server-amd64.iso -vnc :0
# vncviewer 192.168.59.130:5900
# ssh -p 2222 aha@localhost
# -nographic -vnc :0
# scp -P 2222 -r /home/aha/pci_study/qemu-pcie aha@localhost:/home/aha/pci_study/

# 第一次运行时，以图形界面方式打开，配置好ssh服务
# sudo qemu-system-x86_64 \
#  -m 2048 -smp 4 \
#  -drive file=~/ubuntu-20.04.6-live-server-amd64.qcow2,format=qcow2 \
#  -netdev user,id=network0,hostfwd=tcp::2222-:22 \
#  -device virtio-net-pci,netdev=network0,id=net0,mac=52:54:00:12:34:56 \
#  -device edu
# vncviewer 127.0.0.1:5900
# 等待系统启动，输入用户名和密码
# 1. 安装 openssh-server（如果安装系统时没勾选）
# sudo apt update
# sudo apt install -y openssh-server
# sudo systemctl start ssh
# sudo systemctl enable ssh
# sudo systemctl status ssh
# 如果状态是failed，则尝试下面的命令
# sudo ssh-keygen -A
# sudo systemctl reset-failed ssh.service
# sudo systemctl start ssh.service
# sudo systemctl status ssh.service

# 后续运行时，一个shell启动如下命令，另一个shell通过上面的ssh进行连接，并通过scp拷贝代码到QEMU虚拟机
# sudo qemu-system-x86_64 \
#   -m 2048 -smp 4 \
#   -drive file=~/ubuntu-20.04.6-live-server-amd64.qcow2,format=qcow2 \
#   -netdev user,id=network0,hostfwd=tcp::2222-:22 \
#   -device virtio-net-pci,netdev=network0,id=net0,mac=52:54:00:12:34:56 \
#   -device edu \
#   -nographic
