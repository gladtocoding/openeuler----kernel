# UB/UDMA DMA 内存托管方案实现文档

## 一、方案验证与理解

### 1.1 方案核心思想
该优化方案的核心是**将 DMA 内存的所有权从用户进程转移到内核驱动**，通过以下机制实现：

1. **所有权倒置**：物理内存由内核驱动分配和管理，而非用户进程
2. **引用计数管理**：使用 `kref` 追踪内存对象的引用者（文件句柄、VMA 映射等）
3. **异步安全释放**：通过 WorkQueue 延迟释放，确保硬件静默后再释放物理页

### 1.2 方案可行性验证

#### ✅ 技术可行性
- Linux 内核提供了完善的 `kref` 引用计数机制
- WorkQueue 机制支持异步任务处理
- `remap_pfn_range` 支持将物理页映射到用户空间
- 内核内存分配 API（`alloc_pages`、`dma_alloc_coherent`）成熟稳定

#### ✅ 架构兼容性
- 当前代码已使用 `kref` 机制（如 `ubcore_jetty`、`ubcore_vtp` 等）
- 已有 WorkQueue 基础设施（`ubcore_workqueue.c`）
- `ubcore_umem` 和 `udma_umem` 结构可扩展

#### ✅ 安全性保证
- 物理页由内核持有，进程退出时不会立即释放
- 引用计数机制确保"只要有引用，资源就不释放"
- 硬件静默机制确保 DMA 操作安全停止

## 二、实现方案设计

### 2.1 数据结构扩展

#### 2.1.1 ubcore_umem 结构扩展
在 `include/ub/urma/ubcore_types.h` 中扩展 `ubcore_umem` 结构：

```c
struct ubcore_umem {
    struct ubcore_device *ub_dev;
    struct mm_struct *owning_mm;  // 保留用于兼容性，但不再依赖
    uint64_t length;
    uint64_t va;                   // 内核分配的虚拟地址
    union ubcore_umem_flag flag;
    struct sg_table sg_head;
    uint32_t nmap;
    
    // 新增字段
    struct kref refcount;          // 内核引用计数
    struct page **pages;            // 物理页数组（内核持有）
    int npages;                    // 页数
    u32 lkey;                      // 硬件注册句柄（LKey）
    struct work_struct free_work;  // 异步释放任务
    struct list_head vma_list;     // VMA 映射列表
    struct mutex vma_mutex;        // 保护 vma_list
};
```

#### 2.1.2 VMA 私有数据结构
用于在 mmap 时关联 umem 和 VMA：

```c
struct ubcore_umem_vma_priv {
    struct ubcore_umem *umem;
    struct vm_area_struct *vma;
    struct list_head list;
};
```

### 2.2 内存分配流程改造

#### 2.2.1 内核驱动分配物理页
修改 `ubcore_umem_get` 函数，改为由内核驱动分配物理页：

```c
// 伪代码流程
1. 调用 alloc_pages() 或 dma_alloc_coherent() 分配物理页
2. 初始化 kref (ref=1)
3. 构建 sg_table
4. 调用 udma 驱动注册 MR，获取 LKey
5. 返回 umem 对象
```

#### 2.2.2 用户空间映射
通过 mmap 将物理页映射到用户空间：

```c
// 在 ubcore 的 mmap 操作中
1. 建立页表映射（remap_pfn_range）
2. 在 vma->vm_ops->open 中增加 kref_get (ref=2)
3. 在 vma->vm_ops->close 中执行 kref_put
```

### 2.3 异步安全释放机制

#### 2.3.1 释放流程
当 `kref` 归零时：

```c
1. 将清理任务推入 WorkQueue
2. 调用 udma 驱动的硬件静默接口
   - 执行 dereg_mr（通知硬件 Key 失效）
   - 等待硬件流水线排空（Drain Pipeline）
3. 确认硬件无引用后，调用 __free_pages 释放物理页
```

#### 2.3.2 硬件静默接口
在 udma 驱动中实现：

```c
int udma_quiesce_mr(struct ubcore_device *ub_dev, u32 lkey)
{
    // 1. 通知硬件 Key 失效
    // 2. 轮询硬件状态，确保所有 WQE 完成或报错
    // 3. 返回 0 表示硬件已静默
}
```

### 2.4 异常场景处理

#### 场景 1：进程异常退出
- OS 销毁 VMA → `vma_close` → `kref_put` (ref=1)
- OS 关闭文件句柄 → `file_release` → `kref_put` (ref=0)
- 触发异步释放流程，物理页保持有效直到硬件静默

#### 场景 2：硬件正在 DMA 写
- 物理页由内核持有，引用计数非零
- Linux 内存子系统不会分配引用计数非零的物理页
- 硬件可以安全地继续写入

## 三、代码实现步骤

### 步骤 1：扩展数据结构
- [ ] 修改 `ubcore_umem` 结构定义
- [ ] 添加 VMA 私有数据结构
- [ ] 更新相关头文件

### 步骤 2：改造内存分配
- [ ] 修改 `ubcore_umem_get`，改为内核分配
- [ ] 实现物理页到 sg_table 的转换
- [ ] 更新错误处理逻辑

### 步骤 3：实现 mmap 支持
- [ ] 在 ubcore 中实现 mmap 操作
- [ ] 实现 VMA 操作（open/close）
- [ ] 管理引用计数

### 步骤 4：实现异步释放
- [ ] 实现 WorkQueue 释放任务
- [ ] 实现 kref 释放回调
- [ ] 集成到现有 WorkQueue 系统

### 步骤 5：实现硬件静默
- [ ] 在 udma 驱动中实现 `udma_quiesce_mr`
- [ ] 实现硬件状态轮询
- [ ] 集成到释放流程

### 步骤 6：测试与验证
- [ ] 正常流程测试
- [ ] 异常退出场景测试
- [ ] 并发访问测试
- [ ] 性能测试

## 四、注意事项

1. **向后兼容性**：需要支持现有的 pin 用户页模式（通过 flag 控制）
2. **错误处理**：确保所有错误路径正确释放资源
3. **并发安全**：使用适当的锁保护共享数据结构
4. **性能影响**：评估内核分配 vs 用户 pin 的性能差异
5. **硬件兼容性**：确保硬件静默机制与不同硬件版本兼容

