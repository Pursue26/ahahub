/*
 * pci_config_parser.c - PCI配置空间解析与BAR探测示例驱动
 * 
 * 功能：
 * 1. 解析PCI配置空间的标准头部
 * 2. 枚举并显示所有Capabilities
 * 3. 探测并解析所有BAR（包括32-bit和64-bit）
 * 4. 显示中断配置信息
 * 
 * 测试设备：QEMU EDU (1234:11e8), Ethernet controller: Xilinx Corporation Device 9048
 * 
 * PCI配置空间解析，参考链接：https://zhuanlan.zhihu.com/p/662317817
 */

#include <linux/init.h>
#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/pci.h>
#include <linux/io.h>
#include <linux/device.h>
#include <linux/pci_regs.h>

#if 0
/* PCI配置空间标准偏移 */
#define PCI_VENDOR_ID           0x00
#define PCI_DEVICE_ID           0x02
#define PCI_COMMAND             0x04
#define PCI_STATUS              0x06
#define PCI_REVISION_ID         0x08
#define PCI_CLASS_REVISION      0x08
#define PCI_CLASS_PROG          0x09
#define PCI_CLASS_DEVICE        0x0a
#define PCI_CACHE_LINE_SIZE     0x0c
#define PCI_LATENCY_TIMER       0x0d
#define PCI_HEADER_TYPE         0x0e
#define PCI_BIST                0x0f
#define PCI_BASE_ADDRESS_0      0x10
#define PCI_BASE_ADDRESS_1      0x14
#define PCI_BASE_ADDRESS_2      0x18
#define PCI_BASE_ADDRESS_3      0x1c
#define PCI_BASE_ADDRESS_4      0x20
#define PCI_BASE_ADDRESS_5      0x24
#define PCI_CARDBUS_CIS         0x28
#define PCI_SUBSYSTEM_VENDOR_ID 0x2c
#define PCI_SUBSYSTEM_ID        0x2e
#define PCI_ROM_ADDRESS         0x30
#define PCI_CAPABILITY_LIST     0x34
#define PCI_INTERRUPT_LINE      0x3c
#define PCI_INTERRUPT_PIN       0x3d

/* BAR类型标志 */
#define PCI_BASE_ADDRESS_SPACE_IO         0x01
#define PCI_BASE_ADDRESS_SPACE_MEMORY     0x00
#define PCI_BASE_ADDRESS_MEM_TYPE_MASK    0x06
#define PCI_BASE_ADDRESS_MEM_TYPE_32      0x00
#define PCI_BASE_ADDRESS_MEM_TYPE_64      0x04
#define PCI_BASE_ADDRESS_MEM_PREFETCH     0x08
#define PCI_BASE_ADDRESS_MEM_MASK         (~0x0fULL)
#define PCI_BASE_ADDRESS_IO_MASK          (~0x03ULL)

/* Capability IDs */
#define PCI_CAP_ID_PM          0x01
#define PCI_CAP_ID_AGP         0x02
#define PCI_CAP_ID_VPD         0x03
#define PCI_CAP_ID_SLOTID      0x04
#define PCI_CAP_ID_MSI         0x05
#define PCI_CAP_ID_CHSWP       0x06
#define PCI_CAP_ID_PCIX        0x07
#define PCI_CAP_ID_HT          0x08
#define PCI_CAP_ID_VNDR        0x09
#define PCI_CAP_ID_DBG         0x0A
#define PCI_CAP_ID_CCRC        0x0B
#define PCI_CAP_ID_SHPC        0x0C
#define PCI_CAP_ID_SSVID       0x0D
#define PCI_CAP_ID_AGP3        0x0E
#define PCI_CAP_ID_SECDEV      0x0F
#define PCI_CAP_ID_EXP         0x10
#define PCI_CAP_ID_MSIX        0x11
#endif

/* 设备ID表 */
static struct pci_device_id pci_config_ids[] = {
    { PCI_DEVICE(0x1234, 0x11e8) },  /* QEMU EDU */
    { PCI_DEVICE(0x10ee, 0x9048) },  /* Xilinx网卡 */
    { 0 }
};
MODULE_DEVICE_TABLE(pci, pci_config_ids);

