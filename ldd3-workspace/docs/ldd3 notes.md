# LDD3 阅读笔记

## 1. 字符设备与块设备

- **字符设备**作为字节流访问，类似普通文件。字符驱动程序负责实现这一行为。

  > _“A character (char) device is one that can be accessed as a stream of bytes (like a file); a char driver is in charge of implementing this behavior.”_  
  > **译**：字符设备是一种可作为字节流（像文件一样）访问的设备，字符驱动程序负责实现这一行为。

- 字符设备通过**文件系统节点**（如 `/dev/tty1`）访问。

  > _“Char devices are accessed by means of filesystem nodes.”_  
  > **译**：字符设备通过文件系统节点进行访问。

- 字符设备与普通文件的唯一重要区别：普通文件可任意前后移动，大多数字符设备只是数据通道，只能**顺序访问**。

  > _“The only relevant difference ... is that you can always move back and forth in the regular file, whereas most char devices are just data channels, which you can only access sequentially.”_  
  > **译**：字符设备和常规文件之间的唯一相关区别在于，你可以在常规文件中来回移动，而大多数字符设备仅是数据通道，只能顺序访问。

- 块设备与字符设备的区别仅在于**内核内部管理数据的方式**及**内核/驱动软件接口**。

  > _“... block and char devices differ only in the way data is managed internally by the kernel, and thus in the kernel/driver software interface.”_

## 2. 网络设备

- 网络设备面向**数据包**而非流，驱动程序不关心具体连接，只处理包。

  > _“A network driver knows nothing about individual connections; it only handles packets.”_

- 网络接口没有对应的文件系统节点，只有唯一名称（如 `eth0`）。

  > _“... that name doesn’t have a corresponding entry in the filesystem.”_

## 3. 内核模块基础

- 构建、加载和修改示例驱动是理解驱动工作原理的好方法。

  > _“Building, loading, and modifying these examples are a good way to improve your understanding...”_

- 为 2.6.x 内核构建模块需要**配置并编译好的内核源码树**。

  > _“building modules for 2.6.x requires that you have a configured and built kernel tree on your system.”_

- 模块可通过 `printk` 输出信息，因为 `insmod` 将其链接到内核并允许访问内核公共符号。

  > _“The module can call printk because, after insmod has loaded it, the module is linked to the kernel and can access the kernel’s public symbols...”_

- 每个内核模块**仅注册自身**以服务未来请求，初始化函数立即终止。

  > _“every kernel module just registers itself in order to serve future requests, and its initialization function terminates immediately.”_

- **所有内核模块都是事件驱动**的。

  > _“... not all applications are event-driven, each and every kernel module is.”_

- 清理函数必须**撤销初始化函数所做的所有操作**，否则残留内容会一直存在直到系统重启。

  > _“the exit function of a module must carefully undo everything the init function built up...”_

- 模块只能调用**内核导出的函数**，没有用户空间的库可链接。

  > _“... the only functions it can call are the ones exported by the kernel; there are no libraries to link to.”_

- 大部分相关头文件位于 `include/linux` 和 `include/asm`。

## 4. 内核执行上下文与并发

- 系统调用在**进程上下文**中执行，可访问进程地址空间；中断处理与任何进程无关，是异步的。

  > _“Kernel code executing a system call is working in the context of a process... Code that handles interrupts ... is asynchronous with respect to processes...”_

- 驱动通常同时包含系统调用部分和中断处理部分。

  > _“Usually a driver performs both ... some functions ... as part of system calls, and some are in charge of interrupt handling.”_

- 内核编程存在多种并发源：多进程、中断、SMP。

  > _“There are a few sources of concurrency ... multiple processes ... interrupt handlers ... run on symmetric multiprocessor (SMP) systems...”_

- **内核代码必须可重入**，能同时在多个上下文运行，数据结构要避免数据损坏。

  > _“Linux kernel code ... must be reentrant ... must be capable of running in more than one context at the same time.”_

- 错误的假设：只要代码段不睡眠（不阻塞），就没有并发问题。

  > _“A common mistake ... is to assume that concurrency is not a problem as long as a particular segment of code does not go to sleep (or ‘block’).”_

