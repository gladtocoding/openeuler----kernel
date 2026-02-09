// SPDX-License-Identifier: GPL-2.0
#include <linux/hashtable.h>
#include <linux/msi.h>
#include <linux/pci.h>
#include <linux/platform_device.h>

#include <asm/rmi_cmds.h>
#include <asm/kvm_emulate.h>
#include <asm/kvm_rme_da.h>

#include <linux/io-64-nonatomic-lo-hi.h>
#include <linux/io-64-nonatomic-hi-lo.h>

#define PCI_DEVICE_ID_HUAWEI_ZIP_PF 0xa250
#define PCI_DEVICE_ID_HUAWEI_SEC_PF 0xa255
#define PCI_DEVICE_ID_HUAWEI_HPRE_PF 0xa258
#define msix_table_size(flags) ((flags & PCI_MSIX_FLAGS_QSIZE) + 1)

struct dev_mode_hash_entry {
	u16 device_bdf; /* device bdf of the device */
	bool realm_mode; /* 1: device is in realm mode, 0: device is in ns mode */
	struct hlist_node node; /* hash table */
};

struct guest_dev_info {
	DECLARE_HASHTABLE(dev_mode_htable, MAX_REALM_DEV_NUM_ORDER);
	spinlock_t hash_lock; /* spinlock to protect writing into hash table */
};

static struct host_dev_info g_host_dev_info;
static struct guest_dev_info g_guest_dev_info;

struct realm_pcipc_ns_entry {
	struct device *dev;
	struct hlist_node node;
};

static DEFINE_HASHTABLE(g_pcipc_ns_htable, MAX_REALM_DEV_NUM_ORDER);
static DEFINE_SPINLOCK(g_realm_hash_lock);

/**
 * rme_mmio_va_to_pa - To convert the virtual address of the mmio space
 * to a physical address, it is necessary to implement this interface
 * because the kernel insterface __pa has an error when converting the
 * physical address of the virtual address of the mmio space
 * @addr:	MMIO virtual address
 */
static u64 rme_mmio_va_to_pa(const volatile void *addr)
{
	uint64_t pa, par_el1;

	asm volatile("AT S1E1W, %0\n" ::"r"((uint64_t)(addr)));
	isb();
	asm volatile("mrs %0, par_el1\n" : "=r"(par_el1));

	pa = ((uint64_t)(addr) & (PAGE_SIZE - 1)) |
	     (par_el1 & ULL(0x000ffffffffff000));

	if (par_el1 & UL(1 << 0))
		return (uint64_t)(addr);
	else
		return pa;
}

static u64 rme_mmio_read64(unsigned long addr, struct pci_dev *pdev)
{
	return rmi_mmio_read(addr, 8, pci_dev_id(pdev));
}

#define MMIO_REG_32_BIT 32
static u32 rme_mmio_read32(unsigned long addr, struct pci_dev *pdev)
{
	return (u32)rmi_mmio_read(addr, 4, pci_dev_id(pdev));
}

static u16 rme_mmio_read16(unsigned long addr, struct pci_dev *pdev)
{
	return (u16)rmi_mmio_read(addr, 2, pci_dev_id(pdev));
}

static u8 rme_mmio_read8(unsigned long addr, struct pci_dev *pdev)
{
	return (u8)rmi_mmio_read(addr, 1, pci_dev_id(pdev));
}

static void rme_mmio_write32(unsigned long addr, unsigned long value,
			     struct pci_dev *pdev)
{
	int ret;

	ret = rmi_mmio_write(addr, value, 4, pci_dev_id(pdev));
	if (ret)
		pr_err("rmi_mmio_reg_write error, ret = %d\n", ret);
}

static void rme_mmio_write64(unsigned long addr, unsigned long value,
			     struct pci_dev *pdev)
{
	int ret;

	ret = rmi_mmio_write(addr, value, 8, pci_dev_id(pdev));
	if (ret)
		pr_err("rmi_mmio_reg_write error, ret = %d\n", ret);
}

static int realm_pcipc_ns_add_dev(struct device *dev)
{
	struct realm_pcipc_ns_entry *entry;

	if (!dev)
		return -EINVAL;

	if (is_realm_pcipc_ns(dev))
		return 0;

	spin_lock(&g_realm_hash_lock);
	entry = kzalloc(sizeof(*entry), GFP_ATOMIC);
	if (!entry) {
		spin_unlock(&g_realm_hash_lock);
		return -ENOMEM;
	}
	entry->dev = dev;
	hash_add(g_pcipc_ns_htable, &entry->node, (unsigned long)dev);
	spin_unlock(&g_realm_hash_lock);

	return 0;
}

