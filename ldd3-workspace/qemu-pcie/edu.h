/*
 * edu.h - Register definitions for QEMU EDU (Educational) PCI Device
 *
 * PCI ID: 0x1234:0x11e8
 * PCI Region 0: MMIO, 1 MB in size
 * https://github.com/qemu/qemu/blob/v4.2.1/docs/specs/edu.txt
 */

#ifndef _EDU_H
#define _EDU_H

#include <linux/io.h>
#include <linux/types.h>

/* ============================================================================
 * PCI Configuration Space Constants
 * ============================================================================ */
#define EDU_PCI_VENDOR_ID        0x1234
#define EDU_PCI_DEVICE_ID        0x11e8
#define EDU_PCI_BAR0             0       /* MMIO BAR */

/* ============================================================================
 * MMIO Register Offsets
 * ============================================================================ */

/* ---- Identification and Control Registers (0x00 - 0x1F) ---- */

/**
 * EDU_IDENT - Device Identification Register (RO, 32-bit)
 * Value format: 0xRRrr00edu
 *   RR = Major version
 *   rr = Minor version
 */
#define EDU_IDENT                0x00
#define EDU_IDENT_MAGIC          0x00edu
#define EDU_IDENT_MAJOR_SHIFT    24
#define EDU_IDENT_MINOR_SHIFT    16
#define EDU_IDENT_MAJOR_MASK     0xFF000000
#define EDU_IDENT_MINOR_MASK     0x00FF0000

#define EDU_GET_MAJOR(ident)     (((ident) >> EDU_IDENT_MAJOR_SHIFT) & 0xFF)
#define EDU_GET_MINOR(ident)     (((ident) >> EDU_IDENT_MINOR_SHIFT) & 0xFF)

#define EDU_MAKE_IDENT(major, minor) \
    ((((major) & 0xFF) << EDU_IDENT_MAJOR_SHIFT) | (((minor) & 0xFF) << EDU_IDENT_MINOR_SHIFT) | EDU_IDENT_MAGIC)

/**
 * EDU_LIVENESS - Card Liveness Check Register (RW, 32-bit)
 * Simple value inversion: read value = ~written value
 */
#define EDU_LIVENESS             0x04

/**
 * EDU_FACTORIAL - Factorial Computation Register (RW, 32-bit)
 * Write: input value (n)
 * Read: result (n!) after computation completes
 * Computation starts when EDU_STATUS_FACT_BUSY bit is cleared
 */
#define EDU_FACTORIAL            0x08

/* ---- Status and Interrupt Registers (0x20 - 0x7F) ---- */

/**
 * EDU_STATUS - Status Register (RW, 32-bit)
 */
#define EDU_STATUS               0x20

/* EDU_STATUS bits */
#define EDU_STATUS_FACT_BUSY     BIT(0)   /* RO: Factorial computation in progress */
#define EDU_STATUS_IRQ_FACT      BIT(7)   /* RW: Raise IRQ 0x01 on factorial done */
#define EDU_STATUS_IRQ_DMA       BIT(8)   /* RW: Raise IRQ 0x100 on DMA done */

/**
 * EDU_IRQ_STATUS - Interrupt Status Register (RO, 32-bit)
 * Contains values that raised the interrupt (from EDU_IRQ_RAISE)
 */
#define EDU_IRQ_STATUS           0x24

/* IRQ status bits (also used for raise/acknowledge) */
#define EDU_IRQ_FACT_COMPLETE    BIT(0)   /* IRQ 0x01: Factorial computation done */
#define EDU_IRQ_DMA_COMPLETE     BIT(8)   /* IRQ 0x100: DMA transfer complete */
#define EDU_IRQ_ALL              (EDU_IRQ_FACT_COMPLETE | EDU_IRQ_DMA_COMPLETE)

/**
 * EDU_IRQ_RAISE - Interrupt Raise Register (WO, 32-bit)
 * Write to raise an interrupt. Value ORed into EDU_IRQ_STATUS.
 */
#define EDU_IRQ_RAISE            0x60

