# kobject 详解：Linux 驱动模型的"内核对象基类"

> 配套阅读：`doc/uio-core-notes.md`（UIO 核心源码剖析）。本文以 Linux 源码 `drivers/uio/uio.c` 中的实际用法为落点，讲清 kobject 的引用计数、sysfs 目录、kobj_type、attribute 与 uevent。

---

## 目录

- [一、kobject 是什么](#一kobject-是什么)
- [二、数据结构](#二数据结构)
- [三、生命周期：init → add → put → release](#三生命周期init--add--put--release)
  - [3.1 kobject_init()](#31-kobject_init)
  - [3.2 kobject_add()](#32-kobject_add)
  - [3.3 kobject_get() / kobject_put()](#33-kobject_get--kobject_put)
  - [3.4 kobject_cleanup()](#34-kobject_cleanup)
  - [3.5 kobject_del() vs kobject_put()](#35-kobject_del-vs-kobject_put)
  - [3.6 kobject_create_and_add()](#36-kobject_create_and_add)
- [四、kobj_type + sysfs_ops + attribute](#四kobj_type--sysfs_ops--attribute)
- [五、UIO 代码里的三层用法](#五uio-代码里的三层用法)
- [六、uevent：kobject 如何通知用户空间](#六ueventkobject-如何通知用户空间)
- [七、最小可运行模板](#七最小可运行模板)
- [八、必须记住的 6 条规则](#八必须记住的-6-条规则)

---

## 一、kobject 是什么

一句话：**kobject 是 Linux 驱动模型里所有"内核对象"的公共基类**，它本身不描述任何硬件，只提供四件通用能力：

| 能力 | 字段 | 作用 |
|------|------|------|
| **引用计数** | `struct kref kref` | 决定对象何时真正被释放（谁最后放手，谁触发热释放） |
| **sysfs 目录** | `struct kernfs_node *sd` | 每个 kobject 对应 `/sys/` 下的一个目录 |
| **层级关系** | `parent` / `kset` | 目录的父子嵌套，构成 `/sys/devices/...` 那棵树 |
| **uevent 上报** | 配合 `kobject_uevent()` | 向 udev 广播 "add/remove/change"，让用户空间生成 `/dev` 节点 |
| **类型信息（多态）** | `struct kobj_type *ktype` | 相当于 C 里的"虚函数表 + 属性表"，同类对象共享一份 |

C 语言没有继承，内核用「**结构体内嵌 kobject + `container_of` 反查宿主**」来实现继承：`struct device`、`struct device_driver`、`struct bus_type`、`struct class`、`struct module`、`struct kset` **内部都嵌了一个 kobject**。所以 `device` 能自动拥有 sysfs 目录、引用计数和 uevent —— 不是它有特殊代码，而是它肚子里那个 kobject 提供的。

`uio.c` 就是典型例子：`&idev->dev.kobj` 就是 `struct device` 里那个 kobject，`maps/`、`map0/` 全是挂在它下面的 kobject 子目录。

---

## 二、数据结构

```c
/* include/linux/kobject.h (v5.4) */
struct kobject {
	const char		*name;          /* sysfs 目录名，kobject_set_name() 可动态分配 */
	struct list_head	entry;          /* 挂到 kset 链表上 */
	struct kobject		*parent;        /* 父目录，NULL 表示根 */
	struct kset		*kset;          /* 所属集合，可为 NULL */
	struct kobj_type	*ktype;         /* 类型：release + sysfs_ops + 默认属性 */
	struct kernfs_node	*sd;            /* sysfs 目录项，add 成功后才非 NULL */
	struct kref		kref;           /* 引用计数 */

	unsigned int state_initialized:1;   /* 已 kobject_init */
	unsigned int state_in_sysfs:1;      /* 已 kobject_add */
	unsigned int state_add_uevent_sent:1;
	unsigned int state_remove_uevent_sent:1;
	unsigned int uevent_suppress:1;
};
```

关联的几个核心结构：

```c
struct kref {
	refcount_t refcount;                /* 本质是一个原子整型 */
};

struct kobj_type {
	void (*release)(struct kobject *kobj);          /* 必须提供：引用归零时释放宿主内存 */
	const struct sysfs_ops *sysfs_ops;              /* show/store 分发 */
	struct attribute **default_attrs;               /* 默认属性数组（UIO 用的就是这个） */
	const struct attribute_group **default_groups;  /* 新版推荐，按组挂属性 */
	const struct kobj_ns_type_operations *(*child_ns_type)(struct kobject *kobj);
	const void *(*namespace)(struct kobject *kobj);
};

struct sysfs_ops {
	ssize_t	(*show)(struct kobject *, struct attribute *, char *);
	ssize_t	(*store)(struct kobject *, struct attribute *, const char *, size_t);
};

struct attribute {
	const char	*name;      /* 文件名，如 "addr" */
	umode_t		mode;       /* 权限，如 0444 */
};

struct kset {
	struct list_head	list;
	spinlock_t		list_lock;
	struct kobject		kobj;       /* kset 自己也是一个 kobject！ */
	const struct kset_uevent_ops *uevent_ops;
};
```

> 注意 `kset` 内部又嵌了一个 `kobject` —— 说明这套模型是自相似的：**集合也是对象，可以成为父目录**。

---

## 三、生命周期：init → add → put → release

```mermaid
flowchart TD
    A["kzalloc 宿主结构体<br/>含内嵌 kobject"] --> B["kobject_init(kobj, ktype)"]
    B --> C["kref 初始化为 1<br/>state_initialized = 1"]
    C --> D["kobject_add(kobj, parent, name)"]
    D --> E["kernfs 创建 sysfs 目录<br/>sd 非 NULL, state_in_sysfs = 1<br/>parent 引用 +1"]
    E --> F["业务运行，可多次 kobject_get()<br/>refcount++"]
    F --> G["kobject_put() → refcount--"]
    G --> H{"refcount == 0 ?"}
    H -- 否 --> F
    H -- 是 --> I["kobject_cleanup()"]
    I --> J["若仍在 sysfs：自动 kobject_del()<br/>摘目录、父引用 -1"]
    J --> K["调用 ktype->release(kobj)<br/>里面 container_of + kfree 宿主"]
    K --> L["kfree_const(name)"]

    classDef a fill:#0d47a1,color:#ffffff,stroke:#ffffff
    classDef b fill:#1b5e20,color:#ffffff,stroke:#ffffff
    classDef c fill:#b71c1c,color:#ffffff,stroke:#ffffff
    class A,B,C,D a
    class E,F,G b
    class H,I,J,K,L c
```

### 3.1 kobject_init()

只登记类型、把计数置 1：

```c
void kobject_init(struct kobject *kobj, struct kobj_type *ktype)
{
	if (!kobj || !ktype)
		return;                 /* 实际会打印错误 */

	if (kobj->state_initialized) {
		pr_err("kobject: tried to init an initialized object, something is seriously wrong.\n");
		dump_stack();
	}

	kobject_init_internal(kobj);   /* kref_init(&kobj->kref) 即 refcount = 1 */
	kobj->ktype = ktype;
}

static void kobject_init_internal(struct kobject *kobj)
{
	kref_init(&kobj->kref);
	INIT_LIST_HEAD(&kobj->entry);
	kobj->state_in_sysfs = 0;
	kobj->state_add_uevent_sent = 0;
	kobj->state_remove_uevent_sent = 0;
	kobj->state_initialized = 1;
}
```

**关键点：`kobject_init` 之后引用计数就是 1，而且此时还没有任何 sysfs 目录。** 这个 "1" 代表「创建者持有」，所以 init 之后**要么 `kobject_add`，要么 `kobject_put`** 来收尾。

### 3.2 kobject_add()

挂父节点、建 sysfs 目录：

```c
int kobject_add(struct kobject *kobj, struct kobject *parent, const char *fmt, ...)
{
	if (!kobj->state_initialized) {
		pr_err("kobject: tried to add an uninitialized object\n");
		dump_stack();
		return -EINVAL;
	}
	/* → kobject_add_varg → kobject_set_name_vargs + kobject_add_internal */
}
```

`kobject_add_internal()` 干三件事：

```c
static int kobject_add_internal(struct kobject *kobj)
{
	struct kobject *parent = kobject_get(kobj->parent);   /* ① 父节点引用 +1 */

	if (kobj->kset) { ... }                               /* ② 归属集合 */

	error = create_dir(kobj);                             /* ③ 建 sysfs 目录 */
	if (error) {
		kobject_put(parent);
		kobj->parent = NULL;
	} else
		kobj->state_in_sysfs = 1;

	return error;
}
```

`create_dir()` 最终调用 `sysfs_create_dir_ns(kobj, kobject_name(kobj), ...)`，把 kobject 的 `name` 变成目录名，并把返回值存进 `kobj->sd`。

> **`kobject_add` 只增加"父节点"的引用，不增加自己的引用。** 所以 add 之后调用者手里的那个 "1" 还在。

### 3.3 kobject_get() / kobject_put()

计数器：

```c
struct kobject *kobject_get(struct kobject *kobj)
{
	if (kobj && !kobj->state_initialized)
		WARN(1, "kobject: is not initialized, yet kobject_get() is called.\n");
	kref_get(&kobj->kref);
	return kobj;
}

void kobject_put(struct kobject *kobj)
{
	if (kobj) {                         /* ← 对 NULL 安全，UIO 的错误回滚依赖这点 */
		if (!kobj->state_initialized)
			WARN(1, "kobject: is not initialized, yet kobject_put() is called.\n");
		kref_put(&kobj->kref, kobject_release);
	}
}
```

`kref_put()` 在计数减到 **0** 时才调用 `kobject_release → kobject_cleanup`；否则只返回。

### 3.4 kobject_cleanup()

真正释放宿主内存：

```c
static void kobject_cleanup(struct kobject *kobj)
{
	struct kobj_type *t = get_ktype(kobj);
	const char *name = kobj->name;

	/* 如果调用者忘了 kobject_del，这里兜底摘除 sysfs 目录 */
	if (kobj->state_in_sysfs) {
		kobject_del(kobj);
	}

	if (t && t->release) {
		t->release(kobj);          /* ← 你写的 release，在里面 kfree 宿主结构体 */
	}

	if (name)
		kfree_const(name);         /* kobject_set_name 分配的名字 */
}
```

**这就是为什么 `kobj_type->release` 必须提供**：`kobject` 自己只有几十字节，它不知道自己属于哪个上百字节的宿主结构体，只能靠你写的 `release` 用 `container_of` 反推出宿主再 `kfree`。没提供 release 时内核只打印警告，然后**内存泄漏**。

### 3.5 kobject_del() vs kobject_put()

| | 作用 | 是否影响自身计数 |
|---|------|------------------|
| `kobject_del()` | 删 sysfs 目录、`kobject_put(parent)`，让对象"消失"但内存还在 | ❌ 不减自身引用 |
| `kobject_put()` | 自身引用 -1，可能触发 `release` | ✅ |

所以标准"两步走"是：`kobject_del(kobj); kobject_put(kobj);`。不过 `kobject_cleanup` 会兜底，只 `put` 也能工作（会打印一条 debug 信息）。

### 3.6 kobject_create_and_add()

最省事的组合：

```c
struct kobject *kobject_create_and_add(const char *name, struct kobject *parent)
{
	struct kobject *kobj = kobject_create();   /* kzalloc + kobject_init(&dynamic_kobj_ktype) */
	int retval;

	retval = kobject_add(kobj, parent, "%s", name);
	if (retval) {
		kobject_put(kobj);                     /* 失败自己收拾干净 */
		kobj = NULL;
	}
	return kobj;
}
```

`kobject_create()` 用的是内核内置的 `dynamic_kobj_ktype`，它的 release 就是 `kfree(kobj)`：

```c
static void dynamic_kobj_release(struct kobject *kobj)
{
	kfree(kobj);
}
```

**UIO 里的 `idev->map_dir` 和 `idev->portio_dir` 就是用这个函数创建的**——它们是"纯目录"（没有属性文件），所以用动态类型即可，调用者只需 `kobject_put` 就自动释放。

---

## 四、kobj_type + sysfs_ops + attribute

`kobject_add` 只创建**目录**。目录下的**文件**来自 `kobj_type->default_attrs`：

```c
/* lib/kobject.c：kobject_add 之后创建默认属性 */
static int populate_dir(struct kobject *kobj)
{
	struct kobj_type *t = get_ktype(kobj);
	struct attribute *attr;

	for (attr = t->default_attrs; *attr; attr++) {   /* 以 NULL 结尾的数组 */
		error = sysfs_create_file(kobj, *attr);
	}
}
```

所以 `attribute` 是**文件的描述**（名字 + 权限），而 `sysfs_ops->show/store` 是**所有文件共用的分发入口**——这就是 `uio.c` 里必须写 `container_of(attr, ...)` 的原因：`show` 只收到「kobject + attribute」，具体是哪个文件得靠自己查。

### 读一个 sysfs 文件的完整调用链

以 `cat /sys/class/uio/uio0/maps/map0/addr` 为例：

```
VFS read()
  └─ kernfs_fop_read() → sysfs_kf_seq_show()
       └─ const struct sysfs_ops *ops = sysfs_file_ops(of->kn);   // = map_sysfs_ops
          kobj = of->kn->parent->priv;                            // = &map->kobj
          ops->show(kobj, of->kn->priv /* = &addr_attribute.attr */, buf);
             └─ map_type_show()                                    // uio.c 里自己写的
                  ├─ to_map(kobj)             → container_of → struct uio_map
                  ├─ container_of(attr, struct map_sysfs_entry, attr) → 找到函数指针
                  └─ entry->show(mem, buf)    → map_addr_show()
                       └─ sprintf(buf, "%pa\n", &mem->addr)
```

一次 `cat` 走过：**VFS → kernfs → sysfs_ops（内核通用）→ uio.c 的分发函数 → 具体 show 函数**。这就是 `map_type_show` 里那两个 `container_of` 的来历。

---

## 五、UIO 代码里的三层用法

`uio.c` 里出现了三种形态，正好覆盖 kobject 的三种典型用法。

### 5.1 形态 1：`struct device` 内嵌的 kobject（现成的，不用自己管）

```c
idev->dev.class = &uio_class;          /* → /sys/class/uio/uioN/ */
dev_set_name(&idev->dev, "uio%d", idev->minor);
device_add(&idev->dev);                /* 内部就是 kobject_add(&dev->kobj, ...) */
```

设备级文件 `name/version/event` 不是挂在 kobject 上，而是 class 的 `dev_groups`（`ATTRIBUTE_GROUPS(uio)`）在 `device_add` 时生成的 —— 比"自定义 kobject 属性"更高一层的标准玩法。

### 5.2 形态 2：纯目录 kobject（`dynamic_kobj_ktype`）

```c
idev->map_dir = kobject_create_and_add("maps", &idev->dev.kobj);
idev->portio_dir = kobject_create_and_add("portio", &idev->dev.kobj);
```

- 目录名 `maps`、父节点 `&idev->dev.kobj`；
- 返回时引用为 1，删除时 `kobject_put(idev->map_dir)`，`dynamic_kobj_release()` 自动 `kfree`；
- 这就是为什么 `uio_dev_del_attributes()` 里只写一句 `kobject_put(idev->map_dir)` 就够了。

### 5.3 形态 3：自定义 kobj_type（一个目录 + 4 个属性文件）

```c
struct uio_map {
	struct kobject kobj;
	struct uio_mem *mem;          /* 指回业务数据 */
};

static void map_release(struct kobject *kobj)
{
	struct uio_map *map = to_map(kobj);
	kfree(map);                   /* 释放的是"宿主"，不是 kobject 本身 */
}

static struct kobj_type map_attr_type = {
	.release	= map_release,
	.sysfs_ops	= &map_sysfs_ops,
	.default_attrs	= attrs,          /* name/addr/size/offset */
};
```

创建与销毁：

```c
map = kzalloc(sizeof(*map), GFP_KERNEL);        /* 引用 1 在 kobject_init 里产生 */
kobject_init(&map->kobj, &map_attr_type);
map->mem = mem;
mem->map = map;                                 /* 反向指针，删除时用 */
kobject_add(&map->kobj, idev->map_dir, "map%d", mi);   /* /sys/.../maps/map0 */
kobject_uevent(&map->kobj, KOBJ_ADD);           /* 通知 udev：ACTION=add */
...
kobject_put(&map->kobj);                        /* 归零 → map_release() → kfree(map) */
```

`portio` 是这份模板的完整复制（`portio_attr_type` / `portio_release` / `portio_sysfs_ops`）。

---

## 六、uevent：kobject 如何通知用户空间

```c
int kobject_uevent(struct kobject *kobj, enum kobject_action action);
```

`kobject_uevent_env()` 会：

1. 拼环境变量：`ACTION=add`、`DEVPATH=/devices/.../maps/map0`、`SUBSYSTEM=uio`、`SEQNUM=...`；
2. 依次调用 `kset->uevent_ops->uevent()`（各子系统可追加/过滤，返回 0 表示不发送）；
3. 通过 **netlink 广播** 给 udev / systemd-udevd。

`enum kobject_action`：`KOBJ_ADD`、`KOBJ_REMOVE`、`KOBJ_CHANGE`、`KOBJ_MOVE`、`KOBJ_ONLINE`、`KOBJ_OFFLINE`。

UIO 里只显式发了 `KOBJ_ADD`（map/portio 出现时），设备的 add/remove 由 `device_add/device_del` 自动发。**`/dev/uioN` 这个设备节点就是 udev 收到 device 的 `KOBJ_ADD` 后按规则创建的**（devtmpfs 场景下由内核直接建）。

---

## 七、最小可运行模板

照着 UIO 的写法，实现「一个目录 + 一个属性文件」：

```c
struct my_obj {
	struct kobject kobj;
	int value;
};
#define to_my_obj(k) container_of(k, struct my_obj, kobj)

static ssize_t value_show(struct kobject *kobj, struct attribute *attr, char *buf)
{
	struct my_obj *o = to_my_obj(kobj);
	return sprintf(buf, "%d\n", o->value);
}

/* attribute 嵌在自定义 entry 里，才能反查到函数指针 */
struct my_attr {
	struct attribute attr;
	ssize_t (*show)(struct kobject *kobj, char *buf);
};

static struct my_attr value_attr = {
	.attr = { .name = "value", .mode = 0444 },
	.show = value_show,
};

static struct attribute *my_attrs[] = {
	&value_attr.attr,
	NULL,
};

static ssize_t my_sysfs_show(struct kobject *kobj, struct attribute *attr, char *buf)
{
	struct my_attr *a = container_of(attr, struct my_attr, attr);
	return a->show(kobj, buf);
}

static const struct sysfs_ops my_sysfs_ops = {
	.show = my_sysfs_show,
};

static void my_release(struct kobject *kobj)
{
	kfree(to_my_obj(kobj));
}

static struct kobj_type my_ktype = {
	.release	= my_release,
	.sysfs_ops	= &my_sysfs_ops,
	.default_attrs	= my_attrs,
};

/* 使用 */
struct my_obj *o;

o = kzalloc(sizeof(*o), GFP_KERNEL);
kobject_init(&o->kobj, &my_ktype);
kobject_add(&o->kobj, parent_kobj, "myobj0");
kobject_uevent(&o->kobj, KOBJ_ADD);

/* 用完 */
kobject_put(&o->kobj);      /* 自动 kobject_del + my_release + kfree */
```

---

## 八、必须记住的 6 条规则

| # | 规则 | 后果 |
|---|------|------|
| 1 | `kobject_init` 后引用已是 1，**必须** `kobject_add` 或 `kobject_put` 收尾 | 泄漏 |
| 2 | `kobject_add` 成功后**禁止直接 `kfree`**，只能 `kobject_put` | UAF / double free |
| 3 | `kobj_type->release` **必须实现**，且必须释放宿主结构体 | 内存泄漏（内核只警告） |
| 4 | `kobject_put` 只能与"自己持有的"引用配对，不能多减 | 提前释放 |
| 5 | `kobject_del` 只摘目录不动内存；`kobject_put` 才可能释放 | 语义混淆 |
| 6 | 名字用 `kobject_set_name()` 设置时不要自己 kfree，由 cleanup 的 `kfree_const` 负责 | double free |

**与 device 的关系别搞混**：`kobject` 是最底层基础设施（sysfs 目录 + 引用计数 + uevent）；`device` 是"带驱动、带 class、带电源管理"的高级抽象，它的 `kobj` 成员才是 kobject。所以 UIO 里凡是操作 `&idev->dev.kobj` 的地方，本质就是在拿"这个 device 的 sysfs 目录"当父节点。

---

> 引申：`struct device` 的 `kobj` 之上还有 `bus_type` / `class` / `driver` 三层抽象，`device_add()` 会依次创建 `/sys/devices/...`（真实层级）和 `/sys/class/uio/uioN`（class 软链接），并发出 uevent。可对照 `drivers/base/core.c` 的 `device_add()` 阅读。
