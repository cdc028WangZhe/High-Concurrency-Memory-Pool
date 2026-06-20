#include"Common.h"

#include<cassert>

    FreeList::FreeList()
    : head(nullptr)
    , current_size(0)
    , MaxSize(1)
     {

     } 

      void FreeList::push(void* ptr)
      {
            NextObj(ptr) = head;
            head = ptr;
            ++current_size;
            return;
      }
      void* FreeList::pop()
      {
          if(head == nullptr)
          {
               return nullptr;
          }
          void* result = head;
          head = NextObj(head);
          --current_size;
          return result;
      }
    /**
 *  将一段内存块链表批量推入自由链表
 *  start    要推入的内存块链表的起始地址
 *  end      要推入的内存块链表的结束地址
 *  n        要推入的内存块数量
 * 
 * 核心功能：
 * 1. 将给定的内存块链表推入链表头部
 * 2. 维护链表的头指针和大小
 * 3. 保持内存块链表的连续性
 */
void FreeList::PushRange(void* start, void* end, size_t n)
{
    // 1. 参数有效性检查
    // 确保输入参数合法
    assert(start != nullptr);    // 起始地址不能为空
    assert(end != nullptr);      // 结束地址不能为空
    assert(n > 0);              // 必须至少推入一个内存块

    // 2. 连接内存块链表和原链表
    // 将新链表的最后一个内存块的 next 指针指向原链表的头
    // 这样新链表和原链表就连在了一起
    NextObj(end) = head;

    // 3. 更新链表头指针
    // 将链表头指向新推入的内存块链表的起始位置
    head = start;

    // 4. 更新链表大小
    // 增加推入的内存块数量
    current_size += n;

    // 注意：不需要断开新链表内部的连接
    // 因为推入的内存块链表本身就是一个完整的链表
}

     /**
 *  从自由链表中批量弹出指定数量的内存块
 *  start    [out] 弹出的内存块链表的起始地址
 *  end      [out] 弹出的内存块链表的结束地址
 *   n        需要弹出的内存块数量
 * 
 * 核心功能：
 * 1. 从链表头部开始，弹出 n 个连续的内存块
 * 2. 维护链表的头指针和大小
 * 3. 断开弹出的内存块与原链表的连接
 */
void FreeList::PopRange(void*& start, void*& end, size_t n)
{
    // 1. 参数有效性检查
    // 确保链表不为空、请求的数量合法，且链表中有足够的内存块
    assert(head != nullptr);        // 链表不能为空
    assert(n > 0);                 // 必须至少弹出一个内存块
    assert(current_size >= n);      // 链表中必须有足够的内存块

    // 2. 设置起始内存块
    // 将链表头作为弹出的内存块链表的起始
    start = head;

    // 3. 遍历找到第 n 个内存块
    // 初始时 end 就是 start
    end = start;
    // 遍历 n-1 次，找到第 n 个内存块
    for(size_t i = 0; i < n - 1; ++i)
    {
        // 使用嵌入式指针移动到下一个内存块
        end = NextObj(end);
    }

    // 4. 更新链表头指针
    // 将链表头指向第 n+1 个内存块
    head = NextObj(end);

    // 5. 断开弹出的内存块链表
    // 将最后一个弹出的内存块的 next 指针设为 nullptr
    // 这样弹出的内存块形成一个独立的链表
    NextObj(end) = nullptr;

    // 6. 更新链表大小
    // 减少弹出的内存块数量
    current_size -= n;

    return;
}

      bool FreeList::empty() const
      {
        return head == nullptr;
      }
      void*& FreeList::NextObj(void* ptr)
      {
          return *(void**)ptr;
      }
      size_t FreeList::Size() const
      {
    return current_size;
      }

     size_t FreeList::GetMaxSize() const
     {
    return MaxSize;
     }

    void FreeList::SetMaxSize(size_t n)
    {
    MaxSize = n;
    }
 

/**
 *  计算可以移动的块数
 *  size 输入的块大小，必须在1到MaxBytes之间
 * return 返回可以移动的块数，最小为2，最大为512
 */
     size_t SizeClass::NumMoveSize(size_t size)
    {
    // 确保输入的size在有效范围内
         assert(size > 0 && size <= MaxBytes);
         size_t result = 0;
    // 计算MaxBytes除以size的商，作为初始结果
         result = MaxBytes/size;
    // 如果结果为1，则设置为2，确保至少可以移动2个块
         if(result==1)
         {
             result = 2;
         }
    // 如果结果超过512，则限制为512，避免过多的移动操作
         if(result>512)
         {
             result = 512;
         }
         return result;
    }