static void realm_pcipc_ns_remove_dev(struct device *dev)
{
	struct hlist_node *next;
	struct realm_pcipc_ns_entry *entry;

	if (!dev)
		return;

	spin_lock(&g_realm_hash_lock);
	hash_for_each_possible_safe(g_pcipc_ns_htable, entry, next, node,
				    (unsigned long)dev) {
		if (entry->dev == dev) {
			hash_del(&entry->node);
			kfree(entry);
			break;
		}
	}
	spin_unlock(&g_realm_hash_lock);
}

void realm_pcipc_ns_remove(const struct pci_device_id *id_table)
{
	const struct pci_device_id *ent;
	struct pci_dev *pdev = NULL;

	for_each_pci_dev(pdev) {
		ent = pci_match_id(id_table, pdev);
		if (!ent)
			continue;
		realm_pcipc_ns_remove_dev(&pdev->dev);
	}
}
EXPORT_SYMBOL_GPL(realm_pcipc_ns_remove);

/*
 * realm_pcipc_ns_add should be called before pci_register_driver
 */
int realm_pcipc_ns_add(const struct pci_device_id *id_table)
{
	const struct pci_device_id *ent;
	struct pci_dev *pdev = NULL;
	int ret = 0;

	for_each_pci_dev(pdev) {
		ent = pci_match_id(id_table, pdev);
		if (!ent)
			continue;

		ret = realm_pcipc_ns_add_dev(&pdev->dev);
		if (ret)
			break;
	}

	if (ret)
		realm_pcipc_ns_remove(id_table);

	return ret;
}
EXPORT_SYMBOL_GPL(realm_pcipc_ns_add);

bool is_realm_pcipc_ns(struct device *dev)
{
	struct realm_pcipc_ns_entry *entry;

	if (!dev)
		return false;

	spin_lock(&g_realm_hash_lock);
	hash_for_each_possible(g_pcipc_ns_htable, entry, node,
			       (unsigned long)dev) {
		if (entry->dev == dev) {
			spin_unlock(&g_realm_hash_lock);
			return true;
		}
	}
	spin_unlock(&g_realm_hash_lock);

	return false;
}

/**
 * get_child_devices_rec - Traverse pcie topology to find child devices
 * If dev is a bridge, get it's children
 * If dev is a regular device, get itself
 * @dev: Device for which to get child devices
 * @devs: All child devices under input dev
 * @max_devs: Max num of devs
 * @ndev: Num of child devices
 */
static void get_child_devices_rec(struct pci_dev *dev, uint16_t *devs,
				  int max_devs, int *ndev)
{
	struct pci_bus *bus = dev->subordinate;

	if (bus) { /* dev is a bridge */
		struct pci_dev *child;

		list_for_each_entry(child, &bus->devices, bus_list) {
			get_child_devices_rec(child, devs, max_devs, ndev);
		}
	} else { /* dev is a regular device */
		uint16_t bdf = pci_dev_id(dev);
		int i;
		/* check if bdf is already in devs */
		for (i = 0; i < *ndev; i++) {
			if (devs[i] == bdf)
				return;
		}
		/* check overflow */
		if (*ndev >= max_devs) {
			pr_warn("devices num over max devs\n");
			return;
		}
		devs[*ndev] = bdf;
		*ndev = *ndev + 1;
	}
}

/**
 * realm_get_all_dev_info - Retrieve all devices under the root port
 * @rp_dev: root port device
 * @params: Delegate device parameters
 *
 * Returns:
 * %0 if get all devices under the root port successful
 * %-EINVAL if the total number of devices under the root port exceeds the maximum
 */
static int realm_get_all_dev_info(struct pci_dev *pdev,
				  struct rmi_dev_delegate_params *params)
{
	int ret = 0;
	int ndev = 0;
	uint16_t root_bd = 0;
	struct pci_dev *rp_dev;

	rp_dev = pcie_find_root_port(pdev);
	if (rp_dev == NULL) {
		ret = -EINVAL;
		pr_err("realm_get_all_dev_info find root port failed\n");
		return ret;
	}

	root_bd = pci_dev_id(rp_dev);
	params->root_bd = root_bd;
	if (pdev->is_virtfn) {
		params->devs[ndev] = pci_dev_id(pdev);
		ndev++;
	}

	params->devs[ndev] = root_bd;
	ndev++;

	get_child_devices_rec(rp_dev, params->devs, MAX_DEV_PER_PORT, &ndev);
	params->num_dev = ndev;
	if (params->num_dev >= MAX_DEV_PER_PORT) {
		ret = -EINVAL;
		pr_err("realm_get_all_dev_info nums overflow\n");
		return ret;
	}

	return ret;
}

