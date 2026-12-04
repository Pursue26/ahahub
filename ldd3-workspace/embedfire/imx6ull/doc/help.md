
# 编设备树插件时，写错了，导致板子无法开机

在启动时按任意键进入 U-Boot 命令行，然后手动执行启动命令（一次性，不保存）：

```bash
# 手动加载内核和dtb
load mmc 1:1 0x80800000 /kernel/vmlinuz-4.19.35-imx6
load mmc 1:2 0x83000000 /usr/lib/linux-image-4.19.35-imx6/imx6ull-mmc-npi.dtb

# 直接启动（跳过overlay和initrd）
bootz 0x80800000 - 0x83000000
```

这样如果启动成功，你可以再进入系统去修复 /uEnv.txt 文件对应的设备树插件，修改后再验证。
