struct mm_struct {
    struct {
        struct vm_area_struct *mmap; /* list of VMAs */

        // 省略...

        /**
         * @mm_count: The number of references to &struct mm_struct
         * (@mm_users count as 1).
         *
         * Use mmgrab()/mmdrop() to modify. When this drops to 0, the
         * &struct mm_struct is freed.
         */
        atomic_t   mm_count;
        atomic64_t pinned_vm; /* Refcount permanently increased */

        // 省略...

    } __randomize_layout;

    // 省略...
};

struct scatterlist {
    unsigned long page_link; // 指向物理页的指针
    unsigned int  offset; // 在页内的起始偏移（字节）
    unsigned int  length; // 该段的长度（字节）
    dma_addr_t    dma_address;
#ifdef CONFIG_NEED_SG_DMA_LENGTH
    unsigned int dma_length;
#endif
};

struct sg_table {
    struct scatterlist *sgl; /* the list，指向SG数组的起始地址 */
    unsigned int        nents; /* number of mapped entries，当前有效的SG条目数 */
    unsigned int        orig_nents; /* original size of list，最初分配的SG条目数（用于内存释放） */
};

struct sg_append_table {
    struct sg_table     sgt; /* The scatter list table，基础散列表 */
    struct scatterlist *prv; /* last populated sge in the table，指向当前最后一个SG条目（便于追加） */
    unsigned int        total_nents; /* Total entries in the table */
};

struct ib_umem {
    struct ib_device      *ibdev;
    struct mm_struct      *owning_mm;
    u64                    iova;
    size_t                 length;
    unsigned long          address;
    u32                    writable : 1;
    u32                    is_odp : 1;
    u32                    is_dmabuf : 1;
    struct work_struct     work;
    struct sg_append_table sgt_append;
};

/**
 * ib_umem_get - Pin and DMA map userspace memory.
 *
 * @device: IB device to connect UMEM
 * @addr: userspace virtual address to start at
 * @size: length of region to pin
 * @access: IB_ACCESS_xxx flags for memory being pinned
 */
struct ib_umem *ib_umem_get(struct ib_device *device, unsigned long addr,
    size_t size, int access)
{
    struct ib_umem   *umem;
    struct page     **page_list;
    unsigned long     lock_limit, new_pinned, cur_base, npages, dma_attr = 0;
    struct mm_struct *mm;
    int               pinned, ret;
    unsigned int      gup_flags = FOLL_WRITE;

    /*
     * If the combination of the addr and size requested for this memory
     * region causes an integer overflow, return error.
     */
    if (((addr + size) < addr) || PAGE_ALIGN(addr + size) < (addr + size))
        return ERR_PTR(-EINVAL);

    /* 判断当前进程是否允许执行内存锁定操作 */
    if (!can_do_mlock()) // 函数内检查：rlimit(RLIMIT_MEMLOCK)、capable(CAP_IPC_LOCK)
        return ERR_PTR(-EPERM);

    if (access & IB_ACCESS_ON_DEMAND)
        return ERR_PTR(-EOPNOTSUPP);

    umem = kzalloc(sizeof(*umem), GFP_KERNEL);
    if (!umem)
        return ERR_PTR(-ENOMEM);
    umem->ibdev = device;
    umem->length = size;
    umem->address = addr;
    /*
     * Drivers should call ib_umem_find_best_pgsz() to set the iova correctly.
     */
    umem->iova = addr;
    umem->writable = ib_access_writable(access);
    umem->owning_mm = mm = current->mm;
    mmgrab(mm); // 展开为：atomic_inc(&mm->mm_count);

    /*
     * 把一个页转为一个指针数组？这是想用这4KB的数据空间缓存后续N个Page页面的地址吗？是的！
     * 后面代码有体现到：每次最多Pin住N=PAGE_SIZE/sizeof(struct page *)个页面，再多就超出一页了
     */
    page_list = (struct page **)__get_free_page(GFP_KERNEL);

    npages = ib_umem_num_pages(umem);

    /* 当前进程允许执行内存锁定的物理页数量 */
    lock_limit = rlimit(RLIMIT_MEMLOCK) >> PAGE_SHIFT; // 展开为rlimit(8) >> 12

    new_pinned = atomic64_add_return(npages, &mm->pinned_vm);

    /* 需求超过允许 && 没有能力绕过RLIMIT_MEMLOCK限制去锁定内存的特权能力，则回退计数并异常退出 */
    if (new_pinned > lock_limit && !capable(CAP_IPC_LOCK)) {
        atomic64_sub(npages, &mm->pinned_vm);
        ret = -ENOMEM;
        goto out;
    }

    cur_base = addr & PAGE_MASK;

    if (!umem->writable)
        gup_flags |= FOLL_FORCE;

    while (npages) {
        cond_resched();

        /* 限制批量Pin住的页面数量：不超过page_list的缓存空间 */
        pinned = pin_user_pages_fast(cur_base,
            min_t(unsigned long, npages, PAGE_SIZE / sizeof(struct page *)),
            gup_flags | FOLL_LONGTERM, page_list);

        cur_base += pinned * PAGE_SIZE;
        npages -= pinned;

        /* 将一组Page指针数组追加到一个SG表，并自动合并物理连续页以压缩条目数 */
        ret = sg_alloc_append_table_from_pages(
            &umem->sgt_append, page_list, pinned, 0,
            pinned << PAGE_SHIFT, ib_dma_max_seg_size(device),
            npages, GFP_KERNEL);
    }

    if (access & IB_ACCESS_RELAXED_ORDERING)
        dma_attr |= DMA_ATTR_WEAK_ORDERING;

    /* 映射SG表到DMA地址，内部简单调用了dma_map_sgtable */
    ret = ib_dma_map_sgtable_attrs(device, &umem->sgt_append.sgt,
        DMA_BIDIRECTIONAL, dma_attr);
    if (ret)
        goto umem_release;
    goto out;

umem_release:
    __ib_umem_release(device, umem, 0);
    atomic64_sub(ib_umem_num_pages(umem), &mm->pinned_vm);
out:
    free_page((unsigned long)page_list);
umem_kfree:
    if (ret) {
        mmdrop(umem->owning_mm);
        kfree(umem);
    }
    return ret ? ERR_PTR(ret) : umem;
}