struct pci_config_priv {
    struct pci_dev *pdev;
    void __iomem *bar0_addr;
    resource_size_t bar0_start;
    resource_size_t bar0_len;
    unsigned long bar0_flags;
};

static struct pci_config_priv config_priv;

/* 获取Capability名称 */
static const char *capability_name(u8 cap_id)
{
    switch (cap_id) {
    case PCI_CAP_ID_PM:     return "Power Management";
    case PCI_CAP_ID_AGP:    return "AGP";
    case PCI_CAP_ID_VPD:    return "VPD";
    case PCI_CAP_ID_SLOTID: return "Slot ID";
    case PCI_CAP_ID_MSI:    return "MSI";
    case PCI_CAP_ID_CHSWP:  return "Hot-Plug";
    case PCI_CAP_ID_PCIX:   return "PCI-X";
    case PCI_CAP_ID_HT:     return "HyperTransport";
    case PCI_CAP_ID_VNDR:   return "Vendor-specific";
    case PCI_CAP_ID_DBG:    return "Debug port";
    case PCI_CAP_ID_CCRC:   return "CompactPCI CRC";
    case PCI_CAP_ID_SHPC:   return "PCI Hot-plug";
    case PCI_CAP_ID_SSVID:  return "Bridge subsystem ID";
    case PCI_CAP_ID_AGP3:   return "AGP 3.0";
    case PCI_CAP_ID_SECDEV: return "Secure device";
    case PCI_CAP_ID_EXP:    return "PCI Express";
    case PCI_CAP_ID_MSIX:   return "MSI-X";
    default:                return "Unknown";
    }
}

/* 解析并显示标准PCI头部 */
static void parse_pci_header(struct pci_dev *pdev)
{
    u16 vendor, device, command, status, subsystem_vendor, subsystem_device;
    u8 revision, prog_if, class_code, cache_line, latency, header_type, bist;
    u32 class_rev, rom_addr;
    u8 irq_line, irq_pin, cap_ptr;

    dev_info(&pdev->dev, "\n========== PCI Configuration Space ==========\n");

    /* 厂商/设备ID */
    pci_read_config_word(pdev, PCI_VENDOR_ID, &vendor);
    pci_read_config_word(pdev, PCI_DEVICE_ID, &device);
    dev_info(&pdev->dev, "Vendor ID: 0x%04x, Device ID: 0x%04x\n", vendor, device);

    /* 命令/状态寄存器 */
    pci_read_config_word(pdev, PCI_COMMAND, &command);
    pci_read_config_word(pdev, PCI_STATUS, &status);
    dev_info(&pdev->dev, "Command: 0x%04x, Status: 0x%04x\n", command, status);

    /* 类别/版本 */
    pci_read_config_dword(pdev, PCI_CLASS_REVISION, &class_rev);
    revision = class_rev & 0xff;
    prog_if = (class_rev >> 8) & 0xff;
    class_code = (class_rev >> 16) & 0xff;
    dev_info(&pdev->dev, "Class: 0x%02x, Subclass: 0x%02x, Prog IF: 0x%02x, Revision: 0x%02x\n",
             class_code, (class_rev >> 16) & 0xff, prog_if, revision);

    /* 缓存行/延迟/头部类型/BIST */
    pci_read_config_byte(pdev, PCI_CACHE_LINE_SIZE, &cache_line);
    pci_read_config_byte(pdev, PCI_LATENCY_TIMER, &latency);
    pci_read_config_byte(pdev, PCI_HEADER_TYPE, &header_type);
    pci_read_config_byte(pdev, PCI_BIST, &bist);
    dev_info(&pdev->dev, "Cache Line: %d, Latency: %d, Header Type: 0x%02x, BIST: 0x%02x\n",
             cache_line, latency, header_type, bist);

    /* 子系统 */
    pci_read_config_word(pdev, PCI_SUBSYSTEM_VENDOR_ID, &subsystem_vendor);
    pci_read_config_word(pdev, PCI_SUBSYSTEM_ID, &subsystem_device);
    dev_info(&pdev->dev, "Subsystem Vendor: 0x%04x, Subsystem Device: 0x%04x\n",
             subsystem_vendor, subsystem_device);

    /* 扩展ROM */
    pci_read_config_dword(pdev, PCI_ROM_ADDRESS, &rom_addr);
    dev_info(&pdev->dev, "Expansion ROM: 0x%08x\n", rom_addr);

    /* 中断 */
    pci_read_config_byte(pdev, PCI_INTERRUPT_LINE, &irq_line);
    pci_read_config_byte(pdev, PCI_INTERRUPT_PIN, &irq_pin);
    dev_info(&pdev->dev, "Interrupt Line: %d, Interrupt Pin: %d\n", irq_line, irq_pin);

    /* Capability指针 */
    pci_read_config_byte(pdev, PCI_CAPABILITY_LIST, &cap_ptr);
    dev_info(&pdev->dev, "Capabilities Pointer: 0x%02x\n", cap_ptr);
}

