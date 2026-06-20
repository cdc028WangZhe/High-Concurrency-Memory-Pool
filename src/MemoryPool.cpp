   #include"memory_pool/MemoryPool.h"
   #include"ThreadCache.h"
   #include"PageCache.h"
   #include"Common.h"
   
   #include<cassert>   
   
  void* Concurrent_Memory_Pool::ConcurrentAllocate(std::size_t bytes)
{
    // 处理申请 0 字节内存的边界情况
    // C++ 标准要求即使申请 0 字节也要返回一个合法且不同的指针，但这里简化处理直接返回空
    if(bytes == 0)
    {
        return nullptr;
    }

    // 路径一：小对象分配
    // 如果申请的字节数小于等于内存池定义的最大小对象阈值 (MaxBytes，通常是 256KB)
    if(bytes <= MaxBytes)
    {
        // 从线程本地缓存 中分配
        // 优点：线程独享无锁，极速分配，是高并发性能的核心保障
        return ThreadCache::GetThreadCache().Allocate(bytes);
    }

    // 路径二：中等对象分配
    // 如果申请的字节数小于等于最大页大小阈值 (MaxPageBytes，通常对应 PageCache 的最大管理页数)
    if(bytes <= MaxPageBytes)
    {
        // 计算需要的页数，使用向上取整技巧
        // 例：PageSize=4KB，bytes=5KB，则 (5 + 4 - 1) / 4 = 2 页
        std::size_t page_count = (bytes + PageSize - 1) / PageSize;

        // 从全局的页缓存 中分配指定数量的页
        // PageCache 需要加锁，但锁的粒度比系统调用小得多
        Span* span = PageCache::GetInstance().NewSpan(page_count);

        // 如果页缓存分配失败，返回空指针
        if(span == nullptr)
        {
            return nullptr;
        }

        // 将 Span 的页号转换为实际的内存起始地址
        // 逻辑：span->page_id 是页的编号，左移 PageShift 位 (通常为12，即 4KB 的位偏移) 
        // 等价于 page_id * PageSize，得到物理地址，再用 reinterpret_cast 转为 void*
        return reinterpret_cast<void*>(span->page_id << PageShift);
    }

    // 路径三：大对象分配
    // 超出 PageCache 管理范围的超大内存，直接向操作系统申请
    // 同样使用向上取整计算需要的页数
    return PageCache::GetInstance().SystemAllocate((bytes + PageSize - 1) / PageSize);
}


void Concurrent_Memory_Pool::ConcurrentDeallocate(
    void* ptr,
    std::size_t bytes)
{
    // 边界情况处理：释放空指针直接返回，防止空指针解引用等错误
    if(ptr == nullptr)
    {
        return;
    }

    // 路径一：小块内存回收
    // 如果释放的内存大小属于小对象范畴 (≤ MaxBytes)
    if(bytes <= MaxBytes)
    {
        // 归还给线程本地缓存
        // 优点：无锁操作，极速回收，是高并发性能的核心保障
        ThreadCache::GetThreadCache().Deallocate(ptr, bytes);

        return;
    }

    // 路径二：中块内存回收
    // 如果释放的内存大小属于中等对象范畴 (MaxBytes < bytes ≤ MaxPageBytes)
    if(bytes <= MaxPageBytes)
    {
        // 1. 通过内存地址反查其所属的 Span 结构
        // 内存池底层维护了一个页号到 Span 的映射表（通常存放在 PageCache 中）
        Span* span = PageCache::GetInstance().MapObjectToSpan(ptr);

        // 断言：确保查到了有效的 Span，如果为空说明传入了非法地址或内存池映射表损坏
        assert(span != nullptr);

        // 重新计算这块内存占用的页数（向上取整）
        std::size_t page_count = (bytes + PageSize - 1) / PageSize;

        // 断言：验证查出的 Span 管理的页数，与调用者传入的 bytes 计算出的页数是否一致
        // 如果不一致，说明传入的 bytes 有误，或者 Span 元数据被破坏
        assert(span->n == page_count);

        // 断言：验证传入的指针 ptr 确实是该 Span 管理的内存的起始地址
        // span->page_id << PageShift 相当于 span 起始页对应的物理内存起始地址
        // 防止用户传入了 Span 内部偏移后的地址进行整体释放
        assert(reinterpret_cast<std::size_t>(ptr) == (span->page_id << PageShift));

        // 2. 将整个 Span 归还给 PageCache
        // PageCache 会尝试合并前后的空闲 Span，以解决内存碎片问题
        PageCache::GetInstance().ReleaseSpanToPageCache(span);

        return;
    }

    // 路径三：大块内存回收
    // 超出 PageCache 管理范围的超大内存，直接归还给操作系统
    std::size_t page_count = (bytes + PageSize - 1) / PageSize;

    // 调用系统级别的内存释放接口（如 Linux 下的 munmap 或 Windows 下的 VirtualFree）
    PageCache::GetInstance().SystemDeallocate(ptr, page_count);
}
