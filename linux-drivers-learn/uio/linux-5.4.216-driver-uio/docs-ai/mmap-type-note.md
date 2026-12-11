## 一、先记住判定口诀

`memtype` 只决定两件事：**`addr` 里放的是什么地址**、**uio.c 走哪条映射路径**。

| memtype | `addr` 放什么 | uio.c 的 mmap 路径 | 页表属性 |
|---|---|---|---|
| `UIO_MEM_NONE`(0) | 无效/占位 | `default: -EINVAL` | — |
| `UIO_MEM_PHYS`(1) | **物理地址**（`phys_addr_t`） | `uio_mmap_physical()` → `remap_pfn_range()` | `pgprot_noncached`（关 cache） |
| `UIO_MEM_LOGICAL`(2) | **直接映射区内核虚拟地址** | `uio_mmap_logical()` → fault + `virt_to_page()` | 正常 cache |
| `UIO_MEM_VIRTUAL`(3) | **vmalloc 区内核虚拟地址** | `uio_mmap_logical()` → fault + `vmalloc_to_page()` | 正常 cache |
| `UIO_MEM_IOVA`(4) | **设备侧 I/O 虚拟地址**（`dma_addr_t`） | `uio_mmap_physical()`（但不关 cache） | 正常 cache |

```mermaid
flowchart TD
    A["我手里的 addr 是什么？"] --> B{"物理地址 / 总线地址？"}
    A --> C{"内核虚拟地址？"}
    B -- 是 --> D{"寄存器 / MMIO 窗口？"}
    B -- 是 --> E{"DMA 地址（设备视角）？"}
    D -- 是 --> P["UIO_MEM_PHYS"]
    E -- 是 --> I["UIO_MEM_IOVA"]
    C -- 是 --> F{"virt_to_page 有效？<br/>kmalloc / __get_free_pages"}
    C -- 是 --> G{"在 vmalloc 区？<br/>vmalloc / vmalloc_user"}
    F -- 是 --> L["UIO_MEM_LOGICAL"]
    G -- 是 --> V["UIO_MEM_VIRTUAL"]

    classDef ok fill:#1b5e20,color:#ffffff,stroke:#ffffff
    classDef q fill:#0d47a1,color:#ffffff,stroke:#ffffff
    class P,I,L,V ok
    class A,B,C,D,E,F,G q
```

---

## 二、逐个对应真实内存

### `UIO_MEM_NONE`（0）

不映射。`uio_mmap()` 的 `switch` 落到 `default: return -EINVAL`。注意 `uio_dev_add_attributes()` 是靠 `mem[i].size == 0` 判断数组结束的，所以"没有这块内存"通常直接不填 `size`，而不是填 `memtype = NONE`。

### `UIO_MEM_PHYS`（1）——寄存器 / MMIO 窗口

`addr` 必须是**物理地址**，且**页对齐**（`uio_mmap_physical` 里有 `if (mem->addr & ~PAGE_MASK) return -ENODEV;`）。

| 实际内存 | 取地址的 API | 本仓库实例 |
|---|---|---|
| **PCI BAR**（寄存器、显存、任意 MMIO 窗口） | `pci_resource_start(pdev, bar)` + `pci_resource_len()` | `example_uio.c` L125–127 |
| platform / 设备树 `reg` | `platform_get_resource(pdev, IORESOURCE_MEM, i)->start`、`resource_size()` | `uio_pdrv_genirq.c` L180–182、`uio_dmem_genirq.c` L224–226 |
| 固定物理内存 / 保留内存 | `reserved_mem` 的 `base`、`of_address_to_resource()` | — |

**所以你问的「PCI BAR 对应哪个宏」→ `UIO_MEM_PHYS`。** 映射时会 `pgprot_noncached()`，这正是访问寄存器需要的强序、不合并、不缓存语义。

