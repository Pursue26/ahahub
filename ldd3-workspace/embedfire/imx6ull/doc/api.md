## 常用接口

```c
#define container_of(ptr, type, member)
unsigned int ioread32(void __iomem *addr);
void iowrite32(u32 b, void __iomem *addr);
u32 readl(const volatile void __iomem *addr);
void writel(u32 b, volatile void __iomem *addr);
void __iomem *ioremap(phys_addr_t offset, size_t size);
void iounmap(void __iomem *addr)
```

## 字符设备常用接口

```c
struct file_operations {
    struct module *owner;
    loff_t (*llseek) (struct file *, loff_t, int);
    ssize_t (*read) (struct file *, char __user *, size_t, loff_t *);
    ssize_t (*write) (struct file *, const char __user *, size_t, loff_t *);
    __poll_t (*poll) (struct file *, struct poll_table_struct *);
    long (*unlocked_ioctl) (struct file *, unsigned int, unsigned long);
    int (*open) (struct inode *, struct file *);
    int (*release) (struct inode *, struct file *);
    int (*fsync) (struct file *, loff_t, loff_t, int datasync);
    int (*fasync) (int, struct file *, int);
    // ....
};


int alloc_chrdev_region(dev_t *dev, unsigned baseminor, unsigned count, const char *name);
int register_chrdev_region(dev_t from, unsigned count, const char *name);
#define class_create(owner, name) /* 如 struct class *myled_class = class_create(THIS_MODULE, "myled"); */
void cdev_init(struct cdev *cdev, const struct file_operations *fops);
int cdev_add(struct cdev *p, dev_t dev, unsigned count);
/* create a device and registers it with sysfs */
struct device *device_create(struct class *class, struct device *parent, dev_t devt, void *drvdata, const char *fmt, ...);


void cdev_del(struct cdev *p);
void device_destroy(struct class *class, dev_t devt);
void class_destroy(struct class *cls);
void unregister_chrdev_region(dev_t from, unsigned count);
```

## 设备模型常用接口

### 总线接口

```c
struct bus_type {
    const char                    *name;
    const char                    *dev_name;
    struct device                 *dev_root;
    const struct attribute_group **bus_groups;
    const struct attribute_group **dev_groups;
    const struct attribute_group **drv_groups;

    int (*match)(struct device *dev, struct device_driver *drv);
    int (*uevent)(struct device *dev, struct kobj_uevent_env *env);
    int (*probe)(struct device *dev);
    int (*remove)(struct device *dev);
    // ...
};

struct bus_attribute {
    struct attribute attr;
    ssize_t (*show)(struct bus_type *bus, char *buf);
    ssize_t (*store)(struct bus_type *bus, const char *buf, size_t count);
};


int bus_register(struct bus_type *bus); /* register a driver-core subsystem */
int bus_create_file(struct bus_type *bus, struct bus_attribute *attr);


void bus_remove_file(struct bus_type *bus, struct bus_attribute *attr);
void bus_unregister(struct bus_type *bus);
```

### 设备接口

```c
struct device {
    struct device *parent;

    struct device_private *p;

    struct kobject            kobj;
    const char               *init_name; /* initial name of the device */
    const struct device_type *type;

    // ...

    struct bus_type      *bus; /* type of bus device is on */
    struct device_driver *driver; /* which driver has allocated this device */
    void                 *platform_data; /* Platform specific data, device core doesn't touch it */
    void                 *driver_data; /* Driver data, set and get with dev_set/get_drvdata */

    // ...

    struct device_node *of_node; /* associated device tree node */
    u32                 id; /* device instance */
    struct class *class;
    void (*release)(struct device *dev);

    // ...
};

#define DEVICE_ATTR(_name, _mode, _show, _store) \
    struct device_attribute dev_attr_##_name = __ATTR(_name, _mode, _show, _store)
#define DEVICE_ATTR_RW(_name) \
    struct device_attribute dev_attr_##_name = __ATTR_RW(_name)
#define DEVICE_ATTR_RO(_name) \
    struct device_attribute dev_attr_##_name = __ATTR_RO(_name)
#define DEVICE_ATTR_WO(_name) \
    struct device_attribute dev_attr_##_name = __ATTR_WO(_name)


int device_register(struct device *dev);
int device_create_file(struct device *dev, const struct device_attribute *attr);


void device_remove_file(struct device *dev, const struct device_attribute *attr);
void device_unregister(struct device *dev);
```

### 设备驱动接口

