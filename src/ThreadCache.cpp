#include"ThreadCache.h"
#include"PageCache.h"
#include"CentralCache.h"
#include<algorithm>
#include<cassert>

thread_local std::unique_ptr<ThreadCache> ThreadCache::pTLSthreadcache=nullptr;   

/**
 * ThreadCache类的析构函数
 * 在线程缓存对象被销毁时，将其中的所有空闲内存块归还到中心缓存
 */
ThreadCache::~ThreadCache()
{
    // 遍历所有空闲链表
     for(size_t index = 0 ; index < NFreelists; ++index)
     {
        // 获取当前索引对应的空闲链表
         FreeList& _freeList = free_Lists[index];
        // 检查当前空闲链表是否为空
         if(!_freeList.empty())
         {
            // 初始化起始和结束指针
             void* start = nullptr;
             void* end = nullptr;
            // 获取需要释放的内存块数量
             size_t Num = _freeList.Size();

            // 从空闲链表中弹出一个范围内的内存块
             _freeList.PopRange(start, end, Num);

            // 将内存块范围归还到中心缓存
             CentralCache::GetInstance().ReleaseListToSpans(start, Num, index);
     }
}
}

// 获取线程本地缓存(ThreadCache)的静态成员函数
// 使用单例模式，确保每个线程只有一个ThreadCache实例
ThreadCache& ThreadCache::GetThreadCache()
{
    // 检查线程本地缓存指针是否为空
    if(pTLSthreadcache==nullptr)
    {
        // 如果为空，则创建一个新的ThreadCache实例
        pTLSthreadcache.reset(new ThreadCache);
    }
    // 返回线程本地缓存的引用
    return *pTLSthreadcache;
}


  /**
 *  线程本地缓存分配函数
 *  bytes 用户申请的字节数
 * return 分配成功的内存块指针，失败返回 nullptr
 */
void* ThreadCache::Allocate(size_t bytes)
{
    void* ptr = nullptr;  // 用于存储最终分配的内存块指针

    // 1. 参数合法性检查
    // 超过 MaxBytes 的请求会被拒绝，避免大对象占用线程本地缓存
    // 申请 0 字节返回 nullptr，符合 C++ 标准行为
    if(bytes > MaxBytes || bytes == 0)
    {
        return nullptr;
    }

    // 2. 规格化处理
    // 将任意大小的申请映射到内存池预设的规格中
    // 例如：申请 1-8 字节都映射为 8 字节，9-16 字节映射为 16 字节
    size_t size = SizeClass::RoundUp(bytes);

    // 3. 计算桶索引
    // 根据规格化后的 size 计算对应的桶索引
    // 同一规格的内存块会挂入同一个自由链表，便于批量管理
    size_t index = SizeClass::index(size);

    // 4. 获取对应的自由链表
    // free_Lists 是一个数组，每个元素是一个 FreeList，存储一种规格的空闲内存块
    FreeList& _freeList = free_Lists[index];

    // 5. 快速分配路径：尝试从本地链表获取
    // 如果当前线程的本地链表不为空，直接 pop 一个内存块
    // 这是无锁操作，性能极高，是线程缓存的核心优势
    if(!_freeList.empty())
    {
        ptr = _freeList.pop();    
    }
    else
    {
        // 6. 慢速分配路径：向 CentralCache 申请
        // 当本地链表为空时，需要向 CentralCache 批量获取内存
        // FetchFromCentralCache 会实现：
        //   - 批量获取内存（减少锁竞争）
        //   - 慢启动算法（避免一次性申请过多）
        //   - 失败重试机制（处理 CentralCache 空的情况）
        ptr = FetchFromCentralCache(index, size);
    }

    return ptr;
}

/**
 * 线程缓存释放内存函数
 *  ptr 要释放的内存指针
 *  bytes 内存大小(字节)
 */
  void ThreadCache::Deallocate(void* ptr,size_t bytes)
{
    // 检查指针是否为空
    if(ptr == nullptr)
    {
        return;
    }

    // 断言检查：字节大小必须大于0
    assert(bytes > 0);
    // 断言检查：字节大小不能超过最大限制
    assert(bytes <= MaxBytes);

    // 对齐内存大小
    size_t size = SizeClass::RoundUp(bytes);

    // 根据大小获取对应的索引
    size_t index = SizeClass::index(size);

    // 获取对应索引的空闲链表
    FreeList& free_list = free_Lists[index];

    // 将内存块添加到空闲链表中
    free_list.push(ptr);

    // 检查空闲链表是否过长
    if(free_list.Size() > free_list.GetMaxSize())
    {
        // 如果过长，则将部分内存块转移到中心缓存
        ListTooLong(index);
    }
}
  
