#pragma once

#include"Common.h"

#include <cstddef>

// 中央缓存类，用于管理内存分配和回收
class CentralCache
{
   public:
   // 获取CentralCache的单例实例
   static CentralCache& GetInstance();
 
   // 将内存块列表释放回对应的Span中
   // 参数:
   //   start: 内存块列表的起始地址
   //   num_move: 需要移动的内存块数量
   //   index: 对应的Span列表索引
   void ReleaseListToSpans(void* start,size_t num_move,size_t index);
   

   size_t FetchRangeObj(void*& start,void*& end,size_t BatchNum,size_t index,size_t size);
   
   // 禁用拷贝构造函数
   CentralCache(const CentralCache&) = delete;
   // 禁用拷贝赋值运算符
   CentralCache& operator=(const CentralCache&) = delete;

   // 禁用移动构造函数
   CentralCache(CentralCache&&) = delete;
   // 禁用移动赋值运算符
   CentralCache& operator=(CentralCache&&) = delete;
   
   private:
   // 私有构造函数，确保单例模式
   CentralCache() = default;

   // 从 PageCache 获取新的 Span
   Span* FetchSpanFromPageCache(SpanLists& span_list,size_t size);
  
   private:

   // Span 列表数组，每个元素管理一种规格的内存块
    SpanLists Span_Lists[NFreelists];  
};