/**
 * 计算指定大小对象需要移动的页数
 *  size 对象大小，范围在1到MaxBytes之间
 * return 需要移动的页数，最大不超过NPageNum
 */
     size_t SizeClass::NumMovePages(size_t size)
    {
    // 确保size在有效范围内
        assert(size > 0 && size <= MaxBytes);

    // 计算移动大小
         size_t num = NumMoveSize(size);
    // 计算总字节数
         size_t total_bytes = size * num;

    // 计算需要多少页，向上取整
         size_t result = (total_bytes + PageSize - 1) / PageSize;
         
    // 确保页数不超过最大值NPageNum
         if(result > NPageNum)
         {
             result = NPageNum;
         }
         return result;
    }
     /**
 * 将申请的字节数向上取整到最近的规格大小
 * bytes 用户申请的字节数
 * return 对齐后的字节数
 * 
 * 核心功能：
 * 1. 根据字节大小范围选择不同的对齐粒度
 * 2. 使用 _RoundUp 实现具体的向上取整
 * 
 */
size_t SizeClass::RoundUp(size_t bytes)
{
    size_t result = 0;  // 用于存储对齐后的结果

    // 1. 小对象对齐（1-128字节）：8字节对齐
    // 特点：内碎片率 ≤ 1/8，桶数量适中
    if(bytes <= 128)
    {
        result = _RoundUp(bytes, 8);
    }
    // 2. 中小对象对齐（129-1024字节）：16字节对齐
    // 特点：内碎片率 ≤ 1/16，桶数量适中
    else if(bytes <= 1024)
    {
        result = _RoundUp(bytes, 16);
    }
    // 3. 中等对象对齐（1KB-8KB）：128字节对齐
    // 特点：内碎片率 ≤ 1/128，桶数量减少
    else if(bytes <= 8 * 1024)
    {
        result = _RoundUp(bytes, 128);
    }
    // 4. 大对象对齐（8KB-64KB）：1KB对齐
    // 特点：内碎片率 ≤ 1/1024，桶数量大幅减少
    else if(bytes <= 64 * 1024)
    {
        result = _RoundUp(bytes, 1024);
    }
    // 5. 超大对象对齐（64KB-256KB）：8KB对齐
    // 特点：内碎片率 ≤ 1/2048，桶数量最少
    else if(bytes <= 256 * 1024)
    {
        result = _RoundUp(bytes, 8 * 1024);
    }

    // 返回对齐后的结果
    return result;
}

       /*
     [1,        128]       对齐数 8       —— 16 个桶
     [128+1,    1024]      对齐数 16      —— 56 个桶
     [1024+1,   8*1024]    对齐数 128     —— 56 个桶
     [8*1024+1, 64*1024]   对齐数 1024    —— 56 个桶
     [64*1024+1,256*1024]  对齐数 8*1024  —— 24 个桶
    */
   /**
 *  计算内存规格对应的桶索引
 *  size 已对齐的内存大小
 * return 对应的桶索引
 * 
 * 核心功能：
 * 1. 根据内存大小范围选择对应的计算方式
 * 2. 使用 _index 计算区间内的偏移量
 * 3. 通过累加前面区间的数量得到全局索引
 */
