特定于 UB/UDMA 架构的高性能网络内存安全托管方案设计文档

---

## 1. 问题阐述 (Problem Statement)

在基于 `ubcore` (User Base Core) 和 `udma` (User DMA Driver) 的高性能网络通信场景中，采用 Zero-Copy 和用户态直接驱动硬件（Kernel-Bypass）技术以提升吞吐量与降低延迟。然而，这种架构面临一个关键的健壮性问题：**DMA 内存生命周期与进程生命周期的竞态条件**。

### 1.1 现状分析
当前，应用进程申请内存并注册给硬件后，内存的物理页生命周期往往绑定于应用进程。
*   **正常流程**：应用申请 -> 注册 MR -> 通信 -> 注销 MR -> 释放内存。
*   **异常流程**：应用进程异常退出（如 `kill -9` 或 Segfault）。操作系统立即回收进程资源，释放物理页表，归还物理页给操作系统内存池（Buddy System）。

### 1.2 风险与后果
在异常流程中，硬件网卡（RNIC）并不知晓进程已死，仍可能继续向已注册的物理地址（PA）写入数据：
1.  **IOMMU Fault / 总线错误**：若操作系统已解除 IOMMU 映射，硬件访问将触发 IOMMU 缺页或 PCIe 非法访问，导致设备复位或系统挂死。
2.  **数据静默损坏 (Silent Data Corruption)**：若操作系统极快地将释放的物理页分配给其他进程，硬件的 DMA 写操作将破坏其他进程的数据，造成极难排查的逻辑错误。
3.  **错误扩散**：单一进程的崩溃可能导致共享同一硬件上下文（Device/Context）的其他业务进程受牵连，引发服务级联故障。

---

## 2. 整体方案设计 (Architecture Overview)

本方案采用 **“内核态内存托管 + 延迟释放机制”**。核心思想是将 DMA 内存的 **所有权（Ownership）** 从用户态进程转移至内核驱动 `ubcore`，应用进程仅拥有 **使用权（Access Permission）**。

### 2.1 设计原则
1.  **所有权倒置**：内存分配与物理页锁定由 `ubcore` 驱动负责，而非应用 `malloc`。
2.  **生命周期解耦**：物理页的生命周期由内核对象引用计数（KRef）管理，独立于用户进程的虚拟地址空间。
3.  **安全释放屏障**：引入“硬件静默期”，确保仅在确认硬件停止访问后，才真正释放物理资源。

### 2.2 架构分层
*   **应用层 (User App)**：只负责从 `ubcore` 获取内存句柄（Handle/FD），并映射（mmap）到用户空间，不直接管理物理内存。
*   **管理层 (ubcore driver)**：
    *   **Resource Manager**: 负责分配连续/非连续物理页，维护 `ub_umem_region` 对象。
    *   **KRef Management**: 追踪每个内存对象的引用者（File FD, VMA 等）。
    *   **WorkQueue**: 处理异步释放逻辑。
*   **硬件驱动层 (udma driver)**：
    *   **Hardware Registration**: 将物理页表写入硬件 MPT/MTT。
    *   **Quiesce Interface**: 提供强制注销 MR 并等待硬件队列排空的接口。

---

## 3. 核心对象与流程设计 (Detailed Design)

### 3.1 核心数据结构 (`ub_umem_region`)
在 `ubcore` 中定义如下结构，作为内存管理的最小单元：

```c
struct ub_umem_region {
    struct kref refcount;        // 内核原子引用计数
    struct page **pages;         // 物理页数组 (持有者)
    int npages;
    struct ub_device *dev;       // 关联设备
    u32 lkey;                    // 硬件注册句柄 (LKey)
    struct work_struct free_work;// 异步释放任务
    // ... 其他元数据
};
```

### 3.2 业务流程图解

#### A. 初始化与分配流程 (Allocation)
1.  **App -> ubcore**: 调用 `ioctl(UBCORE_CMD_ALLOC_UMEM, size)`。
2.  **ubcore**:
    *   调用内核 API (`alloc_pages` / `dma_alloc_coherent`) 分配物理页。
    *   初始化 `ub_umem_region`，`kref_init` (ref=1)。
    *   调用 **udma** 驱动，注册 MR，获取 LKey。
    *   返回 `umem_id` 或 `offset` 给应用。