> ⚠️ 关键区分：`pci_iomap()` / `ioremap()` 返回的是**虚拟地址**，但**不能**当作 `UIO_MEM_VIRTUAL` 塞进 `mem.addr`——ioremap 的 PTE 指向 MMIO，没有对应的 `struct page`，`vmalloc_to_page()` 会拿到无效页。
> 头文件里 `struct uio_mem` 专门留了 `internal_addr` 字段（注释："ioremap-ped version of addr, for driver internal use"），ioremap 结果放这里给驱动自己用；对外暴露仍用 `UIO_MEM_PHYS` + 物理地址（`example_uio.c` L134 的 `bar0_addr` 就是这个角色）。

### `UIO_MEM_LOGICAL`（2）——直接映射区（低端内存）虚拟地址

判据只有一条：**`virt_to_page(addr)` 能得到有效的 `struct page`**，即地址落在内核线性映射区。

| 实际内存 | API |
|---|---|
| `kmalloc` / `kzalloc` / `kcalloc` | 返回值 |
| `__get_free_pages` / `alloc_pages` + `page_address()` | 返回值 |
| `dma_alloc_coherent` 返回的**CPU 虚拟地址**（多数 arch 默认是线性映射） | 第一个返回值 |
| `dma_alloc_attrs` / `dma_alloc_noncoherent` 的 CPU 地址 | 同上 |

`uio.c` 里对应：

```c
694:	addr = (void *)(unsigned long)idev->info->mem[mi].addr + offset;
695:	if (idev->info->mem[mi].memtype == UIO_MEM_LOGICAL)
696:		page = virt_to_page(addr);
```

### `UIO_MEM_VIRTUAL`（3）——vmalloc 区

判据：地址在 vmalloc 区、物理不连续，只能用 `vmalloc_to_page()` 反查。

| 实际内存 | API |
|---|---|
| `vmalloc` / `vzalloc` / `kvmalloc`(落到 vmalloc 时) | 返回值 |
| **`vmalloc_user()`** | 返回值 ← **你问的这个就是 `UIO_MEM_VIRTUAL`** |
| `dma_alloc_coherent` 在 `CONFIG_DMA_REMAP` 等配置下走 vmap 后端时 | 返回值 |

`vmalloc_user()` 本身只是为了加 `VM_USERMAP` 标记、方便 `remap_vmalloc_range()`；UIO 不用这个 helper（它走 `vmalloc_to_page` + fault），但地址属性完全一致，所以归 `UIO_MEM_VIRTUAL`。

### `UIO_MEM_IOVA`（4）——设备视角的 DMA 地址

`addr` 里放的是 `dma_addr_t`（**I/O Virtual Address**，设备在总线上看到、经 IOMMU 转换后的地址），典型来源：

| 实际内存 | API |
|---|---|
| 流式 DMA 映射 | `dma_map_single()` / `dma_map_page()` / `dma_map_sg()` 返回的 `dma_addr_t` |
| 一致性 DMA 的设备侧地址 | `dma_alloc_coherent(dev, size, &dma_handle, flag)` 的 **`dma_handle`** |
| IOMMU 域内的 IOVA | `iommu_map()` / `dma_map_resource()` |

它和 `PHYS` 走**同一条 mmap 路径**，唯一区别是**不关 cache**：

```c
741:	if (idev->info->mem[mi].memtype == UIO_MEM_PHYS)
742:		vma->vm_page_prot = pgprot_noncached(vma->vm_page_prot);
```

因为 IOVA 背后通常是普通 RAM（DMA 缓冲区），关 cache 会严重掉性能。

> ⚠️ **使用前提**：`remap_pfn_range()` 要的是物理页框号，所以只有当 IOVA 能直接当物理地址用时（无 IOMMU、或 1:1 直通映射）才成立。真正带转换的 IOMMU 场景，得自己实现 `info->mmap` 回调。

---

## 三、把「DMA 一致性内存」说清楚（这里有坑）

`dma_alloc_coherent()` 一次返回**两个**地址，选哪个暴露给用户态，决定了 memtype：