size_t SizeClass::index(size_t size)
{
    // 1. 参数有效性检查
    // 确保大小在有效范围内
    assert(size > 0 && size <= MaxBytes);        // 大小必须在有效范围内
    assert(size == RoundUp(size));               // 确保大小已经是对齐后的值

    // 2. 定义每个区间的桶数量
    // group[0]: 0-128字节区间的桶数
    // group[1]: 128-1024字节区间的桶数
    // group[2]: 1KB-8KB区间的桶数
    // group[3]: 8KB-64KB区间的桶数
    static int group[] = {16, 56, 56, 56};

    size_t index = 0;  // 用于存储计算得到的索引

    // 3. 根据大小范围计算索引
    // 3.1 小对象（1-128字节）
    // 使用 3 位对齐（8字节对齐）
    if(size <= 128)
    {
        index = _index(size, 3);
    }
    // 3.2 中小对象（129-1024字节）
    // 使用 4 位对齐（16字节对齐）
    else if(size <= 1024)
    {
        // 计算区间内的偏移量
        index = _index(size - 128, 4);
        // 加上前面的区间桶数
        index += group[0];
    }
    // 3.3 中等对象（1KB-8KB）
    // 使用 7 位对齐（128字节对齐）
    else if(size <= 8 * 1024)
    {
        // 计算区间内的偏移量
        index = _index(size - 1024, 7);
        // 加上前面的区间桶数
        index += group[0] + group[1];
    }
    // 3.4 大对象（8KB-64KB）
    // 使用 10 位对齐（1024字节对齐）
    else if(size <= 64 * 1024)
    {
        // 计算区间内的偏移量
        index = _index(size - 8 * 1024, 10);
        // 加上前面的区间桶数
        index += group[0] + group[1] + group[2];
    }
    // 3.5 超大对象（64KB-256KB）
    // 使用 13 位对齐（8KB对齐）
    else if(size <= 256 * 1024)
    {
        // 计算区间内的偏移量
        index = _index(size - 64 * 1024, 13);
        // 加上前面的区间桶数
        index += group[0] + group[1] + group[2] + group[3];
    }

    // 返回计算得到的索引
    return index;
}

    /**
 * 根据桶索引反推对应的内存规格大小
 * index 桶索引
 * return 对应的内存规格大小
 * 
 * 核心功能：
 * 1. 根据索引确定所在的区间
 * 2. 计算区间内的偏移量
 * 3. 加上区间起始值得到实际大小
 */
size_t SizeClass::Size(size_t index)
{
    // 定义每个区间的桶数量
    static int group[] = {16, 56, 56, 56};
    
    size_t size = 0;
    size_t base = 0;
    size_t shift = 0;

    // 1. 小对象区间（0-15）
    if(index < group[0])
    {
        base = 0;
        shift = 3;
    }
    // 2. 中小对象区间（16-71）
    else if(index < group[0] + group[1])
    {
        base = 128;
        shift = 4;
        index -= group[0];
    }
    // 3. 中等对象区间（72-127）
    else if(index < group[0] + group[1] + group[2])
    {
        base = 1024;
        shift = 7;
        index -= group[0] + group[1];
    }
    // 4. 大对象区间（128-183）
    else if(index < group[0] + group[1] + group[2] + group[3])
    {
        base = 8 * 1024;
        shift = 10;
        index -= group[0] + group[1] + group[2];
    }
    // 5. 超大对象区间（184-199）
    else
    {
        base = 64 * 1024;
        shift = 13;
        index -= group[0] + group[1] + group[2] + group[3];
    }

    // 3. 计算实际大小
    size = base + (index << shift);

    return size;
}

     size_t SizeClass::_RoundUp(size_t bytes,size_t align)
    {
        return (bytes+align-1)&~(align-1);
    }
     size_t SizeClass::_index(size_t size,size_t align_shift)
    {
        return (size>>align_shift)-1;
    }



    Span::Span()
    : next(nullptr)
    , prev(nullptr)
    , usecount(0)
    , object_size(0)
    , freelist(nullptr)
    , page_id(0)
    , n(0)
    {
        
    }


    SpanLists::SpanLists()
    {
       head.next = &head;
       head.prev = &head;
    }
    bool SpanLists::Empty()
    {
      return head.next == &head;
    }
    Span* SpanLists::PopFront()
    {
        if(head.next == &head)
        {
            return nullptr;
        }
        Span* result = head.next;

        head.next = head.next->next;
        head.next->prev = &head;
        
        result->next = nullptr;
        result->prev = nullptr;

        return result;
    }

    void SpanLists::PushFront(Span* span)
    {
      span->next = head.next;
      span->prev = &head;
      head.next = span;
      span->next->prev = span;

    }

    void SpanLists::Erase(Span* span)
    {
    assert(span != nullptr);
    assert(span->prev != nullptr);
    assert(span->next != nullptr);


    span->prev->next = span->next;
    span->next->prev = span->prev;
    span->next = nullptr;
    span->prev = nullptr;
    }

    Span* SpanLists::Begin()
    {
      return head.next;
    }
    Span* SpanLists::End()
    {
      return &head;
    }
    std::mutex& SpanLists::GetMutex()
    {
      return lock;
    }