- 可通过全局项 `current` 引用当前进程（`<asm/current.h>`，返回 `struct task_struct *`）。

  > _“Kernel code can refer to the current process by accessing the global item current...”_

- **内核栈非常小**（可小至 4096 字节），不要声明大的自动变量，需要时动态分配。

  > _“... the kernel’s stack is very small; it can be as small as a single, 4096-byte page.”_

- 内核代码**不能进行浮点运算**。

## 5. 模块编译与加载

- 内核编译系统复杂，基本用法（模块 `module.o` 包含 `file1.o` 和 `file2.o` 文件）：  
  `obj-m := module.o`  
  `module-objs := file1.o file2.o`

- 典型编译命令：  
  `PWD := $(shell pwd)`  
  `make -C ~/kernel-2.6 M=$(PWD) modules`  
  先进入内核源码目录，再返回模块目录构建模块。

- `insmod` 将模块代码/数据载入内核，并链接未解析的符号。

- `modprobe` 会检查并加载**依赖的其他模块**。

  > _“It differs in that it will look at the module to be loaded to see whether it references any symbols that are not currently defined in the kernel.”_

- `lsmod` 通过读取 `/proc/modules` 工作。

- 可通过 `KERNEL_VERSION` 和 `LINUX_VERSION_CODE` 处理内核版本依赖。
  如 `#if LINUX_VERSION_CODE < KERNEL_VERSION(5, 0, 0)`

## 6. 符号导出与模块接口

- `insmod` 根据**公共内核符号表**解析未定义符号。

  > _“The table contains the addresses of global kernel items—functions and variables...”_

- `EXPORT_SYMBOL` 和 `EXPORT_SYMBOL_GPL` 导出符号（GPL 版本仅限 GPL 许可模块使用）。

- 几乎所有模块都应包含：  
  `#include <linux/module.h>`  
  `#include <linux/init.h>`

- `__init` 标记的初始化函数在加载后被丢弃以节省内存。
- `__exit` 标记的清理函数仅在模块卸载时存在，内建或禁止卸载时被丢弃。

- 内核错误码为负数（`<linux/errno.h>`）。

- **不要在内部初始化完成前注册任何设施**，因为注册后内核可能立即调用你的模块。
  > _“Do not register any facility until all of your internal initialization needed to support that facility has been completed.”_

## 7. 模块参数

- `module_param_array(name, type, num, perm)` 用于数组参数。
- 所有参数应提供**默认值**，`insmod` 仅在用户明确指定时更改。
- `perm=0` 表示没有 sysfs 条目，否则出现在 `/sys/module` 下。
- 通过 sysfs 修改参数值不会通知模块。

  ```c
  static unsigned int scull_major = SCULL_MAJOR;
  static unsigned int scull_minor = 0;
  module_param(scull_major, uint, 0444); // 一般 perm 配置为只读权限
  module_param(scull_minor, uint, 0444);
  ```

## 8. 设备编号

- 主编号标识驱动，次编号标识具体设备。

  > _“major number identifies the driver ... minor number ... determines exactly which device is being referred to.”_

- `dev_t` 为 32 位，12 位主编号，20 位次编号。

- 建议使用 `alloc_chrdev_region` 动态分配设备号，而非 `register_chrdev_region`。

  ```c
  if (scull_major) {
      dev = MKDEV(scull_major, scull_minor);
      result = register_chrdev_region(dev, scull_nr_devs, "scull");
  } else {
      result = alloc_chrdev_region(&dev, scull_minor, scull_nr_devs, "scull");
      scull_major = MAJOR(dev);
  }
  ```

## 9. `file_operations` 结构

- 字符驱动通过 `file_operations` 连接系统调用。
- `__user` 注解表示用户空间地址，不可直接解引用。
- `owner` 字段防止模块在使用中被卸载。
- `llseek` 修改文件读写位置。
- `poll` 后端支持 `poll`/`epoll`/`select`，返回是否可非阻塞读写（若为 NULL 则假设总是可读写）。
- `ioctl` 发送设备特定命令。
- `mmap` 将设备内存映射到进程地址空间。
- `flush` 在进程关闭文件描述符时调用，等待未完成操作。

