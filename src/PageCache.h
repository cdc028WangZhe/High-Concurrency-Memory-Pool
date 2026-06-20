#pragma once

#include "Common.h"
#include "ObjectPool.hpp"
#include"PageRadixTree.h"

#include <cstddef>
#include <unordered_map>

class PageCache
{
    public:
    // 使用 size_t 作为页ID的类型定义
    using PAGE_ID = size_t;
    // 单例模式获取 PageCache 实例
    static PageCache& GetInstance();

    // 将释放的 Span 回收到 PageCache 中
    void ReleaseSpanToPageCache(Span* span);

    // 从 PageCache 中申请一个大小为 K 页的 Span
    Span* NewSpan(size_t K);
   
    // 将对象地址映射到对应的 Span
    Span* MapObjectToSpan(void* obj);

    // 向系统申请内存
    void* SystemAllocate(std::size_t page_count);

    // 向系统释放内存
    void SystemDeallocate(void* ptr,std::size_t page_count);
 
    // 禁用拷贝构造函数
    PageCache(const PageCache&) = delete;
    // 禁用拷贝赋值运算符
    PageCache& operator=(const PageCache&) = delete;
    
    // 禁用移动构造函数
    PageCache(PageCache&&) = delete;
    // 禁用移动赋值运算符
    PageCache& operator=(PageCache&&) = delete;
    
    private:
    // 合并两个相邻的 Span
    void MergeSpan(Span* span, Span* other);

    // 注册一个空闲的 Span
    void RegisterFreeSpan(Span* span);

    // 注册一个 Span
    void RegisterSpan(Span* span);
   
    // 注销一个空闲的 Span
    void UnregisterFreeSpan(Span* span);

    // 注销一个 Span
    void UnregisterSpan(Span* span);

    // 分割一个大的 Span，返回分割后的大小为 K 的 Span
    Span* SplitSpan(Span* bigSpan, size_t K);
    
    //从 ObjectPool 中分配一个 Span 对象  
    Span* Allocate();
  
    PageCache();

    private:
    std::mutex page_lock;        // 保护 PageCache 内部数据的互斥锁

    SpanLists Span_List[NPageNum]; // 数组，每个元素是一个 Span 列表，管理不同页数的 Span
    ObjectPool<Span> pool;        // Span 对象的对象池，避免频繁创建和销毁

    PageRadixTree page_radix_tree; // 页级基数树，用于快速查找页对应的 Span
    std::unordered_map<PAGE_ID, Span*> free_span_map; // 空闲 Span 的映射表，便于快速查找
};