/**
 * sg_alloc_append_table_from_pages - Allocate and initialize an append sg
 *                                    table from an array of pages
 * @sgt_append:  The sg append table to use
 * @pages:       Pointer to an array of page pointers
 * @n_pages:     Number of pages in the pages array
 * @offset:      Offset from start of the first page to the start of a buffer
 * @size:        Number of valid bytes in the buffer (after offset)
 * @max_segment: Maximum size of a scatterlist element in bytes
 * @left_pages:  Left pages caller have to set after this call
 * @gfp_mask:	 GFP allocation mask
 *
 * Description:
 *    In the first call it allocate and initialize an sg table from a list of
 *    pages, else reuse the scatterlist from sgt_append. Contiguous ranges of
 *    the pages are squashed into a single scatterlist entry up to the maximum
 *    size specified in @max_segment.  A user may provide an offset at a start
 *    and a size of valid data in a buffer specified by the page array. The
 *    returned sg table is released by sg_free_append_table
 *
 * Returns:
 *   0 on success, negative error on failure
 *
 * Notes:
 *   If this function returns non-0 (eg failure), the caller must call
 *   sg_free_append_table() to cleanup any leftover allocations.
 *
 *   In the fist call, sgt_append must by initialized.
 */
int sg_alloc_append_table_from_pages(struct sg_append_table *sgt_append,
    struct page **pages, unsigned int n_pages, unsigned int offset,
    unsigned long size, unsigned int max_segment,
    unsigned int left_pages, gfp_t gfp_mask)
{
    unsigned int        chunks, cur_page, seg_len, i, prv_len = 0;
    unsigned int        added_nents = 0;
    struct scatterlist *s = sgt_append->prv;

    /*
     * The algorithm below requires max_segment to be aligned to PAGE_SIZE
     * otherwise it can overshoot.
     */
    max_segment = ALIGN_DOWN(max_segment, PAGE_SIZE);
    if (WARN_ON(max_segment < PAGE_SIZE))
        return -EINVAL;

    if (IS_ENABLED(CONFIG_ARCH_NO_SG_CHAIN) && sgt_append->prv)
        return -EOPNOTSUPP;

    if (sgt_append->prv) {
        // 计算当前最后一个SG项的结束地址对应的页帧号：结束页帧号=(起始页帧号*页大小+连续页面的字节量)/页大小
        unsigned long pfn = (page_to_pfn(sg_page(sgt_append->prv)) * PAGE_SIZE + sgt_append->prv->offset + sgt_append->prv->length) / PAGE_SIZE;

        if (WARN_ON(offset))
            return -EINVAL;

        /*
         * Merge contiguous pages into the last SG
         * 合并循环：如果下一页物理地址与当前末页连续，且不超出max_segment
         * 这是一个去碎片化优化，大幅减少了SG条目数量
         */
        prv_len = sgt_append->prv->length;
        while (n_pages && page_to_pfn(pages[0]) == pfn) {
            if (sgt_append->prv->length + PAGE_SIZE > max_segment)
                break;
            sgt_append->prv->length += PAGE_SIZE; // 累加到prev所在的SG项的末尾
            pfn++;
            pages++;
            n_pages--;
        }
        if (!n_pages)
            goto out;
    }

    /*
     * compute number of contiguous chunks
     * 计算剩余页的物理连续段（Chunk）数量，用于后续精确分配SG条目
     */
    chunks = 1;
    seg_len = 0;
    for (i = 1; i < n_pages; i++) {
        seg_len += PAGE_SIZE;
        if (seg_len >= max_segment || page_to_pfn(pages[i]) != page_to_pfn(pages[i - 1]) + 1) {
            chunks++;
            seg_len = 0;
        }
    }

    /* merging chunks and putting them into the scatterlist */
    cur_page = 0;
    for (i = 0; i < chunks; i++) {
        unsigned int j, chunk_size;

        /*
         * look for the end of the current chunk
         * 内部循环：找到当前块的结束页索引j
         */
        seg_len = 0;
        for (j = cur_page + 1; j < n_pages; j++) {
            seg_len += PAGE_SIZE;
            if (seg_len >= max_segment || page_to_pfn(pages[j]) != page_to_pfn(pages[j - 1]) + 1)
                break;
        }

        /*
         * Pass how many chunks might be left
         * 首次append时s为NULL，函数内会进行预分配，预留chunks - i + left_pages个条目
         * 当容量不足时也会扩容
         */
        s = get_next_sg(sgt_append, s, chunks - i + left_pages, gfp_mask);

        chunk_size = ((j - cur_page) << PAGE_SHIFT) - offset;

        /* 设置SG条目的页、长度、偏移 */
        sg_set_page(s, pages[cur_page], min_t(unsigned long, size, chunk_size), offset);
        added_nents++;
        size -= chunk_size;
        offset = 0;
        cur_page = j;
    }
    sgt_append->sgt.nents += added_nents;
    sgt_append->sgt.orig_nents = sgt_append->sgt.nents;
    sgt_append->prv = s; // 为下次追加做准备

out:
    if (!left_pages)
        sg_mark_end(s);
    return 0;
}