## 10. `file` 与 `inode` 结构

- `struct file` 表示一个打开的文件（内核空间），每个 `open` 产生一个。
- `f_pos` 应通过 `read`/`write` 参数更新，除 `llseek` 外不要直接修改。
- 读写权限应检查 `f_mode` 而非 `f_flags`。
- `inode` 表示文件本身，多个 `file` 可指向同一个 `inode`。
- `i_rdev` 包含设备号；`i_cdev` 指向 `struct cdev`（内核内部表示字符设备）。

## 11. `cdev` 注册与 `open`/`release`

- `cdev_add` 返回后设备即“活跃”，内核可调用其操作，因此必须在此之前完全准备好。

  > _“You should not call cdev_add until your driver is completely ready to handle operations on the device.”_

  ```c
  cdev_init(&dev->cdev, &scull_ops);
  dev->cdev.owner = THIS_MODULE;

  err = cdev_add(&dev->cdev, devno, 1); // 之后 __init scull_init 函数执行结束
  ```

- `open` 典型任务：检查设备错误、首次打开时初始化、更新 `f_op`、分配并设置 `filp->private_data`。
- 通过 `container_of` 从 `cdev` 指针获取设备结构体。

  ```c
  struct scull_dev *dev = container_of(inode->i_cdev, struct scull_dev, cdev);
  filp->private_data = dev;
  ```

- **`release` 并不等价于每次 `close`**，只有当文件结构引用计数降为 0 时才调用。
  > _“Not every close system call causes the release method to be invoked. ... the close system call executes the release method only when the counter for the file structure drops to 0.”_

## 12. `read`/`write` 与数据传递

- 使用 `kmalloc` 和 `kfree` 管理内存（本例中为简单起见，可优化为整页分配）。
- `loff_t *f_ops` 指向用户访问的文件位置。
- 访问用户空间数据可能引起睡眠（如页面换入），因此相关函数必须可重入且能并发执行。
- 驱动可传输少于请求的字节数。
- 应更新 `*f_ops` 以反映新的文件位置。
- 若当前位置大于设备大小，`read` 返回 0 表示 EOF。

## 13. 调试技术

- 内核调试配置选项：`CONFIG_DEBUG_KERNEL`, `CONFIG_DEBUG_SLAB`, `CONFIG_DEBUG_SPINLOCK_SLEEP`, `CONFIG_DEBUG_INFO`, `CONFIG_DEBUG_DRIVER`。
- `printk` 消息级别 0~7，数字越小优先级越高。
- 消息通常记录到 `/var/log/kern.log`。
- `klogd` 会合并重复行。
- 可通过 `/proc/sys/kernel/printk` 修改控制台日志级别。
- `printk_ratelimit` 可限制重复消息打印频率。

  ```sh
  root@Ubuntu-18:~# cat /proc/sys/kernel/printk
  4       4       1       7
  │       │       │       │
  │       │       │       └── default_console_loglevel 系统启动时的默认 console_loglevel
  │       │       └────────── minimum_console_loglevel 允许设置的最小 console_loglevel
  │       └────────────────── default_message_loglevel 控制台默认日志级别（若 printk 没指定优先级，则按此级别）
  └────────────────────────── console_loglevel         当前控制台输出阈值（只读，< 4 则输出）
  root@Ubuntu-18:~#
  root@Ubuntu-18:~# echo 8 > /proc/sys/kernel/printk # 让所有级别 >=0 的消息都打印到控制台（常用于调试）
  root@Ubuntu-18:~# echo "4 4 1 7" > /proc/sys/kernel/printk # 或恢复成常见宽松模式
  ```

## 14. `/proc` 与 `sysfs`

- `/proc` 文件在读取时动态生成内容。**不建议在新代码中使用**，推荐使用 `sysfs`。
- 只读 `/proc` 文件需实现 `read_proc` 函数。
- 内核分配一页内存（`PAGE_SIZE`）供驱动程序写入数据。
- 大量数据建议使用 `seq_file` 接口（将遍历一系列项目返回给用户空间）。
- `ioctl` 在需要更快或二进制数据传递时仍是合适选择。