/**
 *    处理线程缓存中某个规格的内存块链表过长的情况
 *    index 自由链表的索引，对应特定规格的内存块 
 * 核心功能：
 * 当某个规格的内存块在 ThreadCache 中积累过多时，将其一半归还给 CentralCache，
 * 实现线程间的内存均衡，避免单个线程缓存膨胀导致其他线程饥饿。
 */
void ThreadCache::ListTooLong(size_t index)
{
    // 定义链表起始和结束指针
    void* start = nullptr;
    void* end = nullptr;
    
    // 1. 计算保留数量：保留当前链表大小的一半
    // 这个策略确保线程缓存不会完全清空，避免频繁向 CentralCache 申请内存
    size_t KeepNum = free_Lists[index].Size() / 2;
    
    // 2. 计算要归还的数量：当前总数减去保留数量
    size_t NumMove = free_Lists[index].Size() - KeepNum;

    // 3. 批量弹出内存块
    // 使用 PopRange 一次性弹出 NumMove 个内存块
    // 相比多次调用 pop()，这种方式效率更高，减少了链表操作次数
    free_Lists[index].PopRange(start, end, NumMove);

    // 4. 归还给 CentralCache
    // 将这一批内存块（从 start 到 end）归还给 CentralCache
    // CentralCache 会将这些内存块重新挂入对应的哈希桶中，供其他线程使用
    CentralCache::GetInstance().ReleaseListToSpans(start, NumMove, index);
    
    return;
}

   /**
 * 从中央缓存(CentralCache)获取一批内存块
 * index  自由链表索引，对应特定规格的内存块
 * size   内存块的实际大小（已对齐）
 * return 分配成功的内存块指针，失败返回 nullptr
 * 
 * 核心功能：
 * 1. 实现慢启动算法：新线程首次申请时只获取少量内存，后续逐渐增加
 * 2. 批量获取：一次性从 CentralCache 获取多个内存块，减少锁竞争
 * 3. 智能缓存：将本次获取的多余内存块存入 ThreadCache，避免下次再申请
 */
void* ThreadCache::FetchFromCentralCache(size_t index, size_t size)
{
    // 1. 计算本次期望获取的内存块数量（慢启动算法）
    // NumMoveSize 会根据内存块大小计算一个基础值
    // 例如：小对象（如 8 字节）可能一次获取 200 个，大对象（如 256KB）可能只获取 2 个
    size_t BatchNum = SizeClass::NumMoveSize(size);
    
    // 2. 应用慢启动上限
    // 确保本次获取数量不超过当前 ThreadCache 的 MaxSize
    // 新线程的 MaxSize 较小，随着使用会逐渐增加
    BatchNum = std::min(BatchNum, free_Lists[index].GetMaxSize());

    // 3. 定义链表起始和结束指针
    void* start = nullptr;
    void* end = nullptr;

    // 4. 从 CentralCache 获取内存块
    // CentralCache 会加锁获取一批内存块，减少锁竞争
    size_t actual_num = CentralCache::GetInstance().FetchRangeObj(start, end, BatchNum, index, size);
    
    // 5. 处理获取失败的情况
    // 如果 CentralCache 也没有可用内存，返回 nullptr
    if(actual_num == 0)
    {
        return nullptr;
    }

    // 6. 更新慢启动上限
    // 如果当前 MaxSize 小于理论最大值，将其加倍（但不超过理论值）
    // 这是慢启动算法的核心：逐步增加缓存上限
    size_t maxSize = free_Lists[index].GetMaxSize();
    size_t limit = SizeClass::NumMoveSize(size);
    if(maxSize < limit)
    {
        // 加倍但不超过 limit，防止一次性增长过多
        free_Lists[index].SetMaxSize(std::min(maxSize * 2, limit));
    }

    // 7. 处理获取结果
    if(actual_num == 1)
    {
        // 如果只获取了一个内存块，直接返回
        // 这种情况较少见，通常发生在内存极度紧张时
        return start;
    }

    // 8. 批量存入 ThreadCache
    // 将本次获取的多余内存块（除了第一个）存入 ThreadCache
    // 这样下次分配时可以直接从本地链表获取，无需再次访问 CentralCache
    void* result = start;           // 第一个内存块作为本次分配结果
    void* next = FreeList::NextObj(start);  // 获取第二个内存块的指针
    
    // 将剩余的内存块（从 next 到 end）批量推入本地链表
    // actual_num-1 是剩余的内存块数量
    free_Lists[index].PushRange(next, end, actual_num - 1);
    
    return result;
}