/* 枚举并显示所有Capabilities */
static void enumerate_capabilities(struct pci_dev *pdev)
{
    u8 cap_ptr;
    int count = 0; // 为了防止无限循环设置的防御性上限

    /*
        PCI配置空间中的Capability是通过链表组织的，理论上可以无限串联。但实际受限于：
        PCI标准头部：前64字节（0x00-0x3F）是标准头部
        Capability空间：从0x40开始到0xFF（256字节配置空间）
        每个Capability：至少占用3个字节（ID + Next Pointer + 数据）
        理论上限：最多约 (256 - 0x40) / 3 ≈ 112 个Capability
        实际上：很少有设备超过10个Capability。
     */

    dev_info(&pdev->dev, "\n========== Capabilities ==========\n");

    pci_read_config_byte(pdev, PCI_CAPABILITY_LIST, &cap_ptr);
    
    while (cap_ptr != 0x00 && count < 20) {
        u8 cap_id, next_ptr;
        u16 cap_val;

        /* 每个能力指针的前3字节为ID + Next Pointer + 数据 */
        pci_read_config_byte(pdev, cap_ptr, &cap_id);
        pci_read_config_byte(pdev, cap_ptr + 1, &next_ptr);
        pci_read_config_word(pdev, cap_ptr + 2, &cap_val); // 为什么直接读2字节数据？这里简化了，假设第一个能力数据字段占两字节。精细化的区分：根据switch(cap_id)决定一开始数据是读字节还是字。

        dev_info(&pdev->dev, "[0x%02x] ID: 0x%02x (%s), Next: 0x%02x, Value: 0x%04x\n",
                 cap_ptr, cap_id, capability_name(cap_id), next_ptr, cap_val);

        if (cap_id == PCI_CAP_ID_MSI) { /* MSI Capability特殊解析 */
            u8 is_64bit = (cap_val & (1 << 7)) ? 1 : 0;
            u8 multiple = (cap_val >> 4) & 0x3;
            u8 enable = (cap_val & (1 << 0)) ? 1 : 0;
            dev_info(&pdev->dev, "  MSI: %s, 64-bit: %s, Multiple: %d, Enable: %s\n",
                capability_name(cap_id),
                is_64bit ? "Yes" : "No",
                1 << multiple,
                enable ? "Yes" : "No");
        } else if (cap_id == PCI_CAP_ID_MSIX) { /* MSI-X Capability特殊解析 */
            u8  enable = (cap_val & (1 << 15)) ? 1 : 0;
            u16 table_size = (cap_val & 0x7ff) + 1;
            dev_info(&pdev->dev, "  MSI-X: Enable: %s, Table Size: %d\n",
                enable ? "Yes" : "No", table_size);
        } else { /* 其它能力，暂不解析 */
            ;
        }

        cap_ptr = next_ptr;
        count++;
    }

    if (count == 0) {
        dev_info(&pdev->dev, "No capabilities found\n");
    }
}