static int dev_delegate(struct pci_dev *pdev)
{
	int ret = 0;
	struct rmi_dev_delegate_params *params = NULL;

	params = (struct rmi_dev_delegate_params *)get_zeroed_page(GFP_KERNEL);
	if (!params)
		return -ENOMEM;

	ret = realm_get_all_dev_info(pdev, params);
	if (ret) {
		free_page((unsigned long)params);
		return ret;
	}

	do {
		ret = rmi_dev_delegate(__pa(params));
		if (RMI_RETURN_STATUS(ret) != RMI_ERROR_COUNT) {
			// succeed or other errors
			break;
		}
		// need to donate a new page to rmm
		ret = rmi_dev_donate_page(__pa(get_zeroed_page(GFP_KERNEL)));
	} while (RMI_RETURN_STATUS(ret) == RMI_SUCCESS);

	free_page((unsigned long)params);

	return ret;
}

inline struct host_dev_info *get_host_dev_info(void)
{
	return &g_host_dev_info;
}

static inline struct guest_dev_info *get_guest_dev_info(void)
{
	return &g_guest_dev_info;
}

void host_dev_info_init(void)
{
	hash_init(g_host_dev_info.pci_dev_htable);
	spin_lock_init(&g_host_dev_info.hash_lock);
}

void guest_dev_info_init(void)
{
	hash_init(g_guest_dev_info.dev_mode_htable);
	spin_lock_init(&g_guest_dev_info.hash_lock);
}

inline struct host_dev_hash_entry *
find_host_dev_entry(struct host_dev_info *hdev_info, u16 pci_bdf)
{
	struct host_dev_hash_entry *entry;

	hash_for_each_possible(hdev_info->pci_dev_htable, entry, node,
			       pci_bdf) {
		if (entry->pci_bdf == pci_bdf)
			return entry;
	}

	return NULL;
}

static inline struct host_dev_hash_entry *
add_host_dev_entry(struct host_dev_info *hdev_info, u16 pci_bdf)
{
	struct host_dev_hash_entry *entry;

	entry = kzalloc(sizeof(*entry), GFP_KERNEL);
	if (!entry)
		return NULL;

	entry->pci_bdf = pci_bdf;
	entry->assigned_state = DEVICE_ASSIGNED_NONE;
	entry->assigned_count = 0;

	hash_add(hdev_info->pci_dev_htable, &entry->node, pci_bdf);

	return entry;
}

static void del_host_dev_entry(struct host_dev_hash_entry *entry)
{
	if (entry->assigned_state == DEVICE_ASSIGNED_NONE &&
	    entry->assigned_count == 0) {
		hash_del(&entry->node);
		kfree(entry);
	}
}

static int dev_assign_to_nvm(struct host_dev_hash_entry *entry)
{
	int ret = 0;

	switch (entry->assigned_state) {
	case DEVICE_ASSIGNED_NONE:
		entry->assigned_state = DEVICE_ASSIGNED_NORMAL;
		entry->assigned_count++;
		break;
	case DEVICE_ASSIGNED_NORMAL:
		entry->assigned_count++;
		break;
	case DEVICE_ASSIGNED_REALM:
		pr_err("Fail to assign dev to nvm, dev is in realm state\n");
		ret = -EBUSY;
		break;
	default:
		pr_err("Invalid assigned state %u when dev assign to nvm\n",
		       entry->assigned_state);
		ret = -EINVAL;
		break;
	}

	return ret;
}

static int dev_assign_to_rvm(struct host_dev_hash_entry *entry, u16 device_id,
			     u16 dev_bdf)
{
	int ret = 0;

	switch (entry->assigned_state) {
	case DEVICE_ASSIGNED_NONE:
		ret = rmi_dev_mode_switch(entry->pci_bdf, device_id, dev_bdf,
					  SWITCH_ADD_REALM_DEV);
		if (ret)
			break;
		entry->assigned_state = DEVICE_ASSIGNED_REALM;
		entry->assigned_count++;
		break;
	case DEVICE_ASSIGNED_NORMAL:
		pr_err("Fail to assign dev to rvm, dev is in nvm use\n");
		ret = -EBUSY;
		break;
	case DEVICE_ASSIGNED_REALM:
		/*
		 * We don't need to switch dev again, but we need to pass
		 * dev info to rmm.
		 */
		ret = rmi_dev_mode_switch(entry->pci_bdf, device_id, dev_bdf,
					  ADD_REALM_DEV);
		if (ret == 0)
			entry->assigned_count++;
		break;
	default:
		pr_err("Invalid assigned state %u when dev assign to rvm\n",
		       entry->assigned_state);
		ret = -EINVAL;
		break;
	}

	return ret;
}

static int rme_dev_mode_init_locked(struct host_dev_info *hdev_info,
				    struct pci_dev *rp_pdev, u16 device_id,
				    struct pci_dev *pdev, bool is_realm)
{
	struct host_dev_hash_entry *entry;
	u16 pci_bdf = pci_dev_id(rp_pdev);
	u16 dev_bdf = pci_dev_id(pdev);

	if (is_realm) {
		if (dev_delegate(pdev)) {
			pr_err("Fail to delegate device to realm\n");
			return -EINVAL;
		}
	}

