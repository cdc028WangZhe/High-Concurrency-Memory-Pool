#pragma once

#include "Common.h"

#include <cstddef>
#include <memory>

/**
 * 线程缓存类，用于管理线程私有的内存分配
 * 
 * 该类实现了每个线程独立的内存缓存，用于提高内存分配的效率
 */
class ThreadCache
{
public:
   // 析构函数，释放线程缓存资源
   ~ThreadCache();

   // 获取当前线程的ThreadCache实例（单例模式）
  static ThreadCache& GetThreadCache();

   // 分配指定大小的内存块
  void* Allocate(size_t bytes);
   // 释放指定大小的内存块
  void Deallocate(void* ptr,size_t bytes);

   // 禁用拷贝构造函数
   ThreadCache(const ThreadCache&) = delete;
   // 禁用拷贝赋值运算符
   ThreadCache& operator=(const ThreadCache&) = delete;

   // 禁用移动构造函数
   ThreadCache(ThreadCache&&) = delete;
   // 禁用移动赋值运算符
   ThreadCache& operator=(ThreadCache&&) = delete; 
   
   private:
   // 私有构造函数，确保单例模式
   ThreadCache()=default;

   // 当某个大小的空闲链表过长时，将多余的内存块归还到中央缓存
   void ListTooLong(size_t index);
   
   // 从中央缓存获取内存块
   void* FetchFromCentralCache(size_t index,size_t size);

   private:

   // 空闲链表数组，用于管理不同大小的内存块
   FreeList free_Lists[NFreelists];

   // 线程局部存储的ThreadCache实例指针
   static thread_local std::unique_ptr<ThreadCache> pTLSthreadcache;     
};