```c
void *va = dma_alloc_coherent(dev, size, &dma_handle, GFP_KERNEL);
/*     ↑CPU 虚拟地址                        ↑设备看到的 DMA 地址 */
```

| 暴露方式 | 写法 | 适用 |
|---|---|---|
| 用 CPU 虚拟地址 | `addr = (phys_addr_t)va; memtype = UIO_MEM_LOGICAL;` | va 在直接映射区（x86、多数 arm64 配置） |
| 用 DMA 句柄 | `addr = dma_handle; memtype = UIO_MEM_PHYS;` | 无 IOMMU，`dma_handle == 物理地址`，且希望 noncached |
| 用 DMA 句柄（有 IOMMU） | `addr = dma_handle; memtype = UIO_MEM_IOVA;` | 语义正确；能否 mmap 取决于 IOVA 可否直接当 PFN |
| va 在 vmalloc 区 | `addr = (phys_addr_t)va; memtype = UIO_MEM_VIRTUAL;` | `CONFIG_DMA_REMAP` / coherent pool 等 |

**本仓库的现成例子**：`uio_dmem_genirq.c` 走的是第二种——

```c
58:		addr = dma_alloc_coherent(&priv->pdev->dev, uiomem->size,
59:				(dma_addr_t *)&uiomem->addr, GFP_KERNEL);
```

直接把 `dma_handle` 写进 `uiomem->addr`，而 `memtype` 在 probe 阶段已设为 `UIO_MEM_PHYS`（L240）。所以它是"**DMA 一致性内存 + PHYS + noncached**"的组合，在无 IOMMU 的嵌入式平台上工作得很好。

---

## 四、API → memtype 速查表

| 你拿到的东西 | memtype | addr 取值 | 备注 |
|---|---|---|---|
| `pci_resource_start()` | `PHYS` | 物理地址 | 需页对齐 |
| `platform_get_resource()` / `of_address_to_resource()` | `PHYS` | `r->start` | 同上 |
| `ioremap()` / `pci_iomap()` / `devm_ioremap()` | **不作为映射源** | 放 `internal_addr` | 当 VIRTUAL 会挂 |
| `kmalloc()` / `__get_free_pages()` | `LOGICAL` | 返回的虚拟地址 | `virt_to_page` 有效 |
| `dma_alloc_coherent()` 的 va | `LOGICAL` 或 `VIRTUAL` | va | 看落在哪个区 |
| `dma_alloc_coherent()` 的 handle | `PHYS`（无 IOMMU）/ `IOVA` | handle | 见上一节 |
| `dma_map_single()` 的返回值 | `IOVA` | `dma_addr_t` | 流式映射 |
| `vmalloc()` / `vmalloc_user()` | `VIRTUAL` | 返回的虚拟地址 | `vmalloc_to_page` |
| 不需要暴露 | 不填（`size = 0`） | — | 数组以 `size==0` 结束 |

---

## 五、四个容易踩的坑

1. **`addr` 必须页对齐**（`UIO_MEM_PHYS` 路径会检查并返回 `-ENODEV`）。真实寄存器块不是页对齐时，按头文件约定：`addr` 向下取整到页边界，页内偏移写进 `offs`（`"@offs: offset of device memory within the page"`），用户态自己加回来。
2. **`size` 应是页的整数倍**（头文件注释 "size of IO (multiple of page size)"），否则 `actual_pages` 计算和用户态 `mmap` 长度容易对不上。
3. **`PHYS` 一定关 cache**：这对寄存器是对的，但如果你把一块普通 RAM（比如要 CPU 频繁读写的 DMA 缓冲区）标成 `PHYS`，性能会明显下降——这种情况应该用 `LOGICAL`/`VIRTUAL`/`IOVA`。
4. **同一个 `uio_info` 里 5 个 `mem[]` 可以混用类型**，用户态通过 `mmap(offset = N * PAGE_SIZE)` 选第 N 块，所以"BAR 用 PHYS、DMA buffer 用 LOGICAL"完全可以共存。
