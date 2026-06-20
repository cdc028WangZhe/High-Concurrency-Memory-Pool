#include "PageCache.h"

#include <algorithm>
#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <sys/mman.h>

// PageCache类的单例模式实现获取实例的函数
// 使用静态局部变量实现线程安全的单例模式
    PageCache& PageCache::GetInstance()
    {
    // 静局部变量instance，确保只创建一次实例
        static PageCache instance;
    // 返回已创建的实例引用
        return instance;
    }

    /**
 * 将释放的 Span 回收到 PageCache 中
 * span 要回收的 Span 指针
 * 
 * 核心功能：
 * 1. 重置 Span 状态，准备回收
 * 2. 尝试与左右相邻的空闲 Span 合并
 * 3. 将合并后的 Span 挂入对应的 Span_List
 * 
 * 关键设计：
 * - 使用互斥锁保证线程安全
 * - 采用"合并优先"策略减少内存碎片
 * - 使用对象池复用 Span 对象
 */
void PageCache::ReleaseSpanToPageCache(Span* span)
{
    // 1. 加锁保护，确保线程安全
    // PageCache 是全局共享资源，必须加锁
    std::lock_guard<std::mutex> guard(page_lock);

    // 2. 重置 Span 状态
    // 清空 freelist：释放掉之前挂接的内存块链表
    span->freelist = nullptr;
    // 重置 object_size：清除之前管理的内存块大小
    span->object_size = 0;
    // 重置 usecount：清除使用计数
    span->usecount = 0;
    // 清空链表指针
    span->next = nullptr;
    span->prev = nullptr;
    
    // 3. 从映射表中注销该 Span
    // 在合并之前先移除，避免重复合并
    UnregisterSpan(span);

    // 4. 计算左右相邻的页号
    // left_free_span: 当前 Span 前面一页的页号
    size_t left_free_span = span->page_id - 1;
    // right_free_span: 当前 Span 后面一页的页号（当前 Span 的最后一页 + 1）
    size_t right_free_span = span->page_id + span->n;

    // 5. 尝试合并左侧相邻的空闲 Span
    // 在 free_span_map 中查找左侧相邻的 Span
    auto left = free_span_map.find(left_free_span);
    if(left != free_span_map.end())
    {
        // 找到了左侧相邻的 Span
        Span* leftspan = left->second;
       
        // 检查合并后是否超过最大页数限制
        if(span->n + leftspan->n <= NPageNum)
        {
            // 5.1 从 Span_List 中移除左侧 Span
            // 根据页数找到对应的链表并移除
            Span_List[leftspan->n - 1].Erase(leftspan);
            
            // 5.2 从空闲映射表中移除左侧 Span
            UnregisterFreeSpan(leftspan);
            
            // 5.3 合并两个 Span
            // 将左侧 Span 合并到当前 Span 中
            MergeSpan(span, leftspan);
            
            // 5.4 回收左侧 Span 对象
            // 使用对象池删除，避免频繁创建销毁
            pool.Delete(leftspan);
        }
    }

    // 6. 尝试合并右侧相邻的空闲 Span
    // 在 free_span_map 中查找右侧相邻的 Span
    auto right = free_span_map.find(right_free_span);
    if(right != free_span_map.end())
    {
        // 找到了右侧相邻的 Span
        Span* rightspan = right->second;
       
        // 检查合并后是否超过最大页数限制
        if(span->n + rightspan->n <= NPageNum)
        {
            // 6.1 从 Span_List 中移除右侧 Span
            Span_List[rightspan->n - 1].Erase(rightspan);
            
            // 6.2 从空闲映射表中移除右侧 Span
            UnregisterFreeSpan(rightspan);
            
            // 6.3 合并两个 Span
            MergeSpan(span, rightspan);
            
            // 6.4 回收右侧 Span 对象
            pool.Delete(rightspan);
        }
    }
    
    // 7. 将最终处理好的 Span 注册为空闲 Span
    RegisterFreeSpan(span);
    
    // 8. 将 Span 挂入对应的 Span_List
    // 根据页数找到对应的链表头部插入
    Span_List[span->n-1].PushFront(span);
}