```c
struct device_driver {
    const char      *name;
    struct bus_type *bus;

    struct module *owner;

    const struct of_device_id   *of_match_table;
    const struct acpi_device_id *acpi_match_table;

    int (*probe)(struct device *dev);
    int (*remove)(struct device *dev);
    const struct attribute_group **groups;

    struct driver_private *p;

    // ...
};

struct driver_attribute {
    struct attribute attr;
    ssize_t (*show)(struct device_driver *driver, char *buf);
    ssize_t (*store)(struct device_driver *driver, const char *buf, size_t count);
};

#define DRIVER_ATTR_RW(_name) \
    struct driver_attribute driver_attr_##_name = __ATTR_RW(_name)
#define DRIVER_ATTR_RO(_name) \
    struct driver_attribute driver_attr_##_name = __ATTR_RO(_name)
#define DRIVER_ATTR_WO(_name) \
    struct driver_attribute driver_attr_##_name = __ATTR_WO(_name)


int driver_register(struct device_driver *drv);
int driver_create_file(struct device_driver *drv, const struct driver_attribute *attr);


void driver_remove_file(struct device_driver *drv, const struct driver_attribute *attr);
void driver_unregister(struct device_driver *drv);
```

## 平台设备驱动常用接口

### 平台设备

```c
struct platform_device {
    const char      *name;
    int              id;
    struct device    dev;
    u32              num_resources;
    struct resource *resource;

    const struct platform_device_id *id_entry;

    // ...
};

struct resource {
    resource_size_t  start;
    resource_size_t  end;
    const char      *name;
    unsigned long    flags;
    unsigned long    desc;
    struct resource *parent, *sibling, *child;
};

#define DEFINE_RES_MEM(_start, _size) \
    DEFINE_RES_MEM_NAMED((_start), (_size), NULL)
#define ARRAY_SIZE(arr) \
    (sizeof(arr) / sizeof((arr)[0]) + __must_be_array(arr))


int platform_device_register(struct platform_device *pdev);


void platform_device_unregister(struct platform_device *pdev);
```

### 平台设备驱动

```c
struct platform_driver {
    int (*probe)(struct platform_device *);
    int (*remove)(struct platform_device *);

    // ...

    struct device_driver             driver;
    const struct platform_device_id *id_table;
};

struct platform_device_id {
    char           name[PLATFORM_NAME_SIZE];
    kernel_ulong_t driver_data;
};

MODULE_DEVICE_TABLE(platform, xxx_ids); /* 让驱动程序公开其平台设备ID表，供内核匹配使用 */

/* 在 prob 回调中常用的接口 */
void *devm_kzalloc(struct device *dev, size_t size, gfp_t gfp);
inline void *dev_get_platdata(const struct device *dev); /* return dev->platform_data */
struct resource *platform_get_resource(struct platform_device *dev, unsigned int type, unsigned int num); /* IORESOURCE_MEM */
void __iomem *devm_ioremap(struct device *dev, resource_size_t offset, resource_size_t size);
inline void platform_set_drvdata(struct platform_device *pdev, void *data); /* dev_set_drvdata(&pdev->dev, data); */
inline void *platform_get_drvdata(const struct platform_device *pdev); /* dev_get_drvdata(&pdev->dev); */

#define platform_driver_register(drv) \
    __platform_driver_register(drv, THIS_MODULE)
int __platform_driver_register(struct platform_driver *, struct module *);


void platform_driver_unregister(struct platform_driver *drv);
```

## 设备树常用接口

```c
struct device_node {
    const char *name;
    const char *type;
    const char *full_name;

    struct property    *properties;
    struct device_node *parent;
    struct device_node *child;
    struct device_node *sibling;
    void               *data;

    // ...
};

struct property {
    char            *name;
    int              length;
    void            *value;
    struct property *next;

    // ...
};

struct of_device_id { /* used for matching a device */
    char        name[32];
    char        type[32];
    char        compatible[128];
    const void *data;
};


struct device_node *of_find_node_by_path(const char *path);
struct device_node *of_find_node_by_name(struct device_node *from, const char *name);
struct device_node *of_get_next_child(const struct device_node *node, struct device_node *prev);
#define for_each_child_of_node(parent, child)
struct property *of_find_property(const struct device_node *np, const char *name, int *lenp);
int of_property_read_u32_array(const struct device_node *np, const char *propname, u32 *out_values, size_t sz);
int of_property_read_u32(const struct device_node *np, const char *propname, u32 *out_value);
void __iomem *of_iomap(struct device_node *np, int index); /* Maps the memory mapped IO, 与它配对的是 iounmap */
void __iomem *devm_of_iomap(struct device *dev, struct device_node *node, int index, resource_size_t *size);
```
