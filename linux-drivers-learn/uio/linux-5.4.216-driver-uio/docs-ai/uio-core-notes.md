# Linux UIO 核心源码剖析：`drivers/uio/uio.c`（v5.4.216）

> 文件：`linux-drivers-learn/uio/linux-5.4.216-driver-uio/uio.c`，共 1049 行
> 作用：UIO（Userspace I/O）框架的**核心层**，负责把「一块物理内存 + 一个中断」变成用户态可用的 `/dev/uioN` 字符设备。

---

## 目录

- [一、总：UIO 到底解决什么问题](#一总uio-到底解决什么问题)
  - [1.1 设计动机](#11-设计动机)
  - [1.2 三层架构](#12-三层架构)
  - [1.3 uio.c 的 5 项职责](#13-uioc-的-5-项职责)
  - [1.4 关键数据结构](#14-关键数据结构)
  - [1.5 全景图](#15-全景图)
- [二、分：逐段拆解源码](#二分逐段拆解源码)
  - [2.1 全局资源（L28–L36）](#21-全局资源l28l36)
  - [2.2 sysfs：maps 目录（L42–L123）](#22-sysfsmaps-目录l42l123)
  - [2.3 sysfs：portio 目录（L125–L211）](#23-sysfsportio-目录l125l211)
  - [2.4 sysfs：设备级属性与 class（L213–L277）](#24-sysfs设备级属性与-classl213l277)
  - [2.5 属性批量创建/销毁（L282–L397）](#25-属性批量创建销毁l282l397)
  - [2.6 minor 分配（L399–L421）](#26-minor-分配l399l421)
  - [2.7 中断 → 事件通知（L423–L452）](#27-中断--事件通知l423l452)
  - [2.8 字符设备接口（L454–L653）](#28-字符设备接口l454l653)
  - [2.9 mmap：三种内存类型的映射策略（L655–L814）](#29-mmap三种内存类型的映射策略l655l814)
  - [2.10 字符设备骨架与 class 初始化（L816–L899）](#210-字符设备骨架与-class-初始化l816l899)
  - [2.11 注册与注销（L901–L1033）](#211-注册与注销l901l1033)
  - [2.12 模块出入口（L1035–L1048）](#212-模块出入口l1035l1048)
- [三、总：生命周期、并发与设计要点](#三总生命周期并发与设计要点)
  - [3.1 一次完整生命周期](#31-一次完整生命周期)
  - [3.2 锁与并发矩阵](#32-锁与并发矩阵)
  - [3.3 引用计数四条链](#33-引用计数四条链)
  - [3.4 八个可复用的内核编码套路](#34-八个可复用的内核编码套路)
  - [3.5 用户态最小用法](#35-用户态最小用法)
  - [3.6 FAQ / 易错点](#36-faq--易错点)

---

## 一、总：UIO 到底解决什么问题

### 1.1 设计动机

大量外设（FPGA 加速卡、工业采集卡、自定义 PCI 卡、QEMU EDU 这类教学设备）的诉求非常简单：

- 把 BAR 寄存器映射给用户态，用户态自己读写；
- 中断来了**只通知用户态**，具体 acknowledge、清标志、后续处理全在用户态做。

如果为此写一个完整的内核驱动，要写 `file_operations`、`mmap`、`poll`、中断下半部、字符设备注册……每个设备重复一遍。UIO 把这些**通用胶水代码**收敛到一个公共核心 `uio.c` 中，驱动只需填一个 `struct uio_info` 描述「我有几块内存、中断号是多少、中断来了我做什么」。

一句话：**UIO 内核侧只做「资源登记 + 中断搬运」，业务逻辑搬到用户态。**

### 1.2 三层架构

```mermaid
flowchart TB
    subgraph USER["用户态"]
        APP["应用程序<br/>open / read / write / mmap / poll"]
    end

    subgraph CORE["内核 · uio.c（本文档主题）"]
        CDEV["字符设备 /dev/uioN<br/>uio_fops"]
        SYSFS["sysfs 视图<br/>name / version / event<br/>maps/mapN、portio/portN"]
        EV["事件核心<br/>event 计数 + 等待队列 + fasync"]
        MM["资源映射<br/>mmap 分发"]
        REG["注册框架<br/>__uio_register_device"]
    end

    subgraph DRV["内核 · 具体 UIO 驱动"]
        INFO["struct uio_info<br/>mem[] / port[] / irq / handler"]
        HANDLER["handler(irq, info)"]
    end

    HW["硬件 / 中断控制器"]

    APP --> CDEV
    APP -.-> SYSFS
    CDEV --> EV
    CDEV --> MM
    MM --> INFO
    HW --> HANDLER
    HANDLER --> EV
    DRV --> REG
    REG --> CDEV

    classDef u fill:#0d47a1,color:#ffffff,stroke:#ffffff
    classDef c fill:#1b5e20,color:#ffffff,stroke:#ffffff
    classDef d fill:#4a148c,color:#ffffff,stroke:#ffffff
    class APP u
    class CDEV,SYSFS,EV,MM,REG c
    class INFO,HANDLER d
```

典型具体驱动：`uio_pdrv_genirq.c`（platform + 设备树）、`uio_pci_generic.c`、`uio_dmem_genirq.c`，以及本仓库 `mycode1/example_uio.c`。

### 1.3 uio.c 的 5 项职责

| # | 职责 | 对应代码位置 |
|---|------|-------------|
| 1 | 注册一整段字符设备号 `0..(1<<20)`，挂 `uio_fops` | `uio_major_init()` L828 |
| 2 | 在 `/sys/class/uio/uioN/` 下导出 name/version/event，并在 `maps/`、`portio/` 子目录导出资源细节 | L42–L397 |
| 3 | 把硬件中断折叠成**一个可累加的计数器**，通过等待队列 + fasync 通知用户态 | L427–L452、L563–L616 |
| 4 | 把 `uio_info->mem[]` 通过 `mmap` 映射给用户态（PHYS / LOGICAL / VIRTUAL / IOVA） | L655–L814 |
| 5 | 提供 `uio_register_device()` / `uio_unregister_device()` 生命周期，并保证**设备注销后 fd 仍打开**时不炸 | L916–L1033 |

### 1.4 关键数据结构

| 结构体 | 谁分配 | 生命周期 | 作用 |
|--------|--------|----------|------|
| `struct uio_info` | **具体驱动**（通常内嵌在驱动私有结构里） | probe → remove | 描述硬件能力：`name/version`、`mem[5]`、`port[5]`、`irq/irq_flags`、4 个回调 |
| `struct uio_device` | `uio.c` 用 `kzalloc` | `register` → 最后一次 `put_device` | 核心运行时对象：`minor`、`event`、`wait`、`async_queue`、`info`、`info_lock`、`map_dir`、`portio_dir` |
| `struct uio_listener` | 每次 `open()` | `open` → `release` | 每个 fd 一份，保存 `event_count` 基线 |
| `struct uio_map` / `struct uio_portio` | 创建 sysfs 属性时 | `kobject_put` 归零时 `kfree` | kobject 包装壳，把 `uio_mem`/`uio_port` 挂到 sysfs 树 |
| `struct uio_mem` / `struct uio_port` | `uio_info` 内嵌数组（各 5 个） | 跟随 `uio_info` | 单块内存 / IO 端口描述 |

`uio_info` 中驱动需要填的核心字段（详见 `include/linux/uio_driver.h`）：

| 字段 | 说明 |
|------|------|
| `name` / `version` | 必须有，显示在 sysfs |
| `mem[MAX_UIO_MAPS]` | 每项：`name`、`addr`、`size`、`offs`、`memtype`；`size==0` 表示数组结束 |
| `port[MAX_UIO_PORT_REGIONS]` | x86 IO 端口描述，`porttype` ∈ none/x86/gpio/other |
| `irq` | 中断号；`UIO_IRQ_NONE(0)` = 无中断，`UIO_IRQ_CUSTOM(-1)` = 驱动自己管中断 |
| `irq_flags` | 传给 `request_irq` 的标志 |
| `handler` | **必填（有中断时）**：内核中断处理函数 |
| `irqcontrol` | 可选：用户态 `write()` 打开/关闭中断 |
| `open` / `release` | 可选：fd 打开/关闭回调（如 Runtime PM） |
| `mmap` | 可选：完全接管 mmap |
| `priv` | 驱动私有数据 |
| `uio_dev` | **uio.c 回填**，驱动别动 |

### 1.5 全景图

```mermaid
flowchart LR
    R["uio_register_device"] --> I["kzalloc uio_device"]
    I --> M["uio_get_minor<br/>idr_alloc"]
    M --> D["device_add<br/>/sys/class/uio/uioN"]
    D --> A["uio_dev_add_attributes<br/>maps/ + portio/"]
    A --> Q["request_irq<br/>uio_interrupt"]
    Q --> U["/proc/devices + udev<br/>/dev/uioN 可用"]

    classDef s fill:#01579b,color:#ffffff,stroke:#ffffff
    class R,I,M,D,A,Q,U s
```

---

## 二、分：逐段拆解源码

### 2.1 全局资源（L28–L36）

```c
#define UIO_MAX_DEVICES		(1U << MINORBITS)

static int uio_major;
static struct cdev *uio_cdev;
static DEFINE_IDR(uio_idr);
static const struct file_operations uio_fops;

/* Protect idr accesses */
static DEFINE_MUTEX(minor_lock);
```

| 符号 | 含义 |
|------|------|
| `UIO_MAX_DEVICES = 1 << MINORBITS` | `MINORBITS=20`，即 **1048576** 个次设备号。UIO 一次性占用一整段 major 下的全部 minor |
| `uio_major` | 动态申请到的设备号主号，`mkdev(uio_major, minor)` 拼出 `dev_t` |
| `uio_cdev` | 单一 `cdev`，覆盖 `0..UIO_MAX_DEVICES` 全段（不是每设备一个 cdev） |
| `uio_idr` | **minor → uio_device 的映射表**，`open()` 时用 `iminor(inode)` 反查 |
| `minor_lock` | 保护 `uio_idr` 的所有访问（alloc / remove / find） |

> 设计要点：**major 只有一个、cdev 只有一个**，通过 IDR 把「次设备号」动态分配给设备。这比 `register_chrdev` 静态区间更省资源，也比每个设备 `cdev_add` 更简单。

### 2.2 sysfs：maps 目录（L42–L123）

UIO 需要在 `/sys/class/uio/uio0/maps/map0/` 下建 `name/addr/size/offset` 四个文件。这些文件不属于某个 `struct device`，而是属于一个**裸 kobject 目录**，因此不能直接用 `DEVICE_ATTR`，要自己写 `kobj_type` + `sysfs_ops`。

```c
struct uio_map {
	struct kobject kobj;
	struct uio_mem *mem;
};
#define to_map(map) container_of(map, struct uio_map, kobj)
```

**三步套路（Linux 中「kobject + 自定义 attr」的标准写法）：**

1. **自定义 attribute 结构体**，把 `show/store` 的函数指针塞进去（`struct map_sysfs_entry`），并让函数签名只关心 `struct uio_mem *`，不关心 kobject；
2. **通用 show 回调** `map_type_show()` 负责「kobject → 业务对象」的翻译：

```c
static ssize_t map_type_show(struct kobject *kobj, struct attribute *attr,
			     char *buf)
{
	struct uio_map *map = to_map(kobj);
	struct uio_mem *mem = map->mem;
	struct map_sysfs_entry *entry;

	entry = container_of(attr, struct map_sysfs_entry, attr);

	if (!entry->show)
		return -EIO;

	return entry->show(mem, buf);
}
```

3. 把 `sysfs_ops` 和默认属性数组塞进 `kobj_type`，释放回调里 `kfree` 外壳：

```c
static const struct sysfs_ops map_sysfs_ops = {
	.show = map_type_show,
};

static struct kobj_type map_attr_type = {
	.release	= map_release,
	.sysfs_ops	= &map_sysfs_ops,
	.default_attrs	= attrs,
};
```

**四个 show 函数的格式细节：**

| 属性 | 实现 | 注意 |
|------|------|------|
| `name` | `sprintf(buf, "%s\n", mem->name)` | `name == NULL` 时**偷偷赋值为 `""`**（`mem->name` 非 const 才能这么干），避免 `%s` 打印 NULL |
| `addr` | `sprintf(buf, "%pa\n", &mem->addr)` | `%pa` 是 `phys_addr_t` 专用格式，自动适配 32/64 位 |
| `size` | `sprintf(buf, "%pa\n", &mem->size)` | 复用 `%pa`，因为 `resource_size_t` 本质也是物理地址宽度 |
| `offset` | `sprintf(buf, "0x%llx\n", (unsigned long long)mem->offs)` | `offs` **仅用于展示**，核心 mmap 逻辑并不使用它（历史遗留字段） |

> `%pa` 的坑：`printk` 家族的 `%p` 默认会做地址哈希（`%pK`/`no_hash_pointers` 相关），但 `%pa` 是例外，专用于物理地址原样输出。

### 2.3 sysfs：portio 目录（L125–L211）

结构与 maps **完全同构**，只是对象换成 `struct uio_port`，属性换成 `name/start/size/porttype`。唯一有信息量的是 `porttype`：

```c
static ssize_t portio_porttype_show(struct uio_port *port, char *buf)
{
	const char *porttypes[] = {"none", "x86", "gpio", "other"};

	if ((port->porttype < 0) || (port->porttype > UIO_PORT_OTHER))
		return -EINVAL;

	return sprintf(buf, "port_%s\n", porttypes[port->porttype]);
}
```

- 数组下标与 `enum uio_port_type { UIO_PORT_NONE, UIO_PORT_X86, UIO_PORT_GPIO, UIO_PORT_OTHER }` 一一对应；
- **先做范围检查再索引**，防止驱动填了非法值导致越界读。

> 读代码时可以把 2.2 和 2.3 看成「同一份模板抄了两遍」，`map_*` ↔ `portio_*` 一一对应，快速扫过即可。

### 2.4 sysfs：设备级属性与 class（L213–L277）

设备级属性走标准 `DEVICE_ATTR_RO`，挂到 class 上：

```c
static ssize_t name_show(struct device *dev,
			 struct device_attribute *attr, char *buf)
{
	struct uio_device *idev = dev_get_drvdata(dev);
	int ret;

	mutex_lock(&idev->info_lock);
	if (!idev->info) {
		ret = -EINVAL;
		dev_err(dev, "the device has been unregistered\n");
		goto out;
	}

	ret = sprintf(buf, "%s\n", idev->info->name);
```

**这段的重点不是 sprintf，而是 `info_lock` + `if (!idev->info)` 的组合：**

- `uio_unregister_device()` 会在持有 `info_lock` 时把 `idev->info = NULL`；
- 所以任何读 `idev->info->xxx` 的路径都必须持锁并判空，否则就是 **UAF**（`uio_info` 通常和驱动私有结构一起被释放）。

`event` 属性则故意**不加锁**（读原子量即可）：

```c
static ssize_t event_show(struct device *dev,
			  struct device_attribute *attr, char *buf)
{
	struct uio_device *idev = dev_get_drvdata(dev);
	return sprintf(buf, "%u\n", (unsigned int)atomic_read(&idev->event));
}
```

再用 `ATTRIBUTE_GROUPS` + class 的 `dev_groups` 一次性挂上：

```c
static struct attribute *uio_attrs[] = {
	&dev_attr_name.attr,
	&dev_attr_version.attr,
	&dev_attr_event.attr,
	NULL,
};
ATTRIBUTE_GROUPS(uio);

/* UIO class infrastructure */
static struct class uio_class = {
	.name = "uio",
	.dev_groups = uio_groups,
};
```

- `ATTRIBUTE_GROUPS(uio)` 宏生成 `uio_group` 和 `uio_groups[]`，省掉手写 `attribute_group`；
- 用 `dev_groups` 而不是 `class_create(..., attrs)` 的旧写法，**属性组的生命周期随 class 管理**，也不会在设备热插拔时重复创建。

### 2.5 属性批量创建/销毁（L282–L397）

`uio_dev_add_attributes()` 负责把 `mem[]` / `port[]` 里**有效条目**变成 sysfs 子目录，核心是**懒创建**：只有真的存在第 0 个有效 map 时，才创建 `maps/` 目录。

```c
	for (mi = 0; mi < MAX_UIO_MAPS; mi++) {
		mem = &idev->info->mem[mi];
		if (mem->size == 0)
			break;
		if (!map_found) {
			map_found = 1;
			idev->map_dir = kobject_create_and_add("maps",
							&idev->dev.kobj);
			if (!idev->map_dir) {
				ret = -ENOMEM;
				goto err_map;
			}
		}
		map = kzalloc(sizeof(*map), GFP_KERNEL);
```

关键点：

1. **`size == 0` 即结束**：`uio_info->mem[]` 是定长 5 的数组，用 `size==0` 当哨兵，驱动无需显式告诉个数；
2. **懒创建目录**：`maps/` / `portio/` 只创建一次，且只在有内容时创建；
3. **`kobject_init` + `kobject_add`** 两步走（`kobject_create_and_add` 其实是二者的封装），便于在 `add` 失败时统一在 `release` 里释放；
4. **`kobject_uevent(KOBJ_ADD)`**：给 udev/mdev 发事件，允许用户空间规则在 map 出现时做动作；
5. 双向指针 `map->mem = mem; mem->map = map;` 让删除阶段能反向找到外壳。

**错误回滚链**是 Linux 常见风格——每个 `goto` 标签只负责「回滚到上一步」：

```c
err_portio:
	pi--;
err_portio_kobj:
	for (; pi >= 0; pi--) {
		port = &idev->info->port[pi];
		portio = port->portio;
		kobject_put(&portio->kobj);
	}
	kobject_put(idev->portio_dir);
err_map:
	mi--;
err_map_kobj:
	for (; mi >= 0; mi--) {
		mem = &idev->info->mem[mi];
		map = mem->map;
		kobject_put(&map->kobj);
	}
	kobject_put(idev->map_dir);
```

- `pi--` / `mi--` 的原因是：失败的那一项**没成功 add**，只需回滚它之前的；
- `kobject_put()` 内部对 `NULL` 有保护（`if (kobj)`），所以 `map_dir/portio_dir` 未创建时不会崩；
- `kobject_put()` 触发引用计数归零 → 调 `map_release()` → `kfree(map)`，**自己释放自己**，这是 kobject 生命周期模型的精髓。

`uio_dev_del_attributes()` 是它的镜像：遍历、`kobject_put` 每个子项，最后 `kobject_put` 两个目录。

> 注意**调用顺序**：`del_attributes()` 必须在 `device_unregister()` **之前**调用，因为子 kobject 的父是 `idev->dev.kobj`。

### 2.6 minor 分配（L399–L421）

```c
static int uio_get_minor(struct uio_device *idev)
{
	int retval = -ENOMEM;

	mutex_lock(&minor_lock);
	retval = idr_alloc(&uio_idr, idev, 0, UIO_MAX_DEVICES, GFP_KERNEL);
	if (retval >= 0) {
		idev->minor = retval;
		retval = 0;
	} else if (retval == -ENOSPC) {
		dev_err(&idev->dev, "too many uio devices\n");
		retval = -EINVAL;
	}
	mutex_unlock(&minor_lock);
	return retval;
}
```

| 细节 | 说明 |
|------|------|
| `idr_alloc(idr, ptr, start, end, gfp)` | 在 `[0, UIO_MAX_DEVICES)` 内找空闲 id，并把 `idev` 作为指针存进去；**返回值就是 minor** |
| `-ENOSPC` → `-EINVAL` | 号段用尽，转成更符合 `probe()` 语义的错误码 |
| `-ENOMEM` 原样返回 | `GFP_KERNEL` 分配 IDR 节点失败 |
| 为什么不用 `ida_alloc` | 因为还要「id → 指针」的映射，`idr` 一步到位 |

`uio_free_minor()` 一句 `idr_remove`；`open()` 里 `idr_find(&uio_idr, iminor(inode))` 完成**次设备号 → uio_device** 的反查。

### 2.7 中断 → 事件通知（L423–L452）

这是 UIO 的「心脏」，全部逻辑只有 3 行：

```c
void uio_event_notify(struct uio_info *info)
{
	struct uio_device *idev = info->uio_dev;

	atomic_inc(&idev->event);
	wake_up_interruptible(&idev->wait);
	kill_fasync(&idev->async_queue, SIGIO, POLL_IN);
}
EXPORT_SYMBOL_GPL(uio_event_notify);
```

| 动作 | 目的 |
|------|------|
| `atomic_inc(&idev->event)` | **无锁累加计数**，这是「事件队列」的极简替代品 |
| `wake_up_interruptible(&idev->wait)` | 唤醒阻塞在 `read()`/`poll()` 的进程 |
| `kill_fasync(..., SIGIO, POLL_IN)` | 给注册了 `FASYNC` 的进程发 `SIGIO`，实现纯信号驱动 |

内核中断入口：

```c
static irqreturn_t uio_interrupt(int irq, void *dev_id)
{
	struct uio_device *idev = (struct uio_device *)dev_id;
	irqreturn_t ret;

	ret = idev->info->handler(irq, idev->info);
	if (ret == IRQ_HANDLED)
		uio_event_notify(idev->info);

	return ret;
}
```

**两个关键语义：**

1. `handler` 是**具体驱动**提供的（如 `uio_pdrv_genirq_handler`），uio.c 只做转发——这就是「UIO 内核侧不写业务逻辑」的落地方式；
2. **只有返回 `IRQ_HANDLED` 才通知**：`IRQ_NONE`（不是我的中断，共享中断场景）和 `IRQ_WAKE_THREAD`（转线程化）都不计数，避免误唤醒。

> `uio_event_notify()` 被 `EXPORT_SYMBOL_GPL`，意味着驱动也可以在**自己的上下文**里主动调用（比如用工作队列做中断下半部，处理完再通知），不强制在硬中断里。

### 2.8 字符设备接口（L454–L653）

#### (1) `uio_open()` — 三层引用计数的建立

```c
static int uio_open(struct inode *inode, struct file *filep)
{
	struct uio_device *idev;
	struct uio_listener *listener;
	int ret = 0;

	mutex_lock(&minor_lock);
	idev = idr_find(&uio_idr, iminor(inode));
	mutex_unlock(&minor_lock);
	if (!idev) {
		ret = -ENODEV;
		goto out;
	}

	get_device(&idev->dev);

	if (!try_module_get(idev->owner)) {
		ret = -ENODEV;
		goto err_module_get;
	}

	listener = kmalloc(sizeof(*listener), GFP_KERNEL);
	if (!listener) {
		ret = -ENOMEM;
		goto err_alloc_listener;
	}

	listener->dev = idev;
	listener->event_count = atomic_read(&idev->event);
	filep->private_data = listener;
```

依次建立三样东西，**失败时严格逆序回滚**：

| 资源 | 获取 | 释放 | 失败标签 |
|------|------|------|----------|
| `struct device` 引用 | `get_device()` | `put_device()` | `err_module_get` |
| 驱动模块引用 | `try_module_get(idev->owner)` | `module_put()` | `err_alloc_listener` |
| `listener` 内存 | `kmalloc()` | `kfree()` | `err_infoopen` |

- `get_device()` 保证 **fd 活着时 `uio_device` 不会被 `kfree`**；
- `try_module_get(idev->owner)` 保证 **fd 活着时具体驱动模块不能被卸载**（否则 `info->open/mmap/handler` 全成野指针）；
- `listener->event_count = atomic_read(...)` 是**基线快照**：新打开的设备立刻 `read()` 不会读到「历史中断」。

然后调驱动回调：

```c
	mutex_lock(&idev->info_lock);
	if (!idev->info) {
		mutex_unlock(&idev->info_lock);
		ret = -EINVAL;
		goto err_infoopen;
	}

	if (idev->info->open)
		ret = idev->info->open(idev->info, inode);
	mutex_unlock(&idev->info_lock);
	if (ret)
		goto err_infoopen;

	return 0;
```

> 注意 `info->open` 的返回值**函数名用的是 `err_infoopen` 但实际是通用失败**；并且在锁内调用驱动回调 → 驱动回调里不能再取 `info_lock`（不可重入 mutex）。

#### (2) `uio_release()`

```c
static int uio_release(struct inode *inode, struct file *filep)
{
	int ret = 0;
	struct uio_listener *listener = filep->private_data;
	struct uio_device *idev = listener->dev;

	mutex_lock(&idev->info_lock);
	if (idev->info && idev->info->release)
		ret = idev->info->release(idev->info, inode);
	mutex_unlock(&idev->info_lock);

	module_put(idev->owner);
	kfree(listener);
	put_device(&idev->dev);
	return ret;
}
```

释放顺序与 open 严格相反。**`idev->info` 必须判空**——因为设备可能已被 `uio_unregister_device()` 注销，而 fd 还开着。

#### (3) `uio_read()` — 阻塞等待事件

```c
static ssize_t uio_read(struct file *filep, char __user *buf,
			size_t count, loff_t *ppos)
{
	struct uio_listener *listener = filep->private_data;
	struct uio_device *idev = listener->dev;
	DECLARE_WAITQUEUE(wait, current);
	ssize_t retval = 0;
	s32 event_count;

	if (count != sizeof(s32))
		return -EINVAL;

	add_wait_queue(&idev->wait, &wait);

	do {
		mutex_lock(&idev->info_lock);
		if (!idev->info || !idev->info->irq) {
			retval = -EIO;
			mutex_unlock(&idev->info_lock);
			break;
		}
		mutex_unlock(&idev->info_lock);

		set_current_state(TASK_INTERRUPTIBLE);

		event_count = atomic_read(&idev->event);
		if (event_count != listener->event_count) {
```

| 细节 | 原因 |
|------|------|
| `count != sizeof(s32)` → `-EINVAL` | ABI 规定只能读 **4 字节**（中断计数） |
| 手写 `add_wait_queue` + `set_current_state` + `schedule()` | 不能用 `wait_event_interruptible()`：还需要①持锁判 `info` 是否失效 ②比较「每 fd 基线」③支持 `O_NONBLOCK` |
| 先 `set_current_state` 再查条件 | **防止丢唤醒**：置状态与检查条件之间不允许有 schedule 窗口 |
| `event_count != listener->event_count` | 用「计数是否变化」判断有无新事件 |
| `copy_to_user` 成功后更新 `listener->event_count` | 保证同一事件不会被同一 fd 读到两次 |
| `O_NONBLOCK` → `-EAGAIN` | 非阻塞语义 |
| `signal_pending` → `-ERESTARTSYS` | 允许 Ctrl-C 中断阻塞 |

**事件的「合并语义」**：如果两个中断在用户态来不及 `read()` 时到达，计数从 0 变成 2，用户态只会读到一个「2」，而不是两次事件。这是 UIO 的**有意设计**——丢弃的是「次数明细」，不是「有事件发生」这个事实。

#### (4) `uio_write()` — 开关中断

```c
static ssize_t uio_write(struct file *filep, const char __user *buf,
			size_t count, loff_t *ppos)
{
	...
	if (count != sizeof(s32))
		return -EINVAL;

	if (copy_from_user(&irq_on, buf, count))
		return -EFAULT;

	mutex_lock(&idev->info_lock);
	if (!idev->info) {
		retval = -EINVAL;
		goto out;
	}

	if (!idev->info->irq) {
		retval = -EIO;
		goto out;
	}

	if (!idev->info->irqcontrol) {
		retval = -ENOSYS;
		goto out;
	}

	retval = idev->info->irqcontrol(idev->info, irq_on);
```

| 检查 | 错误码 | 含义 |
|------|--------|------|
| `!info` | `-EINVAL` | 设备已注销 |
| `!info->irq` | `-EIO` | 本设备根本没有中断 |
| `!info->irqcontrol` | `-ENOSYS` | 驱动没实现开关中断 |
| 返回值 | `retval ? retval : sizeof(s32)` | 成功时返回 4（满足 `write` 语义），失败原样透传 |

典型实现看 `uio_pdrv_genirq_irqcontrol`：`irq_on != 0` 调 `enable_irq`，否则 `disable_irq_nosync`，并用 `__test_and_set_bit` 记录状态防止 depth 失衡。

#### (5) `uio_poll()` 与 `uio_fasync()`

```c
static __poll_t uio_poll(struct file *filep, poll_table *wait)
{
	struct uio_listener *listener = filep->private_data;
	struct uio_device *idev = listener->dev;
	__poll_t ret = 0;

	mutex_lock(&idev->info_lock);
	if (!idev->info || !idev->info->irq)
		ret = -EIO;
	mutex_unlock(&idev->info_lock);

	if (ret)
		return ret;

	poll_wait(filep, &idev->wait, wait);
	if (listener->event_count != atomic_read(&idev->event))
		return EPOLLIN | EPOLLRDNORM;
	return 0;
}
```

- 标准 poll 两段式：**先 `poll_wait()` 挂等待队列，再检查条件**；
- `POLLIN|POLLRDNORM` 表示「可读」；
- ⚠️ 注意 `ret = -EIO` 赋给的是无符号的 `__poll_t`，实际会变成一个大位掩码，语义上不够严谨（意图是报告错误），读代码时按「出错」理解即可；
- `uio_fasync` 一行 `fasync_helper()` 把 async_queue 与 `SIGIO` 绑定。

#### (6) `uio_fops`

```c
static const struct file_operations uio_fops = {
	.owner		= THIS_MODULE,
	.open		= uio_open,
	.release	= uio_release,
	.read		= uio_read,
	.write		= uio_write,
	.mmap		= uio_mmap,
	.poll		= uio_poll,
	.fasync		= uio_fasync,
	.llseek		= noop_llseek,
};
```

`owner = THIS_MODULE`（uio 模块自身）与 `uio_open` 里的 `try_module_get(idev->owner)`（具体驱动）是**两级模块保护**。`noop_llseek` 让 `lseek` 不报错但也不改变 `f_pos`（UIO 是无状态的）。

### 2.9 mmap：三种内存类型的映射策略（L655–L814）

#### (1) 核心约定：`vm_pgoff` 被复用为「map 索引」

```c
static int uio_find_mem_index(struct vm_area_struct *vma)
{
	struct uio_device *idev = vma->vm_private_data;

	if (vma->vm_pgoff < MAX_UIO_MAPS) {
		if (idev->info->mem[vma->vm_pgoff].size == 0)
			return -1;
		return (int)vma->vm_pgoff;
	}
	return -1;
}
```

用户态调用约定：

```c
mmap(NULL, size, PROT_READ|PROT_WRITE, MAP_SHARED, fd, N * getpagesize());
```

`offset = N * PAGE_SIZE` ⇒ 内核 `vm_pgoff = offset >> PAGE_SHIFT = N`，于是 **`vm_pgoff` 直接就是 `mem[N]` 的下标**，而不是页面偏移。这是 UIO 最重要的 ABI 约定，也解释了后面所有「`pgoff - mi`」的写法。

#### (2) `uio_mmap()` 主流程

```c
static int uio_mmap(struct file *filep, struct vm_area_struct *vma)
{
	struct uio_listener *listener = filep->private_data;
	struct uio_device *idev = listener->dev;
	int mi;
	unsigned long requested_pages, actual_pages;
	int ret = 0;

	if (vma->vm_end < vma->vm_start)
		return -EINVAL;

	vma->vm_private_data = idev;

	mutex_lock(&idev->info_lock);
	if (!idev->info) {
		ret = -EINVAL;
		goto out;
	}

	mi = uio_find_mem_index(vma);
	if (mi < 0) {
		ret = -EINVAL;
		goto out;
	}

	requested_pages = vma_pages(vma);
	actual_pages = ((idev->info->mem[mi].addr & ~PAGE_MASK)
			+ idev->info->mem[mi].size + PAGE_SIZE -1) >> PAGE_SHIFT;
	if (requested_pages > actual_pages) {
		ret = -EINVAL;
		goto out;
	}

	if (idev->info->mmap) {
		ret = idev->info->mmap(idev->info, vma);
		goto out;
	}
```

要点：

1. `vma->vm_private_data = idev` 是给 **fault 回调**用的（fault 时拿不到 `file`）；
2. `actual_pages` 的公式里 `addr & ~PAGE_MASK` 就是**首地址在页内的偏移**，所以「非页对齐的起始地址 + size」也能算出真实占用页数；`+ PAGE_SIZE - 1` 是向上取整；
3. **`info->mmap` 回调优先级最高**，驱动可以完全接管（例如映射多个 BAR、做 DMA 一致性处理）；

随后按 `memtype` 分发：

```c
	switch (idev->info->mem[mi].memtype) {
	case UIO_MEM_IOVA:
	case UIO_MEM_PHYS:
		ret = uio_mmap_physical(vma);
		break;
	case UIO_MEM_LOGICAL:
	case UIO_MEM_VIRTUAL:
		ret = uio_mmap_logical(vma);
		break;
	default:
		ret = -EINVAL;
	}
```

#### (3) 物理内存：`uio_mmap_physical()` — 立即建页表

```c
static int uio_mmap_physical(struct vm_area_struct *vma)
{
	struct uio_device *idev = vma->vm_private_data;
	int mi = uio_find_mem_index(vma);
	struct uio_mem *mem;

	if (mi < 0)
		return -EINVAL;
	mem = idev->info->mem + mi;

	if (mem->addr & ~PAGE_MASK)
		return -ENODEV;
	if (vma->vm_end - vma->vm_start > mem->size)
		return -EINVAL;

	vma->vm_ops = &uio_physical_vm_ops;
	if (idev->info->mem[mi].memtype == UIO_MEM_PHYS)
		vma->vm_page_prot = pgprot_noncached(vma->vm_page_prot);

	/*
	 * We cannot use the vm_iomap_memory() helper here,
	 * because vma->vm_pgoff is the map index we looked
	 * up above in uio_find_mem_index(), rather than an
	 * actual page offset into the mmap.
	 */
	return remap_pfn_range(vma,
			       vma->vm_start,
			       mem->addr >> PAGE_SHIFT,
			       vma->vm_end - vma->vm_start,
			       vma->vm_page_prot);
}
```

| 检查 / 动作 | 含义 |
|-------------|------|
| `mem->addr & ~PAGE_MASK` → `-ENODEV` | 物理映射必须**页对齐** |
| `len > mem->size` → `-EINVAL` | 不许越界映射 |
| `pgprot_noncached()` 仅对 `UIO_MEM_PHYS` | 关掉 cache，避免 CPU 读写寄存器被合并/乱序（`UIO_MEM_IOVA` 是 DMA 可见地址，可能需要 cache） |
| `remap_pfn_range()` | **一次性把物理页框装进用户页表**，不需要 `struct page` 做支撑 |
| 注释里的解释 | `vm_pgoff` 已被当索引用了，不能用 `vm_iomap_memory()`；宏观看就是从 `mem->addr` 起「整段硬映射」 |

`uio_physical_vm_ops.access = generic_access_phys` 让 `/proc/self/mem`、gdb 这类通过 `access_process_vm()` 的访问也能落到硬件上（需 `CONFIG_HAVE_IOREMAP_PROT`）。

#### (4) 逻辑/虚拟内存：`uio_vma_fault()` — 按需映射

```c
static vm_fault_t uio_vma_fault(struct vm_fault *vmf)
{
	struct uio_device *idev = vmf->vma->vm_private_data;
	struct page *page;
	unsigned long offset;
	void *addr;
	vm_fault_t ret = 0;
	int mi;

	mutex_lock(&idev->info_lock);
	if (!idev->info) {
		ret = VM_FAULT_SIGBUS;
		goto out;
	}

	mi = uio_find_mem_index(vmf->vma);
	if (mi < 0) {
		ret = VM_FAULT_SIGBUS;
		goto out;
	}

	/*
	 * We need to subtract mi because userspace uses offset = N*PAGE_SIZE
	 * to use mem[N].
	 */
	offset = (vmf->pgoff - mi) << PAGE_SHIFT;

	addr = (void *)(unsigned long)idev->info->mem[mi].addr + offset;
	if (idev->info->mem[mi].memtype == UIO_MEM_LOGICAL)
		page = virt_to_page(addr);
	else
		page = vmalloc_to_page(addr);
	get_page(page);
	vmf->page = page;
```

| 关键点 | 说明 |
|--------|------|
| `offset = (pgoff - mi) << PAGE_SHIFT` | 用户传的 `offset = N*PAGE_SIZE`，`pgoff = N`；减去 `mi`（=N）后得到**区域内真实页偏移**——这就是「pgoff 被借用作索引」的代价 |
| `UIO_MEM_LOGICAL` → `virt_to_page()` | 地址来自 `kmalloc`/直接映射区 |
| `UIO_MEM_VIRTUAL` → `vmalloc_to_page()` | 地址来自 `vmalloc`/`ioremap` 一类非连续区 |
| `get_page(page)` | 把页引用计数 +1，交给用户 VMA 持有，否则页可能被回收 |
| `VM_FAULT_SIGBUS` | 设备已注销或索引非法，直接给进程发 `SIGBUS` |

配套的 `vm_operations_struct`：

```c
static const struct vm_operations_struct uio_logical_vm_ops = {
	.fault = uio_vma_fault,
};

static int uio_mmap_logical(struct vm_area_struct *vma)
{
	vma->vm_flags |= VM_DONTEXPAND | VM_DONTDUMP;
	vma->vm_ops = &uio_logical_vm_ops;
	return 0;
}
```

- `VM_DONTEXPAND`：禁止 `mremap` 扩容（映射的是固定长度内核内存）；
- `VM_DONTDUMP`：`core dump` 时不要把这块内存写进 core 文件；
- **只挂 `vm_ops` 不建页表**，等用户第一次访问触发缺页再映射 → 省内存，且天然支持「大块但只用一部分」。

#### (5) 四种 memtype 对照

| memtype | `addr` 含义 | mmap 路径 | 是否 `pgprot_noncached` |
|---------|-------------|-----------|------------------------|
| `UIO_MEM_PHYS` | 物理地址 | `remap_pfn_range` 立即映射 | ✅ |
| `UIO_MEM_IOVA` | 设备可见的总线地址（IOVA） | `remap_pfn_range` 立即映射 | ❌ |
| `UIO_MEM_LOGICAL` | `kmalloc` 得到的**内核虚拟地址** | fault + `virt_to_page` | ❌ |
| `UIO_MEM_VIRTUAL` | `vmalloc` 得到的**内核虚拟地址** | fault + `vmalloc_to_page` | ❌ |

```mermaid
flowchart TD
    A["用户 mmap(fd, offset = N*PAGE)"] --> B{"vm_pgoff < 5 且 mem[N].size != 0"}
    B -- 否 --> E["-EINVAL"]
    B -- 是 --> C{"info->mmap 存在?"}
    C -- 是 --> F["调用驱动自定义 mmap"]
    C -- 否 --> G{"mem[N].memtype"}
    G -- "PHYS / IOVA" --> H["remap_pfn_range 立即建页表<br/>PHYS 关 cache"]
    G -- "LOGICAL / VIRTUAL" --> I["挂 vm_ops<br/>首次访问触发 fault 映射"]
    G -- 其它 --> E

    classDef ok fill:#1b5e20,color:#ffffff,stroke:#ffffff
    classDef err fill:#b71c1c,color:#ffffff,stroke:#ffffff
    classDef q fill:#0d47a1,color:#ffffff,stroke:#ffffff
    class F,H,I ok
    class E err
    class B,C,G q
```

### 2.10 字符设备骨架与 class 初始化（L816–L899）

```c
static int uio_major_init(void)
{
	static const char name[] = "uio";
	struct cdev *cdev = NULL;
	dev_t uio_dev = 0;
	int result;

	result = alloc_chrdev_region(&uio_dev, 0, UIO_MAX_DEVICES, name);
	if (result)
		goto out;

	result = -ENOMEM;
	cdev = cdev_alloc();
	if (!cdev)
		goto out_unregister;

	cdev->owner = THIS_MODULE;
	cdev->ops = &uio_fops;
	kobject_set_name(&cdev->kobj, "%s", name);

	result = cdev_add(cdev, uio_dev, UIO_MAX_DEVICES);
	if (result)
		goto out_put;

	uio_major = MAJOR(uio_dev);
	uio_cdev = cdev;
	return 0;
```

- `alloc_chrdev_region(&dev, 0, UIO_MAX_DEVICES, "uio")`：动态申请 **一个 major + 2^20 个 minor 的整段区域**；
- `cdev_alloc()` + `cdev_add(cdev, uio_dev, UIO_MAX_DEVICES)`：一个 cdev 覆盖整段，所有次设备共用 `uio_fops`；
- 失败回滚：`cdev_add` 失败只需 `kobject_put(&cdev->kobj)` 释放 cdev，再 `unregister_chrdev_region`。

class 初始化与全局就绪标志：

```c
static int init_uio_class(void)
{
	int ret;

	/* This is the first time in here, set everything up properly */
	ret = uio_major_init();
	if (ret)
		goto exit;

	ret = class_register(&uio_class);
	if (ret) {
		printk(KERN_ERR "class_register failed for uio\n");
		goto err_class_register;
	}

	uio_class_registered = true;

	return 0;

err_class_register:
	uio_major_cleanup();
exit:
	return ret;
}
```

`uio_class_registered` 的作用见下一节：设备注册时若 class 还没好，返回 `-EPROBE_DEFER` 让**驱动稍后重试**，而不是直接失败（解决模块加载顺序 / probe 早于 uio 初始化的问题）。

### 2.11 注册与注销（L901–L1033）

#### (1) `__uio_register_device()`

```c
int __uio_register_device(struct module *owner,
			  struct device *parent,
			  struct uio_info *info)
{
	struct uio_device *idev;
	int ret = 0;

	if (!uio_class_registered)
		return -EPROBE_DEFER;

	if (!parent || !info || !info->name || !info->version)
		return -EINVAL;

	info->uio_dev = NULL;

	idev = kzalloc(sizeof(*idev), GFP_KERNEL);
	...
	idev->owner = owner;
	idev->info = info;
	mutex_init(&idev->info_lock);
	init_waitqueue_head(&idev->wait);
	atomic_set(&idev->event, 0);

	ret = uio_get_minor(idev);
```

**为什么这里用 `device_initialize` + 手工填字段，而不是 `device_create`？**

```c
	device_initialize(&idev->dev);
	idev->dev.devt = MKDEV(uio_major, idev->minor);
	idev->dev.class = &uio_class;
	idev->dev.parent = parent;
	idev->dev.release = uio_device_release;
	dev_set_drvdata(&idev->dev, idev);

	ret = dev_set_name(&idev->dev, "uio%d", idev->minor);
	if (ret)
		goto err_device_create;

	ret = device_add(&idev->dev);
```

因为需要**两阶段**：先 `device_initialize`（能失败、可回滚），再在 `device_add` **之前**把 sysfs 属性目录（`maps/`、`portio/`）准备好——`uio_dev_add_attributes()` 里用 `&idev->dev.kobj` 作父目录，必须在设备「可见」前建好，否则 udev 可能读到不完整的目录树。

> `dev.release = uio_device_release` → `kfree(idev)`：**`uio_device` 的真正释放时机是最后一个 `put_device`**，而不是 `uio_unregister_device` 返回时。这正是「fd 还开着也能安全注销」的基础。

中断申请：

```c
	if (info->irq && (info->irq != UIO_IRQ_CUSTOM)) {
		/*
		 * Note that we deliberately don't use devm_request_irq
		 * here. The parent module can unregister the UIO device
		 * and call pci_disable_msi, which requires that this
		 * irq has been freed. However, the device may have open
		 * FDs at the time of unregister and therefore may not be
		 * freed until they are released.
		 */
		ret = request_irq(info->irq, uio_interrupt,
				  info->irq_flags, info->name, idev);
```

**这段注释是全文最有价值的注释之一**，必须理解：

- 如果用 `devm_request_irq`，IRQ 会在 `dev` 的 release 里才释放；
- 但父驱动（如 PCI 驱动）可能在 `remove()` 中调用 `uio_unregister_device()` 后**立刻** `pci_disable_msi()`（后者要求 IRQ 已 `free_irq`）；
- 而 `dev` 的 release 被「还开着的 fd」推迟了 → 顺序对不上就会崩；
- 所以这里**手动 `request_irq`，并在 `uio_unregister_device()` 中立刻 `free_irq`**。

错误回滚链（**顺序极重要**）：

```c
err_request_irq:
	uio_dev_del_attributes(idev);
err_uio_dev_add_attributes:
	device_del(&idev->dev);
err_device_create:
	uio_free_minor(idev->minor);
	put_device(&idev->dev);
	return ret;
```

`属性 → device_del → minor → put_device` 严格逆序；`put_device` 会触发 `uio_device_release()` 释放 `idev`，必须放最后。

#### (2) `uio_unregister_device()` — 热拔插安全的模板

```c
void uio_unregister_device(struct uio_info *info)
{
	struct uio_device *idev;
	unsigned long minor;

	if (!info || !info->uio_dev)
		return;

	idev = info->uio_dev;
	minor = idev->minor;

	mutex_lock(&idev->info_lock);
	uio_dev_del_attributes(idev);

	if (info->irq && info->irq != UIO_IRQ_CUSTOM)
		free_irq(info->irq, idev);

	idev->info = NULL;
	mutex_unlock(&idev->info_lock);

	wake_up_interruptible(&idev->wait);
	kill_fasync(&idev->async_queue, SIGIO, POLL_HUP);

	device_unregister(&idev->dev);

	uio_free_minor(minor);
```

**这是整个文件的「安全阀」，逐行看：**

| 步骤 | 目的 |
|------|------|
| 持 `info_lock` 删属性 | 避免与 sysfs 读并发；且 sysfs 读也会拿同一把锁 |
| `free_irq()` | 保证 `uio_interrupt` 不会再进来访问 `idev->info` |
| **`idev->info = NULL`** | **核心**：此后所有 file op 都会命中「设备已注销」分支返回 `-EIO/-EINVAL`，而不是解引用已释放的 `uio_info` |
| `wake_up_interruptible` | 唤醒阻塞在 `read()` 的进程，让它醒来发现 `!info` 后返回 |
| `kill_fasync(..., POLL_HUP)` | 告诉 async 用户「设备没了」 |
| `device_unregister()` | 从 sysfs/class 摘除并 `put_device`（**fd 还开着时这里不会真正 `kfree`**） |
| `uio_free_minor()` | 释放 minor，注意**在 `device_unregister` 之后**（`idev` 可能已被释放，所以提前把 `minor` 存进局部变量 —— 这是代码里 `unsigned long minor` 的用途） |

> ⚠️ 注意 `minor` 之所以提前保存，是因为 `device_unregister()` 在 fd 已全部关闭的情况下会 `kfree(idev)`，之后再访问 `idev->minor` 就是 UAF。这类「提前把要用的值拷出来」的写法在内核里非常常见。

### 2.12 模块出入口（L1035–L1048）

```c
static int __init uio_init(void)
{
	return init_uio_class();
}

static void __exit uio_exit(void)
{
	release_uio_class();
	idr_destroy(&uio_idr);
}
```

`idr_destroy()` 只释放 IDR 内部节点，**不会**释放被引用的 `idev`（那些由 device 引用计数管理）。

---

## 三、总：生命周期、并发与设计要点

### 3.1 一次完整生命周期

```mermaid
sequenceDiagram
    autonumber
    participant D as 具体驱动
    participant C as uio.c 核心
    participant U as 用户态
    participant H as 硬件

    D->>C: uio_register_device(pdev, info)
    C->>C: kzalloc idev / minor / device_add / 属性 / request_irq
    C-->>D: 0，info->uio_dev 已回填
    Note over C: /dev/uioN 出现

    U->>C: open("/dev/uioN")
    C->>C: get_device + try_module_get + kmalloc listener
    C->>D: info->open()
    U->>C: mmap(offset = N*PAGE_SIZE)
    C->>C: vm_pgoff 当索引 → remap_pfn_range 或 vm_ops
    U->>C: write(fd, &irq_on, 4)
    C->>D: info->irqcontrol(info, irq_on)

    H->>C: 中断
    C->>D: info->handler()
    D-->>C: IRQ_HANDLED
    C->>C: atomic_inc(event) + wake_up + kill_fasync
    C-->>U: read() 返回事件计数
    U->>H: 通过 mmap 的寄存器完成业务处理

    D->>C: uio_unregister_device(info)
    C->>C: 删属性 → free_irq → info = NULL → 唤醒 → device_unregister
    C-->>U: 阻塞的 read/poll 返回 -EIO
    U->>C: close(fd)
    C->>D: info->release()
    C->>C: module_put + kfree(listener) + put_device
    Note over C: 最后一次 put_device 才 kfree(idev)
```

### 3.2 锁与并发矩阵

| 锁 | 保护对象 | 典型使用点 |
|----|----------|------------|
| `minor_lock`（全局 mutex） | `uio_idr` 的增删查 | `uio_get_minor`、`uio_free_minor`、`uio_open` |
| `idev->info_lock`（每设备 mutex） | `idev->info` 指针的**有效性**，以及所有驱动回调 | sysfs 读、open/release/read/write/poll/mmap/fault、register/unregister |
| `atomic_t idev->event` | 事件计数 | `uio_event_notify`、`read`、`poll`、`event_show` |
| 驱动私有锁 | 硬件寄存器、IRQ enable 状态 | `handler`、`irqcontrol`（uio.c 不涉及） |

**`info_lock` 的三条铁律：**

1. 任何 `idev->info->xxx` 解引用前必须持锁并判空；
2. **不要在持锁时睡眠/等待**（`uio_read` 是先把锁放掉再 `schedule()`）；
3. 不要在驱动回调里再取 `info_lock`（不可重入）。

### 3.3 引用计数四条链

| 资源 | +1 | -1 | 保护什么 |
|------|----|----|----------|
| `struct device` | `get_device()` @open | `put_device()` @release | `uio_device` 内存不被提前释放 |
| 驱动模块 | `try_module_get(idev->owner)` @open | `module_put()` @release | 具体驱动的 `info->*` 回调指针有效 |
| `listener` | `kmalloc()` @open | `kfree()` @release | 每 fd 事件基线 |
| `kobject`（map/portio） | `kobject_init` 初值 1 | `kobject_put()` 在 del/rollback | sysfs 子对象释放时机（归零时 `kfree`） |

### 3.4 八个可复用的内核编码套路

| # | 套路 | 出处 |
|---|------|------|
| 1 | **内核只做「搬运工」**：最少的通用逻辑集中到框架，业务下沉用户态/回调 | 全文设计哲学 |
| 2 | **计数代替队列**：`atomic_inc` + 等待队列，天然无锁、无内存分配、可合并 | `uio_event_notify` |
| 3 | **NULL 化代替加锁撤离**：注销时把 `info` 置 NULL，所有入口统一判空 | `uio_unregister_device` |
| 4 | **kobject + 自定义 attr**：非 device 目录的属性导出模板 | `map_type_show` |
| 5 | **懒创建目录**：只有存在有效条目时才创建父目录 | `uio_dev_add_attributes` |
| 6 | **goto 错误链**：每级标签只回滚自己，逆序释放 | register/unregister、add_attributes |
| 7 | **显式 request_irq 而非 devm**：生命周期必须比 `dev` 更早结束 | `__uio_register_device` 注释 |
| 8 | **复用已有字段做 ABI**：`vm_pgoff` 当 map 索引，`offset` 约定成 `N*PAGE_SIZE` | `uio_find_mem_index` |

### 3.5 用户态最小用法

```c
#include <fcntl.h>
#include <unistd.h>
#include <stdint.h>
#include <sys/mman.h>

int fd = open("/dev/uio0", O_RDWR);
if (fd < 0) { /* 检查 /dev/uio0 是否由 udev 生成 */ }

/* 映射 mem[0]：offset 必须是 N * PAGE_SIZE */
void *regs = mmap(NULL, 0x1000, PROT_READ | PROT_WRITE,
                  MAP_SHARED, fd, 0);

uint32_t irq_on = 1;
if (write(fd, &irq_on, 4) != 4) { /* 驱动未实现 irqcontrol → -ENOSYS */ }

for (;;) {
    uint32_t cnt;
    /* 阻塞直到中断；返回值就是累计中断次数 */
    if (read(fd, &cnt, 4) != 4) break;

    /* 用户态自己读寄存器、清中断标志 */
    uint32_t status = *(volatile uint32_t *)((char *)regs + 0x24);
    *(volatile uint32_t *)((char *)regs + 0x64) = status;
}
```

多块内存 / `poll` / 信号驱动：

```c
void *bar1 = mmap(NULL, len, PROT_READ|PROT_WRITE, MAP_SHARED, fd, 1 * getpagesize());

struct pollfd pfd = { .fd = fd, .events = POLLIN };
poll(&pfd, 1, -1);           /* 等价于阻塞 read 的等待 */

fcntl(fd, F_SETOWN, getpid());
fcntl(fd, F_SETFL, O_ASYNC); /* 中断到来时收到 SIGIO */
```

### 3.6 FAQ / 易错点

**Q1：为什么 `read()` 只能读 4 字节？**
A：ABI 固定为 `s32` 中断计数（`count != sizeof(s32)` → `-EINVAL`）。UIO 不传输数据，只传达「有事件」。

**Q2：连续来 10 次中断，用户态只 read 一次会怎样？**
A：会读到计数 `+10`，只丢失「次数明细」，不丢失「发生了中断」这个事实。这是刻意的合并语义。

**Q3：为什么 `mmap` 时 `offset` 要写成 `N * PAGE_SIZE`？**
A：`vm_pgoff = offset >> PAGE_SHIFT` 被复用为 `mem[N]` 的下标（`uio_find_mem_index`）。传 `0` 就是 `mem[0]`，传 `1*PAGE_SIZE` 是 `mem[1]`，最大 5 块。

**Q4：`UIO_MEM_PHYS` 和 `UIO_MEM_LOGICAL` 有什么本质区别？**
A：前者 `addr` 是**物理地址**，走 `remap_pfn_range` 且**关闭 cache**（适合寄存器）；后者 `addr` 是 `kmalloc` 返回的**内核虚拟地址**，走缺页 fault + `virt_to_page`，**保持 cache**（适合共享数据缓冲区）。

**Q5：设备注销了但进程还开着 fd，会崩吗？**
A：不会。`idev->info = NULL` 后所有操作返回错误；`idev` 内存由 `get_device/put_device` 钉住；`free_irq` 保证中断不再进来。

**Q6：为什么没有中断的设备（`irq == 0`）`read` 直接 `-EIO`？**
A：因为 `event` 永远不会递增，阻塞读会永久睡眠。所以 `uio_read`/`uio_poll` 在 `!info->irq` 时直接报错，只允许 `open`/`mmap`（纯内存映射设备）。

**Q7：`handler` 必须自己调 `uio_event_notify()` 吗？**
A：不需要也不应该。`uio_interrupt()` 在 `handler` 返回 `IRQ_HANDLED` 后自动调用；只有当你要把处理放到线程/工作队列、需要**延后通知**时，才在自己的上下文里手动调 `uio_event_notify()`。

**Q8：`example_uio.c` 与本文的对应关系？**
`example_uio_probe()` 填 `info.name/version/irq/handler/irqcontrol/mem[0]` → 调 `uio_register_device()`；`example_handler()` 清中断标志后由 uio.c 自动 `uio_event_notify()`；用户态 `read`/`mmap`/`write` 的行为完全由本文的 `uio_read`/`uio_mmap`/`uio_write` 决定。

**已知小瑕疵（读代码时留意）**

- `uio_poll` 把 `-EIO` 赋给无符号的 `__poll_t`，语义不严谨（应使用 `EPOLLERR`）；
- `map_name_show` / `portio_name_show` 为了规避 `%s` 打印 NULL 而**修改了** `mem->name`，属于「读操作写数据」的副作用；
- `uio_find_mem_index` 在 `fault` 路径里被调用时**没有判 `idev->info` 是否为空**，靠调用方 `uio_vma_fault` 先判空兜住。

---

> 小结：`uio.c` 用大约 1000 行实现了「**资源登记 + 中断折叠 + 内存映射 + 热拔插安全**」四件事，代码密度很高但结构非常规整：sysfs 三套属性（map/portio/device）→ 字符设备五件套（open/release/read/write/poll/mmap）→ 注册注销两条对称路径。掌握它，等于掌握了「如何把一个硬件资源安全地暴露给用户态」的通用范式。