/**
 *  从 PageCache 中申请一个大小为 K 页的 Span
 *  K 需要申请的页数
 * return 分配成功的 Span 指针，失败返回 nullptr
 * 
 * 核心功能：
 * 1. 优先在对应页数的链表中查找
 * 2. 如果没有，查找更大的 Span 并分割
 * 3. 如果都没有，向系统申请内存
 * 
 * 关键设计：
 * - 采用"最佳匹配"策略，减少内存浪费
 * - 使用互斥锁保证线程安全
 * - 通过分割复用大 Span，提高内存利用率
 */
Span* PageCache::NewSpan(size_t K)
{
    // 1. 参数合法性检查
    // K 必须在有效范围内：大于 0 且不超过最大页数
    assert(K > 0 && K <= NPageNum);

    // 2. 加锁保护
    // PageCache 是全局共享资源，必须加锁
    std::lock_guard<std::mutex> guard(page_lock);

    Span* ResultSpan = nullptr;  // 用于存储最终分配的 Span

    // 3. 快速分配路径：直接从对应链表获取
    // 检查大小为 K 的 Span 列表是否为空
    if(!Span_List[K-1].Empty())
    {
        // 3.1 从链表头部弹出一个 Span
        ResultSpan = Span_List[K-1].PopFront();
              
        // 3.2 从空闲映射表中移除该 Span
        UnregisterFreeSpan(ResultSpan);

        // 3.3 重置 Span 状态
        ResultSpan->next = nullptr;
        ResultSpan->prev = nullptr;
        ResultSpan->usecount = 0;
        ResultSpan->freelist = nullptr;
        ResultSpan->object_size = 0;
    }
    else
    {
        // 4. 慢速分配路径：查找更大的 Span 并分割
        // 从 K 开始向上查找更大的 Span
        for(size_t i = K; i < NPageNum; ++i)
        {
            // 4.1 找到不为空的大 Span 列表
            if(!Span_List[i].Empty())
            {
                // 4.2 弹出这个大 Span
                Span* BigSpan = Span_List[i].PopFront();
                UnregisterFreeSpan(BigSpan); 
                
                // 4.3 将大 Span 分割成两部分
                // 一部分大小为 K（返回给用户）
                // 另一部分剩余部分重新挂入链表
                ResultSpan = SplitSpan(BigSpan, K);
                
                // 找到合适的 Span 后退出循环
                break;
            }
        }
    }
    
    // 5. 如果还是没有找到，向系统申请内存
    if(ResultSpan == nullptr)
    {
        // 5.1 调用 Allocate 向系统申请内存
        // Allocate 会创建一个管理所有页的 Span
        Span* BigSpan = Allocate();

        // 5.2 如果系统内存不足，返回 nullptr
        if(BigSpan == nullptr)
        {
            return nullptr;
        }

        // 5.3 将新申请的内存分割成两部分
        ResultSpan = SplitSpan(BigSpan, K);
    }

    // 6. 注册新分配的 Span
    // 更新页号到 Span 的映射表
    RegisterSpan(ResultSpan);
    
    // 7. 返回分配结果
    return ResultSpan;
}

   
 /**
 *  将对象地址映射到对应的 Span
 *  obj 对象的内存地址
 *  return 该对象所属的 Span 指针，失败返回 nullptr
 * 
 * 核心功能：
 * 1. 通过地址计算页号
 * 2. 使用基数树快速查找对应的 Span
 * 
 * 关键设计：
 * - 使用位运算快速计算页号
 * - 使用基数树实现 O(1) 时间复杂度的查找
 * - 支持任意地址的快速反向映射
 */
Span* PageCache::MapObjectToSpan(void* obj)
{
    // 1. 处理空指针情况
    // 如果传入的指针为空，直接返回 nullptr
    if(obj == nullptr)
    {
        return nullptr;
    }

    // 2. 计算对象所在的页号
    // 将对象地址右移 PageShift 位，相当于除以 PageSize（PageShift = log2(PageSize)）
    // 例如：PageSize=4KB(2^12)，PageShift=12，obj=0x1000，则 page_id=0x1000 >> 12 = 1
    PAGE_ID page_id = reinterpret_cast<std::size_t>(obj) >> PageShift;

    // 3. 在基数树中查找对应的 Span
    // 使用页号作为 key，快速找到管理该页的 Span
    // 基数树（Radix Tree）是一种高效的字典树实现，适合处理整数键
    return page_radix_tree.GetSpan(page_id);
}

     
  /**
 * 向系统申请内存
 * page_count 需要申请的页数
 * return 分配成功的内存起始地址，失败返回 nullptr
 * 
 * 核心功能：
 * 1. 使用 mmap 系统调用向操作系统申请虚拟内存
 * 2. 申请的内存是可读可写的私有匿名映射
 * 
 * 关键设计：
 * - 使用 mmap 而非 malloc，避免与标准库的内存管理冲突
 * - 申请的内存是虚拟内存，不会立即分配物理页面
 * - 内存按页对齐，便于管理
 */
