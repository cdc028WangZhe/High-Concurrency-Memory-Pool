#pragma once 

#include <cstddef> 
#include <mutex>

inline constexpr std::size_t NFreelists = 208; 
inline constexpr std::size_t MaxBytes = 256 * 1024; 
inline constexpr std::size_t NPageNum = 128; 
inline constexpr std::size_t PageShift = 12; 
inline constexpr std::size_t PageSize = std::size_t{1} << PageShift; 
inline constexpr std::size_t ObjectPoolSize = 1000;
inline constexpr std::size_t MaxPageBytes = NPageNum * PageSize;

class FreeList
{
public:
    
    /**
     * 构造函数，初始化自由链表
     */
    FreeList();
 
    /**
     * 从链表头部弹出一个内存块
     * return 返回弹出的内存块指针
     */
    void* pop();

    /**
     *  将一个内存块推入链表头部
     *  ptr 要推入的内存块指针
     */
    void push(void* ptr);

    /**
     *  批量将内存块推入链表
     *  start 这一批内存块的起始指针
     *  end   这一批内存块的末尾指针
     *  n     这一批内存块的数量
     * 用途：当 CentralCache 归还一批内存块，或 ThreadCache 批量释放时使用，
     * 减少频繁操作链表头指针带来的开销。
     */
    void PushRange(void* start, void* end, size_t n);

    /**
     * 批量从链表中弹出内存块
     *  start [out] 弹出的这批内存块的起始指针
     *  end   [out] 弹出的这批内存块的末尾指针
     *  n     期望弹出的内存块数量
     * 用途：当 ThreadCache 向 CentralCache 申请一批内存块时使用，
     * 实现了一次性获取多个内存块，减少锁竞争频率。
     */
    void PopRange(void*& start, void*& end, size_t n);
 
    /**
     * 判断自由链表是否为空
     * return 为空返回 true，否则返回 false
     */
    bool empty() const;

    /**
     *  获取内存块中存储的下一个节点的指针（静态方法）
     *  ptr 当前内存块的指针
     * return 返回下一个内存块指针的引用
     * 核心设计：利用内存块自身的前4/8字节作为指针域（NextObj），
     */
    static void*& NextObj(void* ptr);

    /**
     * 获取当前链表中挂载的内存块数量
     * return 内存块数量
     */
    size_t Size() const;

    /**
     * @brief 获取当前自由链表允许的最大缓存数量（慢启动上限）
     * return最大缓存数量
     */
    size_t GetMaxSize() const;

    /**
     *  设置当前自由链表允许的最大缓存数量
     *  n 新的最大缓存数量
     * 用途：配合内存池的"慢启动算法"（Slow Start）。
     * 刚开始 MaxSize 较小，每次申请/释放后逐渐增加 MaxSize，
     * 防止线程一次性缓存过多内存导致其他线程饥饿或内存浪费。
     */
    void SetMaxSize(size_t n);

private:
    void* head;         // 链表头指针，指向第一个空闲内存块
    size_t current_size;// 当前链表中实际挂载的空闲内存块数量
    size_t MaxSize;     // 当前规格链表允许缓存的最大数量阈值（慢启动上限）
};


class SizeClass
{
public:
    // 计算一次批量移动内存块的数量
    static size_t NumMoveSize(size_t size);

    // 计算一次批量移动的内存块对应的页数
    static size_t NumMovePages(size_t size);
  
    // 对外接口：将申请的字节数向上取整到最近的对齐大小
    static size_t RoundUp(size_t bytes);
  
    // 对外接口：计算某个大小对应的自由链表桶索引
    static size_t index(size_t size);
   
    // 对外接口：根据桶索引反推该桶对应的对齐大小
    static size_t Size(size_t index);

private:
    // 内部实现：带对齐参数的向上取整实现
    // 参数 bytes: 待对齐的字节数
    // 参数 align: 对齐数（如 8, 16, 128 等，不同大小的对象对齐数可能不同以减少内碎片）
    static size_t _RoundUp(size_t bytes, size_t align);

    // 内部实现：带对齐移位参数的索引计算实现
    // 参数 size: 待计算的字节数
    // 参数 align_shift: 对齐数的位移值（例如对齐数是 8，则 shift 为 3，因为 2^3 = 8）
    static size_t _index(size_t size, size_t align_shift);
};


// Span类，用于管理内存页
class Span
{
   public:
    
   // 使用类型别名，将size_t定义为PAGE_ID，用于表示页ID
   using PAGE_ID = size_t;
    
    // Span类的构造函数，用于初始化Span对象
    Span();

  public:

    // 指向下一个Span的指针，用于构建双向链表
    Span* next;
    // 指向前一个Span的指针，用于构建双向链表
    Span* prev;
    // 使用计数，记录当前Span被引用的次数，用于内存管理
    size_t usecount;
    // 对象大小，表示Span中每个对象的大小
    size_t object_size;
    // 空闲对象链表，指向Span中可用的内存块
    void* freelist;
    // 页ID，标识Span对应的物理内存页
    PAGE_ID page_id;
    // 页数，表示Span包含的内存页数量
    size_t n;
};
/**
 *  SpanLists 类，用于管理内存分配中的Span链表
 */
class SpanLists
{
   public:
    /**
     *  构造函数，初始化Span链表
     */
    SpanLists();

    /**
     *  判断链表是否为空
     *  如果链表为空返回true，否则返回false
     */
    bool Empty();
  
    /**
     *  从链表头部弹出一个Span
     *  返回链表头部的Span指针
     */
    Span* PopFront();
 
    /**
     *  将一个Span添加到链表头部
     *  span 要添加的Span指针
     */
    void PushFront(Span* span);
 
    /**
     *  从链表中删除指定的Span
     *  span 要删除的Span指针
     */
    void Erase(Span* span);
   
    /**
     *  获取链表头部的Span指针
     *  返回链表头部的Span指针
     */
    Span* Begin();

    /**
     *  获取链表尾部的Span指针（通常用于遍历结束判断）
     *  返回链表尾部的Span指针
     */
    Span* End();
  
    /**
     *  获取链表的互斥锁
     *  返回链表互斥锁的引用
     */
    std::mutex& GetMutex();
  private:

    /**
     *  链表头节点，不存储实际数据，仅作为链表起点
     */
    Span head;
    /**
     *  互斥锁，用于保护链表操作的线程安全
     */
    std::mutex lock;
};