static int internal_get_user_pages_fast(unsigned long start,
    unsigned long                                     nr_pages,
    unsigned int                                      gup_flags,
    struct page                                     **pages)
{
    unsigned long len, end;
    unsigned long nr_pinned;
    int           ret;

    if (WARN_ON_ONCE(gup_flags & ~(FOLL_WRITE | FOLL_LONGTERM | FOLL_FORCE | FOLL_PIN | FOLL_GET | FOLL_FAST_ONLY | FOLL_NOFAULT)))
        return -EINVAL;

    if (gup_flags & FOLL_PIN)
        mm_set_has_pinned_flag(&current->mm->flags);

    if (!(gup_flags & FOLL_FAST_ONLY))
        might_lock_read(&current->mm->mmap_lock);

    start = untagged_addr(start) & PAGE_MASK;
    len = nr_pages << PAGE_SHIFT;
    if (check_add_overflow(start, len, &end))
        return 0;
    if (unlikely(!access_ok((void __user *)start, len)))
        return -EFAULT;

    nr_pinned = lockless_pages_from_mm(start, end, gup_flags, pages);
    if (nr_pinned == nr_pages || gup_flags & FOLL_FAST_ONLY)
        return nr_pinned;

    /* Slow path: try to get the remaining pages with get_user_pages */
    start += nr_pinned << PAGE_SHIFT;
    pages += nr_pinned;
    ret = __gup_longterm_unlocked(start, nr_pages - nr_pinned, gup_flags,
        pages);
    if (ret < 0) {
        /*
         * The caller has to unpin the pages we already pinned so
         * returning -errno is not an option
         */
        if (nr_pinned)
            return nr_pinned;
        return ret;
    }
    return ret + nr_pinned;
}

/**
 * rdma_block_iter_dma_address - get the aligned dma address of the current
 * block held by the block iterator.
 * @biter: block iterator holding the memory block
 */
static inline dma_addr_t
rdma_block_iter_dma_address(struct ib_block_iter *biter)
{
    return biter->__dma_addr & ~(BIT_ULL(biter->__pg_bit) - 1);
}