/* 探测并解析BAR（核心功能） */
static void probe_and_parse_bar(struct pci_dev *pdev, int bar_num)
{
    u32 bar_val, bar_val_high = 0;
    u32 orig_val, orig_val_high = 0;
    u64 addr = 0, size = 0;
    int reg_offset = PCI_BASE_ADDRESS_0 + (bar_num * 4);
    bool is_64bit = false;

    /* 读取原始值 */
    pci_read_config_dword(pdev, reg_offset, &orig_val);
    
    /* 检查BAR是否实现 */
    if (orig_val == 0x00000000) {
        dev_info(&pdev->dev, "BAR%d: Not implemented\n", bar_num);
        return;
    }

    /* 判断类型：I/O还是Memory */
    if (orig_val & PCI_BASE_ADDRESS_SPACE_IO) { /* I/O空间 */
        /* 探测大小：写全1探测，重新读探测后的BAR值，恢复原值 */
        pci_write_config_dword(pdev, reg_offset, 0xFFFFFFFF);
        pci_read_config_dword(pdev, reg_offset, &bar_val);
        pci_write_config_dword(pdev, reg_offset, orig_val);
        
        bar_val &= PCI_BASE_ADDRESS_IO_MASK;
        size = (~(u64)bar_val) + 1;
        addr = orig_val & PCI_BASE_ADDRESS_IO_MASK;
        
        dev_info(&pdev->dev, "BAR%d: I/O, addr=0x%llx, size=0x%llx (%lld bytes)\n",
                 bar_num, addr, size, size);
        return;
    }

    /* Memory空间 */
    /* 检查是否为64-bit */
    if (orig_val & PCI_BASE_ADDRESS_MEM_TYPE_64) {
        is_64bit = true;
        
        /* 读取高32位 */
        pci_read_config_dword(pdev, reg_offset + 4, &orig_val_high);
        
        /* 探测大小（需要写两个DWORD），硬件行为：读回的值不是原始地址，而是硬件告诉系统"我需要这么多地址位" */
        pci_write_config_dword(pdev, reg_offset, 0xFFFFFFFF);
        pci_write_config_dword(pdev, reg_offset + 4, 0xFFFFFFFF);
        
        /* 读取探测后的值 */
        pci_read_config_dword(pdev, reg_offset, &bar_val);
        pci_read_config_dword(pdev, reg_offset + 4, &bar_val_high);
        
        /* 恢复原始值 */
        pci_write_config_dword(pdev, reg_offset, orig_val);
        pci_write_config_dword(pdev, reg_offset + 4, orig_val_high);
        
        /* 移除低4bits的标志位后，组合64位地址和大小 */
        addr = ((u64)orig_val_high << 32) | (orig_val & PCI_BASE_ADDRESS_MEM_MASK);
        bar_val &= PCI_BASE_ADDRESS_MEM_MASK;
        size = ~(((u64)bar_val_high << 32) | bar_val) + 1;
        
        dev_info(&pdev->dev, "BAR%d: 64-bit %s, addr=0x%llx, size=0x%llx (%lld MB)\n",
                 bar_num,
                 (orig_val & PCI_BASE_ADDRESS_MEM_PREFETCH) ? "Prefetchable" : "Non-prefetchable",
                 addr, size, size / (1024 * 1024));
        
        /* 64-bit BAR占两个槽位，跳过下一个 */
        return;
    }

    /* 32-bit Memory空间 */
    /* 探测大小 */
    pci_write_config_dword(pdev, reg_offset, 0xFFFFFFFF);
    pci_read_config_dword(pdev, reg_offset, &bar_val);
    pci_write_config_dword(pdev, reg_offset, orig_val);
    
    bar_val &= PCI_BASE_ADDRESS_MEM_MASK;
    size = (~(u64)bar_val) + 1;
    addr = orig_val & PCI_BASE_ADDRESS_MEM_MASK;
    
    dev_info(&pdev->dev, "BAR%d: 32-bit %s, addr=0x%llx, size=0x%llx (%lld KB)\n",
             bar_num,
             (orig_val & PCI_BASE_ADDRESS_MEM_PREFETCH) ? "Prefetchable" : "Non-prefetchable",
             addr, size, size / 1024);
}