## 15. 跟踪与 Oops

- `strace` 可跟踪系统调用，常用选项：`-t`（时间）、`-T`（调用耗时）、`-e`（过滤）、`-o`（输出文件）。
- Oops 通常不会使整个系统崩溃，但往往需重启。
- 大部分 bug 表现为 **NULL 指针解引用**或其他无效指针。
- 指令指针（EIP）是 Oops 中最关键的信息。
- “bad EIP value” 通常表示内核栈损坏。

## 16. 并发控制与锁

- **竞争条件是对共享数据不受控制访问的结果**，可能导致内存泄漏等。
- 设计第一条：**尽可能避免共享资源**（如少用全局变量）。
- 资源共享硬规则：任何被多执行线程共享的资源，必须显式管理访问。
- 常用技术：**锁定（互斥）**。

- 信号量（semaphore）适合可能睡眠的上下文：

  - `down_interruptible` 可被用户中断，返回非零表示被中断（应返回 `-ERESTARTSYS`）。
  - 为每个设备单独使用信号量可提高并行性。

- 读写信号量（rwsem）：

  - 允许一个写者或多个读者。
  - **写者优先**，可能造成读者饥饿。

- 完成量（completion）：

  - 轻量级机制，用于一个线程通知另一线程任务完成。
  - 通常一次性使用，若用 `complete_all` 则重用前需重新初始化。

- 自旋锁（spinlock）：

  - 适用于不能睡眠的代码（如中断处理）。
  - 等待时忙循环（spin），不释放 CPU。
  - **持有自旋锁时必须原子操作，不能睡眠**。
  - **持有自旋锁时会禁用本地 CPU 的抢占**。
  - 为避免中断处理程序死锁，在持锁时应禁用本地中断（`spin_lock_irqsave`）。
  - 应尽量缩短持锁时间。

- 读写自旋锁类似 rwsem，但适用于原子上下文。

## 17. 死锁与锁顺序

- 多个锁必须以**相同顺序**获取，否则可能死锁。
- 锁设计应在开发初期完成，后期添加较难。
- 一般从粗粒度锁开始，除非明确存在争用问题，否则不要过早优化。

## 18. 无锁编程与原子操作

- 循环缓冲区适用于无锁生产者/消费者场景。
- `atomic_t` 类型（通常 < 24 位）提供原子整数操作。
- 原子位操作函数（`set_bit`, `clear_bit`, `test_bit` 等）可单独修改位，无需额外锁。
- **新代码中仍推荐使用自旋锁**，更清晰且已处理各种细节。

## 19. `ioctl` 方法

- 用于设备控制操作（锁门、弹介质、改波特率等）。
- 实际参数 `arg` 类型依命令而定（无、整数、指针）。
- 命令编号应全局唯一，参考 `ioctl-number.txt`。
- 宏 `_IO`, `_IOR`, `_IOW`, `_IOWR` 生成命令码。
- 数据传输方向从应用程序视角看：`_IOC_READ` 表示从设备读（驱动需写入用户空间）。
- 无效 ioctl 命令应返回 `-ENOTTY`（但实践中常返回 `-EINVAL`）。
- 部分标准 ioctl 命令会被内核预先解码，避免与驱动命令冲突。

## 20. 用户空间指针验证

- 使用 `access_ok` 初步验证地址（只检查区域合法性，不保证可访问）。
- 实际数据传输使用 `copy_to_user`/`copy_from_user` 或 `put_user`/`get_user`（适用于 1/2/4/8 字节）。
- `__put_user`/`__get_user` 变体不做完整检查，需事先调用 `access_ok`。

## 21. 进程睡眠

- 睡眠：进程被标记为特殊状态，移出运行队列，不再被调度，直到某事件唤醒。
- **在原子上下文中绝不能睡眠**（如持自旋锁、seqlock、RCU 锁或已禁用中断）。