static inline void __rdma_umem_block_iter_start(struct ib_block_iter *biter,
    struct ib_umem                                                   *umem,
    unsigned long                                                     pgsz)
{
    __rdma_block_iter_start(biter, umem->sgt_append.sgt.sgl,
        umem->sgt_append.sgt.nents, pgsz);
    biter->__sg_advance = ib_umem_offset(umem) & ~(pgsz - 1);
    biter->__sg_numblocks = ib_umem_num_dma_blocks(umem, pgsz);
}

static inline bool __rdma_umem_block_iter_next(struct ib_block_iter *biter)
{
    return __rdma_block_iter_next(biter) && biter->__sg_numblocks--;
}

/**
 * rdma_umem_for_each_dma_block - iterate over contiguous DMA blocks of the umem
 * @umem: umem to iterate over
 * @pgsz: Page size to split the list into
 *
 * pgsz must be <= PAGE_SIZE or computed by ib_umem_find_best_pgsz(). The
 * returned DMA blocks will be aligned to pgsz and span the range:
 * ALIGN_DOWN(umem->address, pgsz) to ALIGN(umem->address + umem->length, pgsz)
 *
 * Performs exactly ib_umem_num_dma_blocks() iterations.
 */
#define rdma_umem_for_each_dma_block(umem, biter, pgsz)   \
    for (__rdma_umem_block_iter_start(biter, umem, pgsz); \
         __rdma_umem_block_iter_next(biter);)

int dma_map_sgtable(struct device *dev, struct sg_table *sgt,
    enum dma_data_direction dir, unsigned long attrs)
{
    int nents;

    /* 该API是对它的封装，意为实现成功返回0、失败返回负数的规范化接口 */
    nents = __dma_map_sg_attrs(dev, sgt->sgl, sgt->orig_nents, dir, attrs);
    if (nents < 0)
        return nents;
    sgt->nents = nents; // 再更新它一把，表示成功DMA映射的entry数量
    return 0;
}

static int __dma_map_sg_attrs(struct device *dev, struct scatterlist *sg,
    int nents, enum dma_data_direction dir, unsigned long attrs)
{
    const struct dma_map_ops *ops = get_dma_ops(dev);
    int                       ents;

    BUG_ON(!valid_dma_direction(dir));

    if (WARN_ON_ONCE(!dev->dma_mask))
        return 0;

    /* 直接映射（不需要IOMMU）：物理地址直接作为总线地址使用 */
    if (dma_map_direct(dev, ops) || arch_dma_map_sg_direct(dev, sg, nents))
        ents = dma_direct_map_sg(dev, sg, nents, dir, attrs);
    else /* IOMMU版本的映射函数 */
        ents = ops->map_sg(dev, sg, nents, dir, attrs);

    return ents;
}

int dma_direct_map_sg(struct device *dev, struct scatterlist *sgl, int nents,
    enum dma_data_direction dir, unsigned long attrs)
{
    int                 i;
    struct scatterlist *sg;

    /* 遍历散列列表：对每段物理内存做映射，记录它的DMA地址和DMA长度（若有该成员）*/
    for_each_sg(sgl, sg, nents, i)
    {
        /* 单页映射：处理单个物理页的DMA地址转换与Cache同步 */
        sg->dma_address = dma_direct_map_page(dev, sg_page(sg),
            sg->offset, sg->length, dir, attrs); // 更新sg->dma_address
        if (sg->dma_address == DMA_MAPPING_ERROR)
            goto out_unmap;
        sg_dma_len(sg) = sg->length; // 更新sg->dma_length或sg->length
    }

    return nents;

out_unmap:
    /* 该接口封装了dma_direct_unmap_page，回滚已经映射的每一个sg entry */
    dma_direct_unmap_sg(dev, sgl, i /* 回滚数量 */, dir, attrs | DMA_ATTR_SKIP_CPU_SYNC);
    return -EIO;
}

static inline dma_addr_t dma_direct_map_page(struct device *dev,
    struct page *page, unsigned long offset, size_t size,
    enum dma_data_direction dir, unsigned long attrs)
{
    phys_addr_t phys = page_to_phys(page) + offset;
    dma_addr_t  dma_addr = phys_to_dma(dev, phys); // 映射方式是架构相关的，大多为直接赋值

    if (is_swiotlb_force_bounce(dev))
        return swiotlb_map(dev, phys, size, dir, attrs);

    /* 检查该DMA地址是否在设备支持的寻址范围内（通过dev->dma_mask）*/
    if (unlikely(!dma_capable(dev, dma_addr, size, true))) {
        /*
         * 如果超出范围，且启用了swiotlb（软件IO TLB），则使用反弹缓冲区（Bounce Buffer）
         * 即把数据拷贝到设备能访问的低端内存区域，然后返回该区域的DMA地址
         */
        if (swiotlb_force != SWIOTLB_NO_FORCE)
            return swiotlb_map(dev, phys, size, dir, attrs);

        return DMA_MAPPING_ERROR; // DMA addr overflow
    }

