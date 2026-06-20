#include "CentralCache.h"
#include "PageCache.h"

#include <cassert>
#include <mutex>

    CentralCache& CentralCache::GetInstance()
   {
      static CentralCache instance;
      return instance;
   }
  
  /**
 * 将内存块列表释放回对应的 Span 中
 *  start    内存块列表的起始地址
 *  num_move 需要移动的内存块数量
 *  index    对应的 Span 列表索引
 * 
 * 核心功能：
 * 1. 遍历内存块列表，逐个挂回对应的 Span
 * 2. 更新 Span 的使用计数和自由链表
 * 3. 当 Span 完全空闲时，将其回收到 PageCache
 * 
 * 关键设计：
 * - 使用互斥锁保证线程安全
 * - 维护 Span 的使用计数
 * - 实现内存的批量回收
 */
void CentralCache::ReleaseListToSpans(void* start, size_t num_move, size_t index)
{
    // 1. 参数有效性检查
    // 确保输入参数合法
    assert(start != nullptr);          // 内存块列表不能为空
    assert(num_move > 0);             // 必须释放至少一个内存块
    assert(index < NFreelists);       // 确保索引在有效范围内

    // 2. 获取对应的 Span 列表
    // 根据索引找到管理该规格内存块的 Span 列表
    SpanLists& span_list = Span_Lists[index];

    // 3. 加锁保护
    // CentralCache 是全局共享资源，必须加锁
    std::lock_guard<std::mutex> lock(span_list.GetMutex());

    // 4. 遍历内存块列表，逐个处理
    void* cur = start;  // 当前处理的内存块

    for(size_t i = 0; i < num_move; ++i)
    {
        // 4.1 参数检查
        assert(cur != nullptr);  // 确保当前内存块有效

        // 4.2 获取下一个内存块的指针
        // 使用嵌入式指针获取链表中的下一个节点
        void* next = FreeList::NextObj(cur);

        // 4.3 找到内存块所属的 Span
        // 通过 PageCache 的映射表快速查找
        Span* span = PageCache::GetInstance().MapObjectToSpan(cur);

        // 4.4 参数检查
        assert(span != nullptr);        // 必须找到对应的 Span
        assert(span->usecount > 0);    // 使用计数必须大于 0

        // 4.5 将内存块挂回 Span 的自由链表
        // 将当前内存块插入到 Span 的自由链表头部
        FreeList::NextObj(cur) = span->freelist;
        span->freelist = cur;

        // 4.6 更新 Span 的使用计数
        // 每释放一个内存块，计数减 1
        --span->usecount;

        // 4.7 检查 Span 是否完全空闲
        if(span->usecount == 0)
        {
            // 4.7.1 从 Span 列表中移除该 Span
            span_list.Erase(span);

            // 4.7.2 将 Span 回收到 PageCache
            // PageCache 会尝试合并相邻的空闲 Span
            PageCache::GetInstance().ReleaseSpanToPageCache(span);
        }

        // 4.8 移动到下一个内存块
        cur = next;
    }

    // 5. 检查链表完整性
    // 确保处理了所有内存块
    assert(cur == nullptr);
}

   /**
 * 从 CentralCache 批量获取内存块
 *  start    [out] 获取的内存块列表的起始地址
 *  end      [out] 获取的内存块列表的结束地址
 *  BatchNum 期望获取的内存块数量
 *  index    对应的 Span 列表索引
 *  size     每个内存块的大小
 * return 实际获取的内存块数量
 * 
 * 核心功能：
 * 1. 从 CentralCache 的 Span 列表中获取内存块
 * 2. 如果当前 Span 空闲，向 PageCache 申请新的 Span
 * 3. 实现批量获取，减少锁竞争
 * 4. 更新 Span 的使用计数
 */