	entry = find_host_dev_entry(hdev_info, pci_bdf);
	if (!entry) {
		entry = add_host_dev_entry(hdev_info, pci_bdf);
		if (!entry)
			return -ENOMEM;
	}

	return is_realm ? dev_assign_to_rvm(entry, device_id, dev_bdf) :
			  dev_assign_to_nvm(entry);
}

static int rme_dev_mode_init(struct pci_dev *pdev, struct pci_dev *rp_pf_pdev,
			     struct kvm *kvm)
{
	struct host_dev_info *hdev_info = get_host_dev_info();
	bool is_realm = kvm_is_realm(kvm);
	u16 device_id = pdev->device;
	int ret;

	spin_lock(&hdev_info->hash_lock);
	ret = rme_dev_mode_init_locked(hdev_info, rp_pf_pdev, device_id, pdev,
				       is_realm);
	spin_unlock(&hdev_info->hash_lock);
	if (ret == 0 && is_realm)
		kvm->arch.realm.delay_undelegate = true;

	return ret;
}

static void dev_exit_from_vm(struct host_dev_hash_entry *entry, u16 device_id,
			     u16 dev_bdf)
{
	entry->assigned_count--;

	switch (entry->assigned_state) {
	case DEVICE_ASSIGNED_NORMAL:
		if (entry->assigned_count == 0)
			entry->assigned_state = DEVICE_ASSIGNED_NONE;
		return;
	case DEVICE_ASSIGNED_REALM:
		WARN_ON(rmi_dev_mode_switch(entry->pci_bdf, device_id, dev_bdf,
					    REMOVE_REALM_DEV));
		return;
	default:
		pr_err("Invalid assigned state %u when dev exit from vm\n",
		       entry->assigned_state);
		return;
	}
}

static void rme_dev_mode_exit_locked(struct host_dev_info *hdev_info,
				     u16 pci_bdf, u16 device_id, u16 dev_bdf)
{
	struct host_dev_hash_entry *entry;

	entry = find_host_dev_entry(hdev_info, pci_bdf);
	if (!entry) {
		pr_err("Dev %#hx entry not found\n", pci_bdf);
		return;
	}

	dev_exit_from_vm(entry, device_id, dev_bdf);

	del_host_dev_entry(entry);
}

static void rme_dev_mode_exit(struct pci_dev *pdev, struct pci_dev *rp_pf_pdev)
{
	struct host_dev_info *hdev_info = get_host_dev_info();
	u16 pci_bdf = pci_dev_id(rp_pf_pdev);
	u16 dev_bdf = pci_dev_id(pdev);
	u16 device_id = pdev->device;

	spin_lock(&hdev_info->hash_lock);
	rme_dev_mode_exit_locked(hdev_info, pci_bdf, device_id, dev_bdf);
	spin_unlock(&hdev_info->hash_lock);
}

static bool is_hisi_acc_dev(struct pci_dev *pdev)
{
	switch (pdev->vendor) {
	case PCI_VENDOR_ID_HUAWEI:
		switch (pdev->device) {
		case PCI_DEVICE_ID_HUAWEI_ZIP_PF:
		case PCI_DEVICE_ID_HUAWEI_SEC_PF:
		case PCI_DEVICE_ID_HUAWEI_HPRE_PF:
		case PCI_DEVICE_ID_HUAWEI_ZIP_VF:
		case PCI_DEVICE_ID_HUAWEI_SEC_VF:
		case PCI_DEVICE_ID_HUAWEI_HPRE_VF:
			return true;
		default:
			return false;
		}
	default:
		return false;
	}
}

bool is_support_rme(void)
{
	return static_branch_unlikely(&kvm_rme_is_available);
}
EXPORT_SYMBOL_GPL(is_support_rme);

int kvm_rme_dev_mode_init(struct pci_dev *pdev, struct kvm *kvm)
{
	struct pci_dev *root_port;

	if (!is_support_rme())
		return -EINVAL;

	if (!pdev || !kvm)
		return -ENODEV;

	/* For acc device, we use physical function to init mode */
	if (is_hisi_acc_dev(pdev))
		return rme_dev_mode_init(pdev, pci_physfn(pdev), kvm);

	/* For pci-pc device, we use root port to init mode */
	root_port = pcie_find_root_port(pdev);
	if (!root_port) {
		if (kvm_is_realm(kvm)) {
			pci_warn(pdev, "Not supported to assign to rvm\n");
			return -EINVAL;
		} else {
			return 0;
		}
	}
	return rme_dev_mode_init(pdev, root_port, kvm);
}
EXPORT_SYMBOL_GPL(kvm_rme_dev_mode_init);

