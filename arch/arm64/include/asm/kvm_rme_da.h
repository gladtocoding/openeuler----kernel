/* SPDX-License-Identifier: GPL-2.0 */
#ifndef __ASM_KVM_RME_DA_H
#define __ASM_KVM_RME_DA_H

#include <linux/hashtable.h>
#include <asm/kvm_host.h>
#include <asm/kvm_rme.h>

#define MAX_REALM_DEV_NUM_ORDER 8
#define MAX_DEV_PER_PORT 256
#define MASK_DEV_FUNCTION 0xfff8
struct rmi_dev_delegate_params {
	/* BDF of PCIe root bus, F=0. BD are used to calculate APB base and port number. */
	uint16_t root_bd;
	uint16_t num_dev; /* number of attachable devices */
	uint16_t last_batch; /* Is this the last batch in the sequence */
	uint16_t _reserved; /* padding for 64-bit alignment */
	uint16_t devs[MAX_DEV_PER_PORT]; /* BDF of each attachable device */
};

struct rdev_node {
	uint16_t dev_bdf;
	struct list_head list;
};

/**
 * enum device_assigned_state - Whether the device is assigned to VM.
 * @DEVICE_ASSIGNED_NONE: Device is not assigned to VM (default).
 * @DEVICE_ASSIGNED_NORMAL: Device is assigned to Normal VM by the user.
 * @DEVICE_ASSIGNED_REALM: Device is assigned to Realm VM by the user.
 */
enum device_assigned_state {
	DEVICE_ASSIGNED_NONE = 0,
	DEVICE_ASSIGNED_NORMAL,
	DEVICE_ASSIGNED_REALM,
};

struct host_dev_hash_entry {
	u16 pci_bdf; /* bdf of the root port pci device */
	enum device_assigned_state assigned_state;
	u32 assigned_count;
	struct hlist_node node; /* hash table */
};

struct host_dev_info {
	DECLARE_HASHTABLE(pci_dev_htable, MAX_REALM_DEV_NUM_ORDER);
	spinlock_t hash_lock; /* spinlock to protect host dev hash table */
};

bool is_support_rme(void);
int kvm_rme_dev_mode_init(struct pci_dev *pdev, struct kvm *kvm);
void kvm_rme_dev_mode_exit(struct pci_dev *pdev, struct kvm *kvm);

int realm_pcipc_ns_add(const struct pci_device_id *id_table);
void realm_pcipc_ns_remove(const struct pci_device_id *id_table);
bool is_realm_pcipc_ns(struct device *dev);
void host_dev_info_init(void);
void guest_dev_info_init(void);
bool is_device_shared(struct device *dev);
int realm_attach_devs(struct realm *realm);
int kvm_rme_dev_attach(struct pci_dev *pdev, struct kvm *kvm);

bool rme_dev_pci_read_msi_msg(struct msi_desc *desc, struct msi_msg *msg);
bool rme_dev_pci_write_msg_msi(struct msi_desc *desc, struct msi_msg *msg);
bool rme_dev_msix_prepare_msi_desc(struct pci_dev *dev, struct msi_desc *desc);
bool rme_dev_pci_msix_write_vector_ctrl(struct msi_desc *desc, u32 ctrl);
bool rme_dev_pci_msix_mask(struct msi_desc *desc);
bool rme_dev_msix_mask_all(struct pci_dev *dev, int tsize);
int realm_set_mem_region(struct pci_dev *pdev, int bar);
struct host_dev_info *get_host_dev_info(void);
struct host_dev_hash_entry *find_host_dev_entry(struct host_dev_info *hdev_info,
						u16 pci_bdf);

#ifdef CONFIG_HISI_CCA_DA
bool is_dev_assigned_realm(struct pci_dev *pdev);

u32 rme_readl_hook(volatile void __iomem *addr, struct pci_dev *pdev);
u32 rme_read32be_hook(volatile void __iomem *addr, struct pci_dev *pdev);
u16 rme_read16be_hook(volatile void __iomem *addr, struct pci_dev *pdev);
u8 rme_read8_hook(volatile void __iomem *addr, struct pci_dev *pdev);
void rme_writel_hook(u32 val, volatile void __iomem *addr,
		     struct pci_dev *pdev);

void rme_writeq_hook(u64 val, volatile void __iomem *addr,
		     struct pci_dev *pdev);
void rme_write32be_hook(u32 val, volatile void __iomem *addr,
			struct pci_dev *pdev);
void rme_lo_hi_writeq_hook(__u64 val, void __iomem *addr, struct pci_dev *pdev);
void rme_hi_lo_writeq_hook(__u64 val, void __iomem *addr, struct pci_dev *pdev);
u64 rme_lo_hi_readq_hook(void __iomem *addr, struct pci_dev *pdev);
void __rme_raw_writel_hook(u32 val, volatile void __iomem *addr,
			   struct pci_dev *pdev);
void __rme_iowrite64_copy_hook(void __iomem *to, const void *from, size_t count,
			       struct pci_dev *pdev);

#else
#define rme_writel_hook(v, a, p) writel(v, a)
#define rme_readl_hook(a, p) readl(a)
#define rme_writeq_hook(v, a, p) writeq(v, a)
#define rme_lo_hi_writeq_hook(v, a, p) lo_hi_writeq(v, a)
#define rme_hi_lo_writeq_hook(v, a, p) hi_lo_writeq(v, a)
#define rme_lo_hi_readq_hook(a, p) lo_hi_readq(a)
#define __rme_raw_writel_hook(v, a, p) __raw_writel(v, a)
#endif

#endif