/* 探测所有BAR */
static void probe_all_bars(struct pci_dev *pdev)
{
    u32 bar_val;
    u8 header_type;
    int i, num_bars;

    dev_info(&pdev->dev, "\n========== BAR Probing ==========\n");
    
    /* 根据头部类型决定BAR数量 */
    pci_read_config_byte(pdev, PCI_HEADER_TYPE, &header_type);
    num_bars = (header_type & 0x7f) == 0x01 ? 2 : 6; /* 桥设备2个，普通设备6个 */
    
    for (i = 0; i < num_bars; i++) {
        pci_read_config_dword(pdev, PCI_BASE_ADDRESS_0 + (i * 4), &bar_val);
        
        if (bar_val == 0) {
            dev_info(&pdev->dev, "BAR%d: Not implemented\n", i);
            continue;
        }
        
        probe_and_parse_bar(pdev, i);
        
        /* 如果是64-bit BAR，需要跳过下一个 */
        if ((bar_val & PCI_BASE_ADDRESS_MEM_TYPE_64) && !(bar_val & PCI_BASE_ADDRESS_SPACE_IO)) {
            i++; /* 64-bit BAR占两个DWORD */
        }
    }
}

/* 显示PCI资源信息（内核已分配） */
static void show_pci_resources(struct pci_dev *pdev)
{
    u8 header_type;
    int i, num_bars;

    dev_info(&pdev->dev, "\n========== Kernel Resource Allocation ==========\n");
    
    /* 根据头部类型决定BAR数量 */
    pci_read_config_byte(pdev, PCI_HEADER_TYPE, &header_type);
    num_bars = (header_type & 0x7f) == 0x01 ? 2 : 6; /* 桥设备2个，普通设备6个 */
    
    for (i = 0; i < num_bars; i++) {
        resource_size_t start = pci_resource_start(pdev, i);
        resource_size_t len = pci_resource_len(pdev, i);
        unsigned long flags = pci_resource_flags(pdev, i);
        
        if (start == 0 && len == 0)
            continue;
        
        dev_info(&pdev->dev, "BAR%d: %s %s, start=0x%llx, len=0x%llx, flags=0x%lx\n",
                 i,
                 (flags & IORESOURCE_IO) ? "I/O" : "MMIO",
                 (flags & IORESOURCE_PREFETCH) ? "Prefetchable" : "Non-prefetchable",
                 start, len, flags);
    }
}

/* Probe函数 */
static int pci_config_probe(struct pci_dev *pdev, const struct pci_device_id *id)
{
    struct pci_config_priv *priv = &config_priv;
    int ret;

    dev_info(&pdev->dev, "Probing PCI config parser, id vendor=0x%04x(0x%04x) device=0x%04x(0x%04x)\n",
            id->vendor, pdev->vendor, id->device, pdev->device);

    /* 使能设备，对于 Xilix PCI 设备只使能 MEM 空间，对于 QEMU EDU 设备使能 MEM&IO 空间 */
    ret = pdev->vendor == 0x10ee ? pci_enable_device_mem(pdev) : pci_enable_device(pdev);
    if (ret) {
        dev_err(&pdev->dev, "Failed to enable device, ret=%d\n", ret);
        return ret;
    }

    pci_set_master(pdev);

    /* 保存设备指针 */
    priv->pdev = pdev;
    pci_set_drvdata(pdev, priv);

    /* 1. 解析标准PCI头部 */
    parse_pci_header(pdev);

    /* 2. 枚举Capabilities */
    enumerate_capabilities(pdev);

    /* 3. 探测并解析BAR */
    probe_all_bars(pdev);

    /* 4. 显示内核已分配的资源 */
    show_pci_resources(pdev);

    /* 5. 如果BAR0存在，映射并读取设备ID测试 */
    if (pci_resource_start(pdev, 0) != 0) {
        priv->bar0_addr = pci_iomap(pdev, 0, pci_resource_len(pdev, 0));
        if (priv->bar0_addr) {
            priv->bar0_start = pci_resource_start(pdev, 0);
            priv->bar0_len = pci_resource_len(pdev, 0);
            priv->bar0_flags = pci_resource_flags(pdev, 0);
            
            dev_info(&pdev->dev, "\n========== BAR0 Mapped ==========\n");
            dev_info(&pdev->dev, "BAR0 mapped at 0x%p, start=0x%llx, len=0x%llx\n",
                     priv->bar0_addr, priv->bar0_start, priv->bar0_len);
            
            /* 尝试读取第一个寄存器（如果是EDU设备） */
            if (pdev->vendor == 0x1234 && pdev->device == 0x11e8) {
                u32 val = ioread32(priv->bar0_addr);
                dev_info(&pdev->dev, "Read BAR0[0] = 0x%08x (EDU device ID)\n", val);
            }
        }
    }

    dev_info(&pdev->dev, "\n========== Probing Complete ==========\n");

    return 0;
}