void kvm_rme_dev_mode_exit(struct pci_dev *pdev, struct kvm *kvm)
{
	struct pci_dev *root_port;

	if (!is_support_rme() || !pdev || !kvm)
		return;

	/* For acc device, we use physical function to exit mode */
	if (is_hisi_acc_dev(pdev))
		return rme_dev_mode_exit(pdev, pci_physfn(pdev));

	/* For pci-pc device, we use root port to exit mode */
	root_port = pcie_find_root_port(pdev);
	if (!root_port)
		return;

	return rme_dev_mode_exit(pdev, root_port);
}
EXPORT_SYMBOL_GPL(kvm_rme_dev_mode_exit);

static inline enum device_assigned_state
get_dev_assigned_state_locked(struct host_dev_info *hdev_info, u16 pci_bdf)
{
	struct host_dev_hash_entry *entry;

	entry = find_host_dev_entry(hdev_info, pci_bdf);
	if (!entry)
		return DEVICE_ASSIGNED_NONE;

	return entry->assigned_state;
}

static inline enum device_assigned_state get_dev_assigned_state(u16 pci_bdf)
{
	struct host_dev_info *hdev_info = get_host_dev_info();
	enum device_assigned_state assigned_state;
	unsigned long flags;

	spin_lock_irqsave(&hdev_info->hash_lock, flags);
	assigned_state = get_dev_assigned_state_locked(hdev_info, pci_bdf);
	spin_unlock_irqrestore(&hdev_info->hash_lock, flags);

	return assigned_state;
}

bool is_dev_assigned_realm(struct pci_dev *pdev)
{
	struct pci_dev *root_port;
	u16 pci_bdf;

	root_port = pcie_find_root_port(pdev);
	if (!root_port)
		return false;

	pci_bdf = pci_dev_id(root_port);

	pci_bdf = pci_bdf & MASK_DEV_FUNCTION;

	return get_dev_assigned_state(pci_bdf) == DEVICE_ASSIGNED_REALM;
}
EXPORT_SYMBOL_GPL(is_dev_assigned_realm);

u32 rme_readl_hook(volatile void __iomem *addr, struct pci_dev *pdev)
{
	if (is_support_rme() && is_dev_assigned_realm(pdev))
		return rme_mmio_read32(rme_mmio_va_to_pa(addr), pdev);

	return readl(addr);
}
EXPORT_SYMBOL_GPL(rme_readl_hook);

void rme_writeq_hook(u64 val, volatile void __iomem *addr, struct pci_dev *pdev)
{
	if (is_support_rme() && is_dev_assigned_realm(pdev)) {
		rme_mmio_write64(rme_mmio_va_to_pa(addr), val, pdev);
		return;
	}
	writeq(val, addr);
}
EXPORT_SYMBOL_GPL(rme_writeq_hook);

u32 rme_read32be_hook(volatile void __iomem *addr, struct pci_dev *pdev)
{
	if (is_support_rme() && is_dev_assigned_realm(pdev)) {
		u32 t = rme_mmio_read32(rme_mmio_va_to_pa(addr), pdev);
		return cpu_to_be32(t);
	}

	return ioread32be(addr);
}
EXPORT_SYMBOL_GPL(rme_read32be_hook);

u16 rme_read16be_hook(volatile void __iomem *addr, struct pci_dev *pdev)
{
	if (is_support_rme() && is_dev_assigned_realm(pdev)) {
		u16 t = rme_mmio_read16(rme_mmio_va_to_pa(addr), pdev);
		return cpu_to_be16(t);
	}

	return ioread16be(addr);
}
EXPORT_SYMBOL_GPL(rme_read16be_hook);

u8 rme_read8_hook(volatile void __iomem *addr, struct pci_dev *pdev)
{
	if (is_support_rme() && is_dev_assigned_realm(pdev))
		return rme_mmio_read8(rme_mmio_va_to_pa(addr), pdev);

	return ioread8(addr);
}
EXPORT_SYMBOL_GPL(rme_read8_hook);

void rme_writel_hook(u32 val, volatile void __iomem *addr, struct pci_dev *pdev)
{
	if (is_support_rme() && is_dev_assigned_realm(pdev))
		return rme_mmio_write32(rme_mmio_va_to_pa(addr),
					(u32 __force)__cpu_to_le32(val), pdev);

	writel(val, addr);
}
EXPORT_SYMBOL_GPL(rme_writel_hook);

void __rme_raw_writel_hook(u32 val, volatile void __iomem *addr,
			   struct pci_dev *pdev)
{
	if (is_support_rme() && is_dev_assigned_realm(pdev)) {
		rme_mmio_write32(rme_mmio_va_to_pa(addr), val, pdev);
		return;
	}
	__raw_writel(val, addr);
}
EXPORT_SYMBOL_GPL(__rme_raw_writel_hook);

void rme_write32be_hook(u32 val, volatile void __iomem *addr,
			struct pci_dev *pdev)
{
	if (is_support_rme() && is_dev_assigned_realm(pdev)) {
		u32 t = cpu_to_be32(val);
		return rme_mmio_write32(rme_mmio_va_to_pa(addr), t, pdev);
	}