/**
 * EDU_IRQ_ACK - Interrupt Acknowledge Register (WO, 32-bit)
 * Write to clear interrupt. Value cleared from EDU_IRQ_STATUS.
 * Must be done in ISR to stop generating interrupts.
 */
#define EDU_IRQ_ACK              0x64

/* ---- DMA Controller Registers (0x80 - 0x9F) ---- */

/**
 * EDU_DMA_SRC - DMA Source Address (RW, 64-bit)
 * Physical memory address to read from or address to write to
 */
#define EDU_DMA_SRC_LOW          0x80
#define EDU_DMA_SRC_HIGH         0x84

/**
 * EDU_DMA_DST - DMA Destination Address (RW, 64-bit)
 * Physical memory address to write to or address to read from
 */
#define EDU_DMA_DST_LOW          0x88
#define EDU_DMA_DST_HIGH         0x8C

/**
 * EDU_DMA_COUNT - DMA Transfer Count (RW, 32-bit)
 * Number of bytes to transfer
 */
#define EDU_DMA_COUNT            0x90

/**
 * EDU_DMA_CMD - DMA Command Register (RW, 32-bit)
 *      bit0: 1: Start DMA transfer
 *      bit1: 0: RAM -> EDU, 1: EDU -> RAM
 *      bit2: Raise IRQ 0x100 on DMA completion
 */
#define EDU_DMA_CMD              0x98

/* DMA direction constants */
#define EDU_DMA_DIR_TO_EDU       0        /* RAM -> EDU buffer */
#define EDU_DMA_DIR_FROM_EDU     1        /* EDU buffer -> RAM */

/* ---- EDU Internal Buffer (0x40000) ---- */

/**
 * EDU_BUFFER_BASE - Internal 4KB Buffer Base Address
 * Offset within the MMIO region where the 4KB DMA buffer resides
 */
#define EDU_BUFFER_BASE          0x40000
#define EDU_BUFFER_SIZE          (SZ_4K - 1) /* 实测 4096B 报错：qemu: hardware error: EDU: DMA range 0x0000000000040000-0x0000000000040fff out of bounds (0x0000000000040000-0x0000000000040fff)! */

/* ============================================================================
 * Helper Macros for Register Access
 * ============================================================================ */

/* ----- 32-bit register access ----- */

/**
 * edu_read32 - Read 32-bit from EDU MMIO register
 * @base: ioremap'ed MMIO base address (void __iomem *)
 * @reg:  Register offset
 * 
 * Return: 32-bit value read from device
 */
static inline u32 edu_read32(void __iomem *base, unsigned int reg)
{
    return ioread32(base + reg);
}

/**
 * edu_write32 - Write 32-bit to EDU MMIO register
 * @base: ioremap'ed MMIO base address (void __iomem *)
 * @reg:  Register offset
 * @val:  32-bit value to write
 */
static inline void edu_write32(void __iomem *base, unsigned int reg, u32 val)
{
    iowrite32(val, base + reg);
}

/* ----- 64-bit register access (for DMA addresses) ----- */

/**
 * edu_write64 - Write 64-bit value to EDU MMIO register (two 32-bit writes)
 * @base: ioremap'ed MMIO base address (void __iomem *)
 * @reg:  Register offset (low 32-bit part, e.g., EDU_DMA_SRC_LOW)
 * @val:  64-bit value to write
 */
static inline void edu_write64(void __iomem *base, unsigned int reg, u64 val)
{
    edu_write32(base, reg, (u32)(val & 0xFFFFFFFF));
    edu_write32(base, reg + 4, (u32)(val >> 32));
}

/**
 * edu_read64 - Read 64-bit value from EDU MMIO register (two 32-bit reads)
 * @base: ioremap'ed MMIO base address (void __iomem *)
 * @reg:  Register offset (low 32-bit part, e.g., EDU_DMA_SRC_LOW)
 * 
 * Return: 64-bit value read from device
 */
static inline u64 edu_read64(void __iomem *base, unsigned int reg)
{
    u64 low = edu_read32(base, reg);
    u64 high = edu_read32(base, reg + 4);
    return (high << 32) | low;
}

/* ============================================================================
 * Higher-level Helper Functions
 * ============================================================================ */

