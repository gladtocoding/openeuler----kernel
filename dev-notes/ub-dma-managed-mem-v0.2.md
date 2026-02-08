# 面向云原生的高性能网络（UB/URMA）资源托管与隔离方案设计文档

## 1. 背景与问题阐述 (Background & Problem Statement)

随着云计算与容器化技术的普及，单服务器承载的容器数量（100+）与并发连接数（百万级 Socket）呈指数级增长。在这一趋势下，基于 `ubcore` (User Base Core) 和 `udma` (User DMA Driver) 的高性能网络通信架构，虽然通过 Zero-Copy 和 Kernel-Bypass 技术极大提升了吞吐量与降低了延迟，但也面临着严峻的挑战。

### 1.1 核心挑战 1：DMA 内存生命周期与进程生命周期的竞态条件 (Reliability)

当前，应用进程申请内存并注册给硬件后，内存的物理页生命周期往往绑定于应用进程。

*   **正常流程**：应用申请 -> 注册 MR -> 通信 -> 注销 MR -> 释放内存。
*   **异常流程**：应用进程异常退出（如 `kill -9` 或 Segfault）。操作系统立即回收进程资源，释放物理页表，归还物理页给操作系统内存池（Buddy System）。

**风险与后果**：
在异常流程中，硬件网卡（RNIC）并不知晓进程已死，仍可能继续向已注册的物理地址（PA）写入数据，导致以下严重问题：

1.  **IOMMU Fault / 总线错误**：若操作系统已解除 IOMMU 映射，硬件访问将触发 IOMMU 缺页或 PCIe 非法访问，导致设备复位或系统挂死。
2.  **数据静默损坏 (Silent Data Corruption)**：若操作系统极快地将释放的物理页分配给其他进程，硬件的 DMA 写操作将破坏其他进程的数据，造成极难排查的逻辑错误。
3.  **错误扩散**：单一进程的崩溃可能导致共享同一硬件上下文（Device/Context）的其他业务进程受牵连，引发服务级联故障。

### 1.2 核心挑战 2：资源不足与底噪开销大 (Scalability)

按照传统 RDMA 或 UB 直通模式，硬件资源（QP/CQ/MR）通常与应用进程一一绑定。
*   **资源瓶颈**：如果一个容器或 Socket 连接必须独占一套 QP 相关资源，在单机百万级连接或高密度容器场景下，硬件资源（特别是片上缓存）将迅速耗尽。
*   **底噪开销**：频繁的硬件上下文切换（Context Switch）会带来昂贵的性能代价，无法满足大规模组网需求。

### 1.3 设计目标
构建一层 **“内核态资源托管层”**，实现应用进程与硬件资源的 **逻辑隔离** 与 **物理解耦**。
*   **可靠性**：解决软硬生命周期错配问题，确保应用异常退出时硬件访问安全，消除错误扩散。
*   **资源复用**：通过中间层实现资源的池化与复用，支持多进程/容器共享底层通道，降低底噪，实现大规模扩缩容。

---

## 2. 整体方案设计 (Architecture Overview)

本方案采用 **“内核态资源池化与托管 + 引用计数生命周期管理”** 的设计思想。

### 2.1 设计思想：资源隔离与代理
我们将传统的 **App <-> HW** 直接交互模式，转变为 **App <-> Kernel Proxy (ubcore) <-> HW** 模式：
1.  **所有权倒置 (Ownership Inversion)**：所有的物理资源（DMA 内存、QP、CQ）由内核驱动 `ubcore` **持有（Allocated & Owned）**，而非应用进程。
2.  **使用权映射 (Access Mapping)**：应用进程仅获得资源的 **使用权**（通过 `mmap` 映射内存，通过句柄索引 QP）。
3.  **延迟释放 (Delayed Release)**：物理资源的释放动作不依赖于进程退出，而是依赖于 **硬件静默（Quiesce）** 状态。

### 2.2 架构分层
*   **应用层 (User App/Container)**：
    *   **轻量化客户端**：不再直接持有物理资源，仅持有虚拟句柄（Handle/FD）。
    *   **快速启动/销毁**：资源的申请/释放仅涉及虚拟映射的建立与拆除，配合内核层实现资源的快速分配与回收。
*   **托管层 (ubcore driver)**：
    *   **UB Memory Manager**: 负责分配物理大页内存，构建 `ub_umem_region` 对象池。
    *   **Refcount Sentinel**: 利用内核引用计数（kref）守护资源生命周期，确保“只要有引用（App 或 硬件），资源就不释放”。
    *   **WorkQueue**: 处理异步释放逻辑。
*   **硬件驱动层 (udma driver)**：
    *   **Hardware Registrar**: 将物理页表写入硬件 MPT/MTT。
    *   **Safety Barrier**: 提供硬件静默（Quiesce）机制，确保 DMA 操作安全停止。