void* PageCache::SystemAllocate(std::size_t page_count)
{
    // 1. 参数合法性检查
    // 必须申请至少一页内存
    assert(page_count > 0);

    // 2. 使用 mmap 系统调用申请内存
    void* result = mmap(
        nullptr,                               // 1. 起始地址：nullptr 表示让操作系统选择合适的地址
        page_count * PageSize,                 // 2. 大小：页数 × 每页大小
        PROT_READ | PROT_WRITE,                // 3. 保护：可读可写
        MAP_ANONYMOUS | MAP_PRIVATE,           // 4. 标志：匿名映射（无文件关联）和私有映射（写时复制）
        -1,                                   // 5. 文件描述符：匿名映射设为 -1
        0);                                   // 6. 偏移量：匿名映射设为 0

    // 3. 处理 mmap 失败的情况
    // mmap 失败时返回 MAP_FAILED（通常定义为 (void*)-1）
    if(result == MAP_FAILED)
    {
        return nullptr;
    }

    // 4. 返回分配的内存地址
    // 返回的地址是页对齐的，便于后续按页管理
    return result;
}

void PageCache::SystemDeallocate(void* ptr,std::size_t page_count)
{
    assert(ptr != nullptr);
    assert(page_count > 0);

    int ret = munmap(ptr,page_count * PageSize);

    assert(ret == 0);
}

 /**
 * 合并两个相邻的 Span
 * span 第一个 Span 指针
 * other 第二个 Span 指针
 * 
 * 核心功能：
 * 1. 计算两个 Span 中较小的起始页号
 * 2. 将两个 Span 合并成一个更大的 Span
 * 
 * 关键设计：
 * - 合并后使用较小的起始页号作为新 Span 的起始页号
 * - 将两个 Span 的页数相加，得到新 Span 的总页数
 * - 被合并的 Span 会被标记为已合并，不再独立存在
 */
void PageCache::MergeSpan(Span* span, Span* other)
{
    // 1. 参数有效性检查
    // 确保 span 和 other 都不是空指针
    assert(span != nullptr);
    assert(other != nullptr);

    // 2. 计算合并后的起始页号
    // 取两个 Span 中较小的起始页号作为新 Span 的起始页号
    // 这样可以保证合并后的 Span 起始地址是连续的
    PAGE_ID min_id = std::min(span->page_id, other->page_id);
     
    // 3. 更新合并后的 Span 信息
    // 设置新的起始页号
    span->page_id = min_id;
    // 将两个 Span 的页数相加，得到合并后的总页数
    span->n += other->n;

    // 注意：
    // - other 指向的 Span 在合并后不再独立存在
    // - other 指向的内存会被回收（通常由调用者负责）
    // - 合并后的 Span 会保持 span 的其他属性不变
}

 /**
 * 注册一个空闲的 Span
 *  span 要注册的 Span 指针
 * 
 * 核心功能：
 * 1. 在映射表中记录 Span 的起始页
 * 2. 在映射表中记录 Span 的结束页
 */