/**
 * edu_get_ident - Read and decode device identification
 * @base: ioremap'ed MMIO base address
 * @major: Pointer to store major version
 * @minor: Pointer to store minor version
 * 
 * Return: Full 32-bit identification value
 */
static inline u32 edu_get_ident(void __iomem *base, u8 *major, u8 *minor)
{
    u32 ident = edu_read32(base, EDU_IDENT);
    *major = EDU_GET_MAJOR(ident);
    *minor = EDU_GET_MINOR(ident);
    return ident;
}

/**
 * edu_check_liveness - Test device liveness
 * @base: ioremap'ed MMIO base address
 * @test_val: Test value to write
 * 
 * Return: True if liveness check passes (read == ~test_val)
 */
static inline bool edu_check_liveness(void __iomem *base, u32 test_val)
{
    edu_write32(base, EDU_LIVENESS, test_val);
    return edu_read32(base, EDU_LIVENESS) == ~test_val;
}

/**
 * edu_raise_interrupt - Raise an interrupt
 * @base: ioremap'ed MMIO base address
 * @irq_bit: IRQ bit to raise (EDU_IRQ_FACT_COMPLETE or EDU_IRQ_DMA_COMPLETE)
 */
static inline void edu_raise_interrupt(void __iomem *base, u32 irq_bit)
{
    edu_write32(base, EDU_IRQ_RAISE, irq_bit);
}

/**
 * edu_ack_interrupt - Acknowledge (clear) an interrupt
 * @base: ioremap'ed MMIO base address
 * @irq_bit: IRQ bit to clear (must match the raised bit)
 */
static inline void edu_ack_interrupt(void __iomem *base, u32 irq_bit)
{
    edu_write32(base, EDU_IRQ_ACK, irq_bit);
}

/**
 * edu_get_irq_status - Read current interrupt status
 * @base: ioremap'ed MMIO base address
 * 
 * Return: Pending interrupt bits
 */
static inline u32 edu_get_irq_status(void __iomem *base)
{
    return edu_read32(base, EDU_IRQ_STATUS);
}

/**
 * edu_dma_transfer - Perform DMA transfer
 * @base:    ioremap'ed MMIO base address
 * @src:     Source physical address
 * @dst:     Destination physical address
 * @count:   Number of bytes to transfer (max 4096 for EDU buffer)
 * @dir:     Direction (EDU_DMA_DIR_TO_EDU or EDU_DMA_DIR_FROM_EDU)
 * @irq_en:  True to enable interrupt on completion
 * 
 * Return: 0 on success, -EINVAL on invalid parameters
 */
static inline int edu_dma_transfer(void __iomem *base, u64 src, u64 dst, 
                                   u32 count, u32 dir, bool irq_en)
{
    u32 cmd = 0x1;
    
    /* Validate count (EDU buffer is only 4KB) */
    if (count > EDU_BUFFER_SIZE) {
        pr_err("EDU: DMA count %u exceeds buffer size %u\n", 
               count, EDU_BUFFER_SIZE);
        return -EINVAL;
    }
    
    /* Validate direction */
    if (dir != EDU_DMA_DIR_TO_EDU && dir != EDU_DMA_DIR_FROM_EDU) {
        pr_err("EDU: Invalid DMA direction: 0x%x\n", dir);
        return -EINVAL;
    }
    
    cmd |= (dir << 1);
    
    /* Set IRQ enable if requested */
    if (irq_en)
        cmd |= (0x1 << 2);
    
    /* Program DMA controller */
    edu_write64(base, EDU_DMA_SRC_LOW, src);
    edu_write64(base, EDU_DMA_DST_LOW, dst);
    edu_write32(base, EDU_DMA_COUNT, count);
    
    /* Start DMA */
    edu_write32(base, EDU_DMA_CMD, cmd);
    
    return 0;
}

/* ============================================================================
 * Debug Macros
 * ============================================================================ */

#ifdef EDU_DEBUG
#define edu_dbg(dev, fmt, ...) \
    dev_info(dev, "%s: " fmt, __func__, ##__VA_ARGS__)
#else
#define edu_dbg(dev, fmt, ...) do {} while (0)
#endif

#endif /* _EDU_H */