	iowrite32be(val, addr);
}
EXPORT_SYMBOL_GPL(rme_write32be_hook);

void rme_lo_hi_writeq_hook(__u64 val, void __iomem *addr, struct pci_dev *pdev)
{
	if (is_support_rme() && is_dev_assigned_realm(pdev)) {
		rme_mmio_write32(rme_mmio_va_to_pa(addr), (u32)val, pdev);
		rme_mmio_write32(rme_mmio_va_to_pa(addr + 4), (u32)(val >> 32),
				 pdev);
		return;
	}
	lo_hi_writeq(val, addr);
}
EXPORT_SYMBOL_GPL(rme_lo_hi_writeq_hook);

void rme_hi_lo_writeq_hook(__u64 val, void __iomem *addr, struct pci_dev *pdev)
{
	if (is_support_rme() && is_dev_assigned_realm(pdev)) {
		rme_mmio_write32(rme_mmio_va_to_pa(addr + 4), (u32)(val >> 32),
				 pdev);
		rme_mmio_write32(rme_mmio_va_to_pa(addr), (u32)val, pdev);
		return;
	}
	hi_lo_writeq(val, addr);
}
EXPORT_SYMBOL_GPL(rme_hi_lo_writeq_hook);

u64 rme_lo_hi_readq_hook(void __iomem *addr, struct pci_dev *pdev)
{
	if (is_support_rme() && is_dev_assigned_realm(pdev)) {
		return rme_mmio_read64(rme_mmio_va_to_pa(addr), pdev);
	}

	return lo_hi_readq(addr);
}
EXPORT_SYMBOL_GPL(rme_lo_hi_readq_hook);

void __rme_iowrite64_copy_hook(void __iomem *to, const void *from, size_t count,
			       struct pci_dev *pdev)
{
	if (is_support_rme() && is_dev_assigned_realm(pdev)) {
		u64 __iomem *dst = to;
		const u64 *src = from;
		const u64 *end = src + count;

		while (src < end)
			rme_mmio_write64(rme_mmio_va_to_pa(dst++), *src++,
					 pdev);
		return;
	}
	__iowrite64_copy(to, from, count);
}
EXPORT_SYMBOL_GPL(__rme_iowrite64_copy_hook);

static inline bool find_dev_mode_entry(struct guest_dev_info *gdev_info,
				       u16 device_bdf, bool *realm_mode)
{
	struct dev_mode_hash_entry *entry;
	bool in_htable = false;

	rcu_read_lock();
	hash_for_each_possible_rcu(gdev_info->dev_mode_htable, entry, node,
				   device_bdf) {
		if (entry->device_bdf == device_bdf) {
			in_htable = true;
			*realm_mode = entry->realm_mode;
			break;
		}
	}
	rcu_read_unlock();

	return in_htable;
}

static inline int add_dev_mode_entry(struct guest_dev_info *gdev_info,
				     u16 device_bdf, bool realm_mode)
{
	struct dev_mode_hash_entry *entry;

	entry = kzalloc(sizeof(*entry), GFP_KERNEL);
	if (!entry)
		return -ENOMEM;

	entry->device_bdf = device_bdf;
	entry->realm_mode = realm_mode;

	spin_lock(&gdev_info->hash_lock);
	hash_add_rcu(gdev_info->dev_mode_htable, &entry->node, device_bdf);
	spin_unlock(&gdev_info->hash_lock);

	return 0;
}

static inline bool is_guest_dev_assigned_realm(u16 device_bdf)
{
	struct guest_dev_info *gdev_info = get_guest_dev_info();
	bool realm_mode;

	if (find_dev_mode_entry(gdev_info, device_bdf, &realm_mode))
		return realm_mode;

	realm_mode = is_device_realm(device_bdf);

	WARN_ON(add_dev_mode_entry(gdev_info, device_bdf, realm_mode));

	return realm_mode;
}

static bool dev_is_ub(struct device *dev)
{
	return false;
}

bool is_device_shared(struct device *dev)
{
	struct pci_dev *pci_dev;
	struct platform_device *plat_dev;

	if (!is_realm_world())
		return true;

	if (dev_is_pci(dev)) {
		pci_dev = to_pci_dev(dev);
		return !is_guest_dev_assigned_realm(pci_dev_id(pci_dev));
	} else if (dev_is_platform(dev)) {
		plat_dev = to_platform_device(dev);
		/* In realm, vsmmu is regarded as non-shared, return false */
		return !!strcmp(plat_dev->name, "arm-smmu-v3");
	} else if (dev_is_ub(dev)) {
		/* UMMU command and event queue need to be accessable by qemu. */
		if (strncmp(dev_name(dev), "hisi_ummu", strlen("hisi_ummu")) ==
		    0)
			return true;
		return false;
	}

	return true;
}