/* Remove函数 */
static void pci_config_remove(struct pci_dev *pdev)
{
    struct pci_config_priv *priv = pci_get_drvdata(pdev);

    dev_info(&pdev->dev, "Removing PCI config parser\n");

    if (priv && priv->bar0_addr) {
        pci_iounmap(pdev, priv->bar0_addr);
        priv->bar0_addr = NULL;
    }

    pci_disable_device(pdev);
    dev_info(&pdev->dev, "Device removed\n");
}

/* PCI驱动结构 */
static struct pci_driver pci_config_driver = {
    .name = "pci_config_parser",
    .id_table = pci_config_ids,
    .probe = pci_config_probe,
    .remove = pci_config_remove,
};

module_pci_driver(pci_config_driver);

MODULE_AUTHOR("PCI Learner");
MODULE_DESCRIPTION("PCI Configuration Space Parser and BAR Probe Example");
MODULE_LICENSE("GPL");
MODULE_VERSION("1.0");

/*
[root@localhost hello_pcie]# dmesg
[1999167.439426] pci_config_parser 0000:af:00.0: Removing PCI config parser
[1999167.439447] pci_config_parser 0000:af:00.0: Device removed
[1999174.840777] pci_config_parser 0000:af:00.0: Probing PCI config parser, id vendor=0x10ee(0x10ee) device=0x9048(0x9048)
[1999174.840797] pci_config_parser 0000:af:00.0:
                 ========== PCI Configuration Space ==========
[1999174.840803] pci_config_parser 0000:af:00.0: Vendor ID: 0x10ee, Device ID: 0x9048
[1999174.840809] pci_config_parser 0000:af:00.0: Command: 0x0146, Status: 0x0010
[1999174.840815] pci_config_parser 0000:af:00.0: Class: 0x00, Subclass: 0x00, Prog IF: 0x00, Revision: 0x00
[1999174.840823] pci_config_parser 0000:af:00.0: Cache Line: 8, Latency: 0, Header Type: 0x00, BIST: 0x00
[1999174.840831] pci_config_parser 0000:af:00.0: Subsystem Vendor: 0x10ee, Subsystem Device: 0x0007
[1999174.840836] pci_config_parser 0000:af:00.0: Expansion ROM: 0xee600000
[1999174.840842] pci_config_parser 0000:af:00.0: Interrupt Line: 255, Interrupt Pin: 0
[1999174.840847] pci_config_parser 0000:af:00.0: Capabilities Pointer: 0x40
[1999174.840850] pci_config_parser 0000:af:00.0:
                 ========== Capabilities ==========
[1999174.840857] pci_config_parser 0000:af:00.0: [0x40] ID: 0x01 (Power Management), Next: 0x48, Value: 0x0003
[1999174.840866] pci_config_parser 0000:af:00.0: [0x48] ID: 0x05 (MSI), Next: 0x60, Value: 0x0080
[1999174.840871] pci_config_parser 0000:af:00.0:   MSI: MSI, 64-bit: Yes, Multiple: 1, Enable: No
[1999174.840879] pci_config_parser 0000:af:00.0: [0x60] ID: 0x11 (MSI-X), Next: 0x70, Value: 0x0101
[1999174.840884] pci_config_parser 0000:af:00.0:   MSI-X: Enable: No, Table Size: 258
[1999174.840891] pci_config_parser 0000:af:00.0: [0x70] ID: 0x10 (PCI Express), Next: 0x00, Value: 0x0002
[1999174.840896] pci_config_parser 0000:af:00.0:
                 ========== BAR Probing ==========
[1999174.840910] pci_config_parser 0000:af:00.0: BAR0: 64-bit Prefetchable, addr=0x14ffe000000, size=0x2000000 (32 MB)
[1999174.840917] pci_config_parser 0000:af:00.0: BAR2: Not implemented
[1999174.840921] pci_config_parser 0000:af:00.0: BAR3: Not implemented
[1999174.840925] pci_config_parser 0000:af:00.0: BAR4: Not implemented
[1999174.840929] pci_config_parser 0000:af:00.0: BAR5: Not implemented
[1999174.840931] pci_config_parser 0000:af:00.0:
                 ========== Kernel Resource Allocation ==========
[1999174.840936] pci_config_parser 0000:af:00.0: BAR0: MMIO Prefetchable, start=0x14ffe000000, len=0x2000000, flags=0x14220c
[1999174.840978] pci_config_parser 0000:af:00.0:
                 ========== BAR0 Mapped ==========
[1999174.840980] pci_config_parser 0000:af:00.0: BAR0 mapped at 0x00000000ca135338, start=0x14ffe000000, len=0x2000000
[1999174.840986] pci_config_parser 0000:af:00.0:
                 ========== Probing Complete ==========
[root@localhost hello_pcie]# lspci -vvv -s af:00.0
af:00.0 Ethernet controller: Xilinx Corporation Device 9048
        Subsystem: Xilinx Corporation Device 0007
        Physical Slot: 5
        Control: I/O- Mem+ BusMaster+ SpecCycle- MemWINV- VGASnoop- ParErr+ Stepping- SERR+ FastB2B- DisINTx-
        Status: Cap+ 66MHz- UDF- FastB2B- ParErr- DEVSEL=fast >TAbort- <TAbort- <MAbort- >SERR- <PERR- INTx-
        Latency: 0, Cache Line Size: 32 bytes
        NUMA node: 1
        IOMMU group: 144
        Region 0: Memory at 14ffe000000 (64-bit, prefetchable) [size=32M]
        Expansion ROM at ee600000 [disabled] [size=512K]
        Capabilities: [40] Power Management version 3
                Flags: PMEClk- DSI- D1- D2- AuxCurrent=0mA PME(D0-,D1-,D2-,D3hot-,D3cold-)
                Status: D0 NoSoftRst+ PME-Enable- DSel=0 DScale=0 PME-
        Capabilities: [48] MSI: Enable- Count=1/1 Maskable- 64bit+
                Address: 0000000000000000  Data: 0000
        Capabilities: [60] MSI-X: Enable- Count=258 Masked-
                Vector table: BAR=0 offset=00010000
                PBA: BAR=0 offset=00018000
        Capabilities: [70] Express (v2) Endpoint, MSI 00
                DevCap: MaxPayload 512 bytes, PhantFunc 0, Latency L0s <64ns, L1 <1us
                        ExtTag+ AttnBtn- AttnInd- PwrInd- RBE+ FLReset- SlotPowerLimit 0W
                DevCtl: CorrErr+ NonFatalErr+ FatalErr+ UnsupReq-
                        RlxdOrd+ ExtTag+ PhantFunc- AuxPwr- NoSnoop+
                        MaxPayload 256 bytes, MaxReadReq 512 bytes
                DevSta: CorrErr+ NonFatalErr- FatalErr- UnsupReq+ AuxPwr- TransPend-
                LnkCap: Port #0, Speed 16GT/s, Width x8, ASPM not supported
                        ClockPM- Surprise- LLActRep- BwNot- ASPMOptComp+
                LnkCtl: ASPM Disabled; RCB 64 bytes, Disabled- CommClk+
                        ExtSynch- ClockPM- AutWidDis- BWInt- AutBWInt-
                LnkSta: Speed 8GT/s (downgraded), Width x8
                        TrErr- Train- SlotClk+ DLActive- BWMgmt- ABWMgmt-
                DevCap2: Completion Timeout: Range BC, TimeoutDis+ NROPrPrP- LTR-
                         10BitTagComp- 10BitTagReq- OBFF Not Supported, ExtFmt- EETLPPrefix-
                         EmergencyPowerReduction Not Supported, EmergencyPowerReductionInit-
                         FRS- TPHComp- ExtTPHComp-
                         AtomicOpsCap: 32bit- 64bit- 128bitCAS-
                DevCtl2: Completion Timeout: 50us to 50ms, TimeoutDis- LTR- 10BitTagReq- OBFF Disabled,
                         AtomicOpsCtl: ReqEn-
                LnkCap2: Supported Link Speeds: 2.5-16GT/s, Crosslink- Retimer- 2Retimers- DRS-
                LnkCtl2: Target Link Speed: 16GT/s, EnterCompliance- SpeedDis-
                         Transmit Margin: Normal Operating Range, EnterModifiedCompliance- ComplianceSOS-
                         Compliance Preset/De-emphasis: -6dB de-emphasis, 0dB preshoot
                LnkSta2: Current De-emphasis Level: -3.5dB, EqualizationComplete+ EqualizationPhase1+
                         EqualizationPhase2+ EqualizationPhase3+ LinkEqualizationRequest-
                         Retimer- 2Retimers- CrosslinkRes: unsupported
        Capabilities: [100 v1] Advanced Error Reporting
                UESta:  DLP- SDES- TLP- FCP- CmpltTO- CmpltAbrt- UnxCmplt- RxOF- MalfTLP- ECRC- UnsupReq- ACSViol-
                UEMsk:  DLP- SDES- TLP- FCP- CmpltTO- CmpltAbrt- UnxCmplt- RxOF- MalfTLP- ECRC- UnsupReq+ ACSViol-
                UESvrt: DLP+ SDES+ TLP- FCP+ CmpltTO- CmpltAbrt- UnxCmplt- RxOF+ MalfTLP+ ECRC- UnsupReq- ACSViol-
                CESta:  RxErr- BadTLP- BadDLLP- Rollover- Timeout- AdvNonFatalErr+
                CEMsk:  RxErr- BadTLP- BadDLLP- Rollover- Timeout- AdvNonFatalErr+
                AERCap: First Error Pointer: 00, ECRCGenCap- ECRCGenEn- ECRCChkCap- ECRCChkEn-
                        MultHdrRecCap- MultHdrRecEn- TLPPfxPres- HdrLogCap-
                HeaderLog: 00000000 00000000 00000000 00000000
        Capabilities: [1c0 v1] Secondary PCI Express
                LnkCtl3: LnkEquIntrruptEn- PerformEqu-
                LaneErrStat: 0
        Capabilities: [1f0 v1] Virtual Channel
                Caps:   LPEVC=0 RefClk=100ns PATEntryBits=1
                Arb:    Fixed- WRR32- WRR64- WRR128-
                Ctrl:   ArbSelect=Fixed
                Status: InProgress-
                Port Arbitration Table [500] <?>
                VC0:    Caps:   PATOffset=00 MaxTimeSlots=1 RejSnoopTrans-
                        Arb:    Fixed- WRR32- WRR64- WRR128- TWRR128- WRR256-
                        Ctrl:   Enable+ ID=0 ArbSelect=Fixed TC/VC=01
                        Status: NegoPending- InProgress-
        Kernel driver in use: pci_config_parser

[root@localhost hello_pcie]# lspci -xxxx -s af:00.0
af:00.0 Ethernet controller: Xilinx Corporation Device 9048
00: ee 10 48 90 46 01 10 00 00 00 00 02 08 00 00 00
10: 0c 00 00 fe 4f 01 00 00 00 00 00 00 00 00 00 00
20: 00 00 00 00 00 00 00 00 00 00 00 00 ee 10 07 00
30: 00 00 60 ee 40 00 00 00 00 00 00 00 ff 00 00 00
40: 01 48 03 00 08 00 00 00 05 60 80 00 00 00 00 00
50: 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00
60: 11 70 01 01 00 00 01 00 00 80 01 00 00 00 00 00
70: 10 00 02 00 22 80 00 00 37 29 09 00 84 f0 43 00
80: 40 00 83 10 00 00 00 00 00 00 00 00 00 00 00 00
90: 00 00 00 00 16 00 00 00 00 00 00 00 1e 00 00 00
a0: 04 00 1f 00 00 00 00 00 00 00 00 00 00 00 00 00
b0: 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00
c0: 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00
d0: 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00
e0: 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00
f0: 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00
100: 01 00 01 1c 00 00 00 00 00 00 10 00 30 20 06 00
...
ff0: 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00
[root@localhost hello_pcie]#
*/