    /*
     * 最重要的Cache同步：如果设备不是Cache一致的，则根据dir方向与设备进行数据同步：
     *   DMA_TO_DEVICE：冲刷（Flush） CPU Cache，将CPU修改的数据写回内存，让设备能看到最新数据
     *   DMA_FROM_DEVICE：作废（Invalidate） CPU Cache，强制CPU下次从内存读取，避免读到设备写入前的旧数据
     */
    if (!dev_is_dma_coherent(dev) && !(attrs & DMA_ATTR_SKIP_CPU_SYNC))
        arch_sync_dma_for_device(phys, size, dir);
    return dma_addr; // 返回DMA地址
}

/*
 * IB block DMA iterator
 *
 * Iterates the DMA-mapped SGL in contiguous memory blocks aligned
 * to a HW supported page size.
 */
struct ib_block_iter {
    /* internal states */
    struct scatterlist *__sg; /* sg holding the current aligned block */
    dma_addr_t          __dma_addr; /* unaligned DMA address of this block */
    size_t              __sg_numblocks; /* ib_umem_num_dma_blocks() */
    unsigned int        __sg_nents; /* number of SG entries */
    unsigned int        __sg_advance; /* number of bytes to advance in sg in next step */
    unsigned int        __pg_bit; /* alignment of current block */
};

/**
 * rdma_umem_for_each_dma_block - iterate over contiguous DMA blocks of the umem
 * @umem: umem to iterate over
 * @pgsz: Page size to split the list into
 *
 * pgsz must be <= PAGE_SIZE or computed by ib_umem_find_best_pgsz(). The
 * returned DMA blocks will be aligned to pgsz and span the range:
 * ALIGN_DOWN(umem->address, pgsz) to ALIGN(umem->address + umem->length, pgsz)
 *
 * Performs exactly ib_umem_num_dma_blocks() iterations.
 */
#define rdma_umem_for_each_dma_block(umem, biter, pgsz)   \
    for (__rdma_umem_block_iter_start(biter, umem, pgsz); \
         __rdma_umem_block_iter_next(biter);)

static inline void __rdma_umem_block_iter_start(struct ib_block_iter *biter,
    struct ib_umem *umem, unsigned long pgsz)
{
    __rdma_block_iter_start(biter, umem->sgt_append.sgt.sgl,
        umem->sgt_append.sgt.nents, pgsz);
    biter->__sg_advance = ib_umem_offset(umem) & ~(pgsz - 1);
    biter->__sg_numblocks = ib_umem_num_dma_blocks(umem, pgsz);
}

void __rdma_block_iter_start(struct ib_block_iter *biter,
    struct scatterlist *sglist, unsigned int nents,
    unsigned long pgsz)
{
    memset(biter, 0, sizeof(struct ib_block_iter));
    biter->__sg = sglist;
    biter->__sg_nents = nents;

    /* Driver provides best block size to use */
    biter->__pg_bit = __fls(pgsz);
}

static inline bool __rdma_umem_block_iter_next(struct ib_block_iter *biter)
{
    return __rdma_block_iter_next(biter) && biter->__sg_numblocks--;
}

bool __rdma_block_iter_next(struct ib_block_iter *biter)
{
    unsigned int block_offset;
    unsigned int sg_delta;

    if (!biter->__sg_nents || !biter->__sg)
        return false;

    /* 核心代码：获取每个连续物理页面中每个物理页面的DMA地址 */
    biter->__dma_addr = sg_dma_address(biter->__sg) + biter->__sg_advance;
    block_offset = biter->__dma_addr & (BIT_ULL(biter->__pg_bit) - 1);
    sg_delta = BIT_ULL(biter->__pg_bit) - block_offset;

    if (sg_dma_len(biter->__sg) - biter->__sg_advance > sg_delta) {
        biter->__sg_advance += sg_delta; // 向前推进一个物理页面
    } else {
        biter->__sg_advance = 0;
        biter->__sg = sg_next(biter->__sg); // 更新到下一个连续物理页
        biter->__sg_nents--;
    }

    return true;
}

/**
 * rdma_block_iter_dma_address - get the aligned dma address of the current
 * block held by the block iterator.
 * @biter: block iterator holding the memory block
 */
static inline dma_addr_t
rdma_block_iter_dma_address(struct ib_block_iter *biter)
{
    return biter->__dma_addr & ~(BIT_ULL(biter->__pg_bit) - 1);
}