static inline u64 get_pci_desc_pbase(struct pci_dev *dev, u16 msi_index)
{
	u64 table_pbase, desc_pbase;
	u32 table_offset;
	u8 bir;

	/* Get the MSI-X table physical address */
	pci_read_config_dword(dev, dev->msix_cap + PCI_MSIX_TABLE,
			      &table_offset);
	bir = (u8)(table_offset & PCI_MSIX_TABLE_BIR);
	table_offset &= PCI_MSIX_TABLE_OFFSET;
	table_pbase = pci_resource_start(dev, bir) + table_offset;

	/* Get the MSI-X entry physical address */
	desc_pbase = table_pbase + msi_index * PCI_MSIX_ENTRY_SIZE;

	return desc_pbase;
}

bool rme_dev_pci_read_msi_msg(struct msi_desc *desc, struct msi_msg *msg)
{
	struct pci_dev *dev = msi_desc_to_pci_dev(desc);
	u64 pbase;

	if (!is_support_rme() || !is_dev_assigned_realm(dev))
		return false;

	pbase = get_pci_desc_pbase(dev, desc->msi_index);
	printk(KERN_INFO "  RMI MMIO CALLER 1.\n");
	msg->address_lo = (u32)rmi_mmio_read(pbase + PCI_MSIX_ENTRY_LOWER_ADDR,
					     4, pci_dev_id(dev));
	msg->address_hi = (u32)rmi_mmio_read(pbase + PCI_MSIX_ENTRY_UPPER_ADDR,
					     4, pci_dev_id(dev));
	msg->data = (u32)rmi_mmio_read(pbase + PCI_MSIX_ENTRY_DATA, 4,
				       pci_dev_id(dev));

	return true;
}
EXPORT_SYMBOL_GPL(rme_dev_pci_read_msi_msg);

bool rme_dev_pci_write_msg_msi(struct msi_desc *desc, struct msi_msg *msg)
{
	struct pci_dev *dev = msi_desc_to_pci_dev(desc);
	u64 pbase;
	u32 ctrl;
	bool unmasked;

	if (!is_support_rme() || !is_dev_assigned_realm(dev))
		return false;

	pbase = get_pci_desc_pbase(dev, desc->msi_index);

	ctrl = desc->pci.msix_ctrl;
	unmasked = !(ctrl & PCI_MSIX_ENTRY_CTRL_MASKBIT);

	rmi_mmio_write(pbase + PCI_MSIX_ENTRY_LOWER_ADDR, msg->address_lo, 4,
		       pci_dev_id(dev));
	rmi_mmio_write(pbase + PCI_MSIX_ENTRY_UPPER_ADDR, msg->address_hi, 4,
		       pci_dev_id(dev));
	rmi_mmio_write(pbase + PCI_MSIX_ENTRY_DATA, msg->data, 4,
		       pci_dev_id(dev));

	if (unmasked && desc->pci.msi_attrib.can_mask)
		rmi_mmio_write(pbase + PCI_MSIX_ENTRY_VECTOR_CTRL, ctrl, 4,
			       pci_dev_id(dev));

	/* Ensure that the writes are visible in the device */
	rmi_mmio_read(pbase + PCI_MSIX_ENTRY_DATA, 4, pci_dev_id(dev));

	return true;
}
EXPORT_SYMBOL_GPL(rme_dev_pci_write_msg_msi);

bool rme_dev_msix_prepare_msi_desc(struct pci_dev *dev, struct msi_desc *desc)
{
	u64 pbase;

	if (!is_support_rme() || !is_dev_assigned_realm(dev))
		return false;

	pbase = get_pci_desc_pbase(dev, desc->msi_index);
	desc->pci.msix_ctrl = (u32)rmi_mmio_read(
		pbase + PCI_MSIX_ENTRY_VECTOR_CTRL, 4, pci_dev_id(dev));

	return true;
}
EXPORT_SYMBOL_GPL(rme_dev_msix_prepare_msi_desc);

bool rme_dev_pci_msix_write_vector_ctrl(struct msi_desc *desc, u32 ctrl)
{
	struct pci_dev *dev = msi_desc_to_pci_dev(desc);
	u64 pbase;

	if (!is_support_rme() || !is_dev_assigned_realm(dev))
		return false;

	pbase = get_pci_desc_pbase(dev, desc->msi_index);

	if (desc->pci.msi_attrib.can_mask)
		rmi_mmio_write(pbase + PCI_MSIX_ENTRY_VECTOR_CTRL, ctrl, 4,
			       pci_dev_id(dev));

	return true;
}
EXPORT_SYMBOL_GPL(rme_dev_pci_msix_write_vector_ctrl);