void PageCache::RegisterFreeSpan(Span* span)
{
    // 1. 注册起始页
    // 将 Span 的起始页号映射到 Span 指针
    // key: span->page_id（起始页号）
    // value: span（Span 指针）
    free_span_map[span->page_id] = span;

    // 2. 注册结束页
    // 将 Span 的结束页号映射到 Span 指针
    // key: span->page_id + span->n - 1（结束页号）
    // value: span（Span 指针）
    free_span_map[span->page_id + span->n - 1] = span;
}

   void PageCache::RegisterSpan(Span* span)
   {
    assert(span != nullptr);
    assert(span->n > 0);

    page_radix_tree.SetSpan(span->page_id,span->n,span);

    }
    void PageCache::UnregisterFreeSpan(Span* span)
{
    free_span_map.erase(span->page_id);
    free_span_map.erase(span->page_id + span->n - 1);
}
     void PageCache::UnregisterSpan(Span* span)
     {
    assert(span != nullptr);
    assert(span->n > 0);

    page_radix_tree.ClearSpan(span->page_id,span->n);
      }

    /**
 * 将一个大 Span 分割成两部分
 * bigSpan 要分割的大 Span
 * K 需要分割的页数
 * return 分割后的大小为 K 的 Span
 * 
 * 核心功能：
 * 1. 如果 bigSpan 大小正好等于 K，直接返回
 * 2. 否则创建新 Span，将 bigSpan 分割成两部分
 * 3. 将剩余部分重新挂入 PageCache
 * 
 * 关键设计：
 * - 使用对象池复用 Span 对象
 * - 保持分割后的 Span 状态一致
 * - 将剩余部分重新注册为空闲 Span
 */
Span* PageCache::SplitSpan(Span* bigSpan, size_t K)
{
    // 情况1：bigSpan 大小正好等于 K
    // 无需分割，直接重置并返回
    if (bigSpan->n == K)
    {
        // 重置 Span 的状态字段
        // 清空链表指针
        bigSpan->next = nullptr;
        bigSpan->prev = nullptr;
        // 重置使用计数
        bigSpan->usecount = 0;
        // 清空自由链表
        bigSpan->freelist = nullptr;
        // 重置对象大小
        bigSpan->object_size = 0;

        // 直接返回原 Span
        return bigSpan;
    }

    // 情况2：bigSpan 大于 K，需要分割
    // 2.1 创建新的 Span 对象
    // 使用对象池分配，避免频繁创建和销毁
    Span* ResultSpan = pool.New();

    // 2.2 初始化新 Span 的属性
    // 设置起始页号与 bigSpan 相同
    ResultSpan->page_id = bigSpan->page_id;
    // 清空链表指针
    ResultSpan->next = nullptr;
    ResultSpan->prev = nullptr;
    // 设置页数为 K
    ResultSpan->n = K;
    // 重置使用计数
    ResultSpan->usecount = 0;
    // 清空自由链表
    ResultSpan->freelist = nullptr;
    // 重置对象大小
    ResultSpan->object_size = 0;

    // 2.3 更新 bigSpan 的属性
    // 更新起始页号：跳过已经分配的 K 页
    bigSpan->page_id += K;
    // 更新剩余页数
    bigSpan->n -= K;
    // 重置 bigSpan 的状态字段
    bigSpan->next = nullptr;
    bigSpan->prev = nullptr;
    bigSpan->usecount = 0;
    bigSpan->freelist = nullptr;
    bigSpan->object_size = 0;

    // 2.4 将剩余部分重新挂入 PageCache
    // 根据 bigSpan 的剩余页数找到对应的链表
    Span_List[bigSpan->n-1].PushFront(bigSpan);
    // 注册为空闲 Span
    RegisterFreeSpan(bigSpan);

    // 2.5 返回分割后的新 Span
    return ResultSpan;
}

/**
 *  从PageCache中分配一个Span
 * 
 *  Span* 返回一个新分配的Span指针，如果分配失败则返回nullptr
 */
    Span* PageCache::Allocate()
{
    // 通过SystemAllocate函数分配NPageNum个页的内存空间
    void* ptr = SystemAllocate(NPageNum);

    // 如果分配失败，返回nullptr
    if(ptr == nullptr)
    {
        return nullptr;
    }

    // 从内存池中创建一个新的Span对象
    Span* span = pool.New();

    // 计算分配的内存起始页号，通过将指针地址右移PageShift位得到
    span->page_id = reinterpret_cast<std::size_t>(ptr) >> PageShift;



    // 设置Span的属性
    span->n = NPageNum;           // 设置Span包含的页数
    span->usecount = 0;           // 初始化使用计数为0
    span->freelist = nullptr;     // 初始化空闲对象列表为空
    span->next = nullptr;         // 初始化下一个Span指针为空
    span->prev = nullptr;         // 初始化前一个Span指针为空
    span->object_size = 0;        // 初始化对象大小为0

    // 返回新创建的Span
    return span;
}
    
    PageCache::PageCache()
    :pool(ObjectPoolSize)
    {

    }
 