---

## 3. 业务流程与生命周期管理 (Lifecycle Management)

### 3.1 核心数据结构 (`ub_umem_region`)
这是在 `ubcore` 中定义的内存管理最小单元：

```c
struct ub_umem_region {
    struct kref refcount;        // 内核原子引用计数 (0=释放, >0=存活)
    struct page **pages;         // 物理页数组 (作为资源的真正持有者)
    struct ub_device *dev;       // 关联设备
    u32 lkey;                    // 硬件注册句柄 (LKey)
    struct list_head context_list; // 共享此内存的上下文列表(用于复用)
    struct work_struct free_work;// 异步释放任务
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

#### B. 数据通信流程 (Data Path & Sharing)
*   **Zero Copy**: 应用直接读写 mmap 得到的虚拟地址。
*   **Resource Multiplexing**: 多个容器（进程）可以 mmap 同一 `ub_umem_region` 或共享同一个 QP 上下文。由于物理资源由内核统一管理，多进程只需增加引用计数（refcount++），无需重复申请昂贵的硬件资源。
*   **Hardware Access**: 硬件直接通过物理地址访问内存。此时，物理页被 Kernel Pin 住，绝对安全。

#### C. 安全销毁流程 (Graceful Teardown)
1.  **App**: 调用 `munmap` 或退出 -> `vma_close` -> `ubcore` 执行 `kref_put`。
2.  **App**: 关闭 FD -> `file_release` -> `ubcore` 执行 `kref_put`。
3.  **触发清理**: 当 `refcount` 归零时，意味着没有任何应用使用该资源，触发 `release` 回调。

### 3.3 异步安全释放机制 (Safe Release)
当 `kref` 归零时，**不能立即释放物理页**，需执行如下状态机：

1.  **Enter WorkQueue**: 将清理任务推入系统工作队列（避免阻塞中断上下文）。
2.  **Hardware Quiesce (udma)**:
    *   执行 `dereg_mr` (通知硬件 Key 失效)。
    *   **Wait/Poll**: 驱动需确保硬件流水线中所有涉及该 LKey 的 WQE 已完成或报错（Drain Pipeline）。
3.  **Release Pages (ubcore)**:
    *   确认硬件无引用后，调用 `__free_pages` 归还物理页给 OS。

---

## 4. 各种异常场景分析 (Exception Handling)

本方案的核心价值在于对异常场景的鲁棒性处理。

### 场景 1：容器/进程 Crash，硬件正在进行 DMA 写操作
*   **现状问题**：操作系统立即回收物理页，硬件继续写入 -> **IOMMU Fault 或 数据损坏**。
*   **本方案行为**：
    1.  OS 销毁 VMA 和 FD，触发 `ubcore` 内的 `kref_put`。
    2.  虽然应用的映射断开了，但 `ub_umem_region` 对象的引用计数机制保证物理页 **绝不会被归还给 OS**。
    3.  硬件继续向物理页写入数据，因为物理页还在原位，写入操作是 **合法且安全的**。
    4.  随后 `ubcore` 的清理任务启动，先通知硬件停止（Dereg MR），再释放物理页。
*   **结果**：✅ **彻底消除了 IOMMU 错误和 Silent Data Corruption。**

### 场景 2：共享通道模式下，某一个容器 Crash (错误扩散问题)
*   **现状问题**：单一进程 Crash 引发硬件错误（如 QP Error），导致共享该 QP 的其他容器通信中断。
*   **本方案行为**：
    1.  崩溃容器的退出仅导致其持有的引用计数减少。
    2.  由于物理资源由内核托管，且设计了“硬件静默”机制，整个过程硬件不会触发 Fatal Error。
    3.  共享该资源的其容器感知不到底层的动荡，业务完全不受影响。
*   **结果**：✅ **实现了完美的故障隔离。**

---

## 5. 效果总结

通过实施本方案，我们实现了以下核心价值：

1.  **极致的可靠性 (Robustness)**：
    *   将物理内存生命周期从“应用绑定”升级为“内核对象绑定”。
    *   彻底消除了因进程崩溃导致的 PCIe/IOMMU 硬件错误及数据损坏风险。
2.  **大规模扩展能力 (Scalability)**：
    *   通过内核层的资源池化与复用，打破了“单连接独占硬件资源”的限制。
    *   支持单机 100+ 容器及百万级 Socket 连接的大规模组网需求，且底噪极低。
3.  **架构兼容性 (Compatibility)**：
    *   基于现有的 `ubcore` + `udma` 驱动架构，仅需在控制面路径（Control Path）引入中间层逻辑，数据面（Data Path）依然保持 Zero-Copy 的高性能特性。

**结论：** 该方案是当前 Linux 环境下解决高性能网络虚拟化、资源隔离与生命周期管理的最佳实践。
