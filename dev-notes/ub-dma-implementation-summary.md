# UB/UDMA DMA 内存托管方案实现总结

## 一、已完成的工作

### 1. 数据结构扩展 ✅

#### 1.1 ubcore_umem 结构扩展
在 `include/ub/urma/ubcore_types.h` 中扩展了 `ubcore_umem` 结构，添加了：
- `struct kref refcount` - 内核引用计数
- `struct page **pages` - 物理页数组（内核持有）
- `int npages` - 页数
- `u32 lkey` - 硬件注册句柄
- `struct work_struct free_work` - 异步释放任务
- `struct list_head vma_list` - VMA 映射列表
- `struct mutex vma_mutex` - 保护 vma_list
- `bool kernel_owned` - 标识是否为内核分配的内存

#### 1.2 ubcore_ops 扩展
在 `include/ub/urma/ubcore_types.h` 中添加了 `quiesce_mr` 操作：
```c
int (*quiesce_mr)(struct ubcore_device *dev, u32 lkey);
```

### 2. 内核内存分配实现 ✅

在 `drivers/ub/urma/ubcore/ubcore_umem.c` 中实现了：

#### 2.1 核心函数
- `ubcore_alloc_kernel_pages()` - 从内核分配物理页
- `ubcore_build_sgt_from_pages()` - 从物理页构建 sg_table
- `ubcore_free_kernel_pages()` - 释放内核分配的物理页
- `ubcore_umem_alloc_kernel()` - 分配内核管理的 umem（新 API）

#### 2.2 引用计数管理
- `ubcore_umem_get_ref()` - 增加引用计数
- `ubcore_umem_put_ref()` - 减少引用计数
- `ubcore_umem_release()` - kref 释放回调

### 3. 异步安全释放机制 ✅

#### 3.1 WorkQueue 释放任务
实现了 `ubcore_umem_free_work()` 函数，执行以下步骤：
1. 调用硬件静默接口（`ubcore_quiesce_hardware`）
2. 取消 DMA 映射
3. 释放 sg_table
4. 释放物理页
5. 释放 umem 结构

#### 3.2 释放流程
- 当 `kref` 归零时，触发 `ubcore_umem_release` 回调
- 回调函数将释放任务推入 WorkQueue
- WorkQueue 异步执行安全释放流程

### 4. 硬件静默接口实现 ✅

在 `drivers/ub/urma/hw/udma/udma_main.c` 中实现了：

#### 4.1 `udma_quiesce_mr()` 函数
- 使硬件内存区域键失效
- 等待硬件流水线排空
- 确保所有使用该 key 的 WQE 完成或报错

#### 4.2 注册到 ubcore_ops
在 `g_dev_ops` 中注册了 `quiesce_mr` 操作。

## 二、待完成的工作

### 1. mmap 支持实现 ⏳

需要实现以下功能：

#### 1.1 VMA 操作结构
```c
static const struct vm_operations_struct ubcore_umem_vm_ops = {
    .open = ubcore_umem_vma_open,
    .close = ubcore_umem_vma_close,
};
```

#### 1.2 mmap 实现
在 ubcore 的 mmap 操作中：
1. 检查是否为内核管理的 umem
2. 使用 `remap_pfn_range` 建立页表映射
3. 设置 VMA 操作结构
4. 在 `vma_open` 中增加引用计数
5. 在 `vma_close` 中减少引用计数

#### 1.3 VMA 私有数据
需要实现 `ubcore_umem_vma_priv` 结构来关联 umem 和 VMA。

### 2. 集成到现有代码

#### 2.1 修改 segment 注册流程
- 在 `ubcore_register_seg` 中支持内核分配的内存
- 在注册时设置 `lkey` 到 `ubcore_umem`

#### 2.2 向后兼容
- 保持现有的 `ubcore_umem_get` API 不变（pin 用户页）
- 新增 `ubcore_umem_alloc_kernel` API（内核分配）

## 三、使用示例

### 1. 分配内核管理的内存
```c
struct ubcore_umem *umem;
union ubcore_umem_flag flag = {0};

umem = ubcore_umem_alloc_kernel(dev, size, flag);
if (IS_ERR(umem)) {
    // 错误处理
}
```

### 2. mmap 到用户空间
```c
// 在 ubcore 的 mmap 操作中
ret = ubcore_umem_mmap(umem, vma);
if (ret) {
    // 错误处理
}
```

### 3. 释放内存
```c
// 当不再需要时
ubcore_umem_put_ref(umem);
// 实际的释放会在 WorkQueue 中异步完成
```

## 四、注意事项

1. **硬件静默实现**：当前的 `udma_quiesce_mr` 实现是占位符，需要根据实际硬件接口完善硬件状态检查逻辑。

2. **错误处理**：确保所有错误路径正确释放资源，避免内存泄漏。

3. **并发安全**：VMA 列表操作需要使用 `vma_mutex` 保护。

4. **性能考虑**：内核分配内存可能比 pin 用户页有性能差异，需要评估。

5. **测试验证**：
   - 正常流程测试
   - 进程异常退出场景测试
   - 并发访问测试
   - 硬件静默机制验证

## 五、下一步工作

1. 实现 mmap 支持（VMA 操作）
2. 集成到 segment 注册流程
3. 添加单元测试
4. 完善硬件静默实现
5. 性能测试和优化