size_t CentralCache::FetchRangeObj(void*& start, void*& end, size_t BatchNum, size_t index, size_t size)
{
    // 1. 初始化输出参数
    // start 和 end 用于返回获取的内存块列表
    start = nullptr;
    end = nullptr;

    // 2. 获取对应的 Span 列表
    // 根据索引找到管理该规格内存块的 Span 列表
    SpanLists& span_list = Span_Lists[index];

    // 3. 加锁保护
    // CentralCache 是全局共享资源，必须加锁
    std::lock_guard<std::mutex> lock(span_list.GetMutex());

    // 4. 查找合适的 Span
    Span* cur = nullptr;  // 用于存储当前找到的 Span

    // 4.1 如果 Span 列表为空，向 PageCache 申请
    if(span_list.Empty())
    {
        // 从 PageCache 获取新的 Span
        cur = FetchSpanFromPageCache(span_list, size);
    }
    else
    {
        // 4.2 遍历 Span 列表，寻找有空闲内存块的 Span
        cur = span_list.Begin();
        while(cur != span_list.End())
        {
            // 找到有空闲内存块的 Span
            if(cur->freelist != nullptr)
            {
                break;
            }
            // 继续查找下一个 Span
            cur = cur->next;
        }

        // 4.3 如果所有 Span 都没有空闲内存块，向 PageCache 申请
        if(cur == span_list.End())
        {
            cur = FetchSpanFromPageCache(span_list, size);
        }
    }

    // 5. 检查是否成功获取 Span
    // 如果没有获取到 Span 或者 Span 中没有空闲内存块，返回 0
    if(cur == nullptr || cur->freelist == nullptr)
    {
        return 0;
    }

    // 6. 批量获取内存块
    size_t actual_num = 1;  // 实际获取的内存块数量
    start = cur->freelist;  // 设置起始内存块
    end = start;           // 初始时结束内存块就是起始内存块

    // 6.1 循环获取内存块，直到达到 BatchNum 或链表结束
    while(actual_num < BatchNum && FreeList::NextObj(end) != nullptr)
    {
        end = FreeList::NextObj(end);  // 移动到下一个内存块
        ++actual_num;                 // 增加计数
    }

    // 7. 更新 Span 的状态
    // 7.1 更新自由链表
    // 将未获取的内存块重新挂回 Span 的自由链表
    void* next = FreeList::NextObj(end);
    cur->freelist = next;
    // 断开获取的内存块链表
    FreeList::NextObj(end) = nullptr;

    // 7.2 更新使用计数
    // 每获取一个内存块，计数加 1
    cur->usecount += actual_num;

    // 8. 返回实际获取的内存块数量
    return actual_num;
}

  /**
 * 从 PageCache 获取新的 Span 并初始化
 *  span_list 要填充的 Span 列表
 * size      需要的内存块大小
 * return 新获取的 Span 指针，失败返回 nullptr
 * 
 * 核心功能：
 * 1. 计算需要的页数
 * 2. 从 PageCache 获取新的 Span
 * 3. 将 Span 切分成小块内存
 * 4. 初始化内存块的自由链表
 * 5. 将 Span 挂入对应的 Span 列表
 */
Span* CentralCache::FetchSpanFromPageCache(SpanLists& span_list, size_t size)
{
    // 1. 计算需要的页数
    // NumMovePages 会根据内存块大小计算需要的页数
    // 这个值考虑了内存对齐和批量获取的效率
    size_t n = SizeClass::NumMovePages(size);

    // 2. 从 PageCache 获取新的 Span
    // 调用 PageCache 的单例实例获取指定页数的 Span
    Span* span = PageCache::GetInstance().NewSpan(n);

    // 3. 检查是否获取成功
    // 如果 PageCache 也没有足够的内存，返回 nullptr
    if(span == nullptr)
    {
        return nullptr;
    }

    // 4. 计算相关信息
    // 4.1 计算 Span 的总字节数
    size_t span_bytes = span->n * PageSize;
    // 4.2 计算可以容纳的内存块数量
    size_t object_count = span_bytes / size;

    // 5. 获取 Span 的起始地址
    // 将页号转换为实际的内存地址
    char* start = reinterpret_cast<char*>(span->page_id << PageShift);

    // 6. 初始化 Span 的状态
    // 6.1 设置内存块大小
    span->object_size = size;
    // 6.2 重置使用计数
    span->usecount = 0;

    // 7. 初始化自由链表
    // 7.1 设置链表头为起始地址
    span->freelist = start;
    // 7.2 初始化当前指针
    char* cur = start;

    // 8. 构建内存块链表
    // 将 Span 切分成多个内存块，并用嵌入式指针连接
    for(size_t i = 0; i < object_count - 1; ++i)
    {
        // 8.1 计算下一个内存块的地址
        char* next = cur + size;
        // 8.2 将当前内存块的 next 指针指向下一个内存块
        FreeList::NextObj(cur) = next;
        // 8.3 移动到下一个内存块
        cur = next;
    }
    
    // 9. 设置链表尾
    // 最后一个内存块的 next 指针设为 nullptr
    FreeList::NextObj(cur) = nullptr;

    // 10. 将 Span 挂入对应的 Span 列表
    // 使用头插法将 Span 加入到 Span 列表
    span_list.PushFront(span);

    // 11. 返回初始化完成的 Span
    return span;
}