bool rme_dev_pci_msix_mask(struct msi_desc *desc)
{
	struct pci_dev *dev = msi_desc_to_pci_dev(desc);
	u64 pbase;

	if (!is_support_rme() || !is_dev_assigned_realm(dev))
		return false;

	pbase = get_pci_desc_pbase(dev, desc->msi_index);

	/* Flush write to device */
	rmi_mmio_read(pbase, 4, pci_dev_id(dev));

	return true;
}
EXPORT_SYMBOL_GPL(rme_dev_pci_msix_mask);

bool rme_dev_msix_mask_all(struct pci_dev *dev, int tsize)
{
	u64 pbase;
	u32 ctrl = PCI_MSIX_ENTRY_CTRL_MASKBIT;
	u16 rw_ctrl;
	int i;

	if (!is_support_rme() || !is_dev_assigned_realm(dev))
		return false;

	pbase = get_pci_desc_pbase(dev, 0);

	if (pci_msi_ignore_mask)
		goto out;

	for (i = 0; i < tsize; i++, pbase += PCI_MSIX_ENTRY_SIZE)
		rmi_mmio_write(pbase + PCI_MSIX_ENTRY_VECTOR_CTRL, ctrl, 4,
			       pci_dev_id(dev));

out:
	pci_read_config_word(dev, dev->msix_cap + PCI_MSIX_FLAGS, &rw_ctrl);
	rw_ctrl &= ~PCI_MSIX_FLAGS_MASKALL;
	rw_ctrl |= 0;
	pci_write_config_word(dev, dev->msix_cap + PCI_MSIX_FLAGS, rw_ctrl);

	pcibios_free_irq(dev);
	return true;
}
EXPORT_SYMBOL_GPL(rme_dev_msix_mask_all);

static int set_msix_region_shared(struct pci_dev *pdev, int bar)
{
	resource_size_t start;
	resource_size_t end;
	u32 table_offset;
	u16 control;
	u8 msix_bir;
	u8 tsize;

	pci_read_config_dword(pdev, pdev->msix_cap + PCI_MSIX_TABLE,
			      &table_offset);
	msix_bir = (u8)(table_offset & PCI_MSIX_TABLE_BIR);
	if (msix_bir != bar)
		return 0;

	table_offset &= PCI_MSIX_TABLE_OFFSET;
	start = pci_resource_start(pdev, msix_bir) + table_offset;

	pci_read_config_word(pdev, pdev->msix_cap + PCI_MSIX_FLAGS, &control);
	tsize = msix_table_size(control);
	end = ALIGN(start + tsize * PCI_MSIX_ENTRY_SIZE, PAGE_SIZE);

	return rsi_set_memory_range_shared(start, end);
}

int realm_set_mem_region(struct pci_dev *pdev, int bar)
{
	int ret;

	if (!pdev)
		return -EINVAL;

	if ((bar < 0) || (bar >= PCI_STD_NUM_BARS))
		return -EINVAL;

	if (pci_resource_len(pdev, bar) == 0)
		return 0;

	ret = rsi_set_mmio_range_protected(pci_resource_start(pdev, bar),
					   pci_resource_len(pdev, bar));
	if (ret) {
		pci_info(pdev, "Failed to set bar[%d] to protected\n", bar);
		return ret;
	}

	if (pdev->msix_cap) {
		ret = set_msix_region_shared(pdev, bar);
		if (ret)
			pci_info(pdev, "Failed to set msi-x to shared\n");
	}

	return ret;
}
EXPORT_SYMBOL_GPL(realm_set_mem_region);

int kvm_rme_dev_attach(struct pci_dev *pdev, struct kvm *kvm)
{
	struct rdev_node *realm_dev;
	struct realm *realm;
	phys_addr_t rd;

	if (!pdev || !kvm || !is_support_rme())
		return -EINVAL;

	if (!kvm_is_realm(kvm))
		return 0;

	/* Add the dev to list first. Once the RD is created, do rmi_dev_attach */
	realm_dev = kzalloc(sizeof(*realm_dev), GFP_KERNEL);
	if (!realm_dev)
		return -ENOMEM;

	realm_dev->dev_bdf = pci_dev_id(pdev);
	list_add_tail(&realm_dev->list, &kvm->arch.realm.rdev_list);

	return 0;
}
EXPORT_SYMBOL_GPL(kvm_rme_dev_attach);

static void realm_free_rdev_list(struct realm *realm)
{
	struct rdev_node *pos, *n;

	list_for_each_entry_safe(pos, n, &realm->rdev_list, list) {
		list_del(&pos->list);
		kfree(pos);
	}
}

/* After RD created, call this to do attach dev */
int realm_attach_devs(struct realm *realm)
{
	struct rdev_node *dev;
	phys_addr_t rd;
	int ret = 0;

	if (!realm || !realm->rd)
		return -EINVAL;

	rd = virt_to_phys(realm->rd);

	list_for_each_entry(dev, &realm->rdev_list, list) {
		ret = rmi_dev_attach(dev->dev_bdf, rd);
		if (ret)
			break;
	}

	realm_free_rdev_list(realm);
	return ret;
}