3.  **App -> ubcore**: 调用 `mmap(ubcore_fd, offset)`。
4.  **ubcore (`.mmap`)**:
    *   建立页表映射（`remap_pfn_range`）。
    *   **关键动作**: 在 `vma->vm_ops->open` 中增加 `kref_get` (ref=2)。
    *   此时，物理页有两重保护：文件句柄 + VMA 映射。

#### B. 数据通信流程 (Data Path)
*   **App**: 直接向 mmap 得到的虚拟地址写入数据，提交 Send 请求。
*   **Hardware**: 直接 DMA 读取物理内存，此时物理页被 Kernel Pin 住，绝对安全。

#### C. 正常销毁流程 (De-allocation)
1.  **App**: 调用 `munmap` -> `vma_close` -> `ubcore` 执行 `kref_put` (ref=1)。
2.  **App**: 调用 `ioctl(FREE)` 或关闭 FD -> `file_release` -> `ubcore` 执行 `kref_put` (ref=0)。
3.  **触发清理**: 引用计数归零，触发 `release` 回调。

### 3.3 异步安全释放机制 (Safe Release)
当 `kref` 归零时，**不能立即释放物理页**，需执行如下状态机：

1.  **Enter WorkQueue**: 将清理任务推入系统工作队列（避免阻塞中断上下文）。
2.  **Hardware Quiesce (udma)**:
    *   执行 `dereg_mr` (通知硬件 Key 失效)。
    *   **Wait/Poll**: 驱动需确保硬件流水线中所有涉及该 LKey 的 WQE 已完成或报错（Drain Pipeline）。即便硬件有残留包到达，因 Key 已无效，硬件会丢弃而不访问内存。
3.  **Release Pages (ubcore)**:
    *   确认硬件无引用后，调用 `__free_pages` 归还物理页给 OS。

---

## 4. 异常场景分析 (Exception Handling)

本方案的核心价值在于对异常场景的鲁棒性处理。

### 场景 1：应用进程 Segfault / Kill -9 (所有权保护)
*   **动作**：OS 强制回收进程资源，执行 `do_exit`。
    1.  OS 销毁 VMA：触发 `vma_close` -> `ubcore` 执行 `kref_put`。
    2.  OS 关闭文件句柄 FD：触发 `file_release` -> `ubcore` 执行 `kref_put`。
*   **结果**：`kref` 归零，触发上述 **3.3 异步安全释放流程**。
*   **硬件状态**：在此期间，硬件可能会继续写入。因为 `ubcore` 尚未释放物理页，**物理地址依然有效且对应正确的物理页**。
*   **安全性**：✅ **不仅不会写入错误的内存，也不会导致 IOMMU 错误。**

### 场景 2：硬件正在 DMA 写，内存会被分配给别人吗？(数据损坏防护)
*   **分析**：在上述场景中，虽然应用层映射已断开，但物理页的 `struct page` 引用计数（Page Count）由内核 `ubcore` 驱动持有。
*   **内核机制**：Linux 内存子系统（Buddy System）**严禁**分配引用计数非零的物理页。
*   **结果**：即便 `kref` 归零进入 WorkQueue 阶段，物理页依然属于驱动。直到 `udma` 确认硬件停止访问并执行 `free_pages` 后，物理页才真正变为空闲。
*   **安全性**：✅ **物理内存绝不会在硬件访问期间被操作系统重新分配（Re-use），彻底根除 Silent Data Corruption。**

### 场景 3：恶意应用 mmap 后不释放但退出
*   **分析**：Linux 内核保证进程退出时自动清理所有 VMA 和 FD。
*   **结果**：等同于场景 1，内核会自动触发 `close` 回调，不存在资源泄露风险。

---

## 5. 效果总结

通过实施本方案，我们实现了以下工程目标：

1.  **健壮性提升 (Robustness)**：
    *   将物理内存生命周期从“应用绑定”升级为“内核对象绑定”。
    *   彻底消除了因进程崩溃导致的 PCIe/IOMMU 硬件错误。
2.  **安全性增强 (Safety)**：
    *   利用异步释放队列（WorkQueue），创造了“硬件静默窗口”，杜绝了物理地址重用导致的数据损坏风险。
3.  **架构兼容性 (Compatibility)**：
    *   基于现有的 `udma` 和 `ubcore` 驱动架构，仅需扩展 `ioctl` 接口与 `file_operations`，无需侵入 Linux 内核核心代码，改动风险可控。

**结论：** 该方案是当前 Linux 内核驱动开发中解决 DMA 生命周期的最佳实践，具备极高的可行性与稳定性。

