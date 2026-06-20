#pragma once

#include <cstddef>
#include <new>
#include <utility>

    class Concurrent_Memory_Pool
    {
    public:

    template<typename T, typename... Args>
   static T* ConcurrentNew(Args&&... args)
{
    // 1. 并发安全地分配内存
    // 调用并发分配器分配 sizeof(T) 大小的原始内存块，返回指向该内存的 void* 指针
    void* ptr = ConcurrentAllocate(sizeof(T));

    // 2. 内存分配失败处理
    // 如果分配器无法提供所需内存，抛出 std::bad_alloc 异常，符合 C++ 标准的 new 失败行为
    if(ptr == nullptr)
    {
        throw std::bad_alloc();
    }
    
    // 3. 异常安全机制
    // 使用 try-catch 块确保对象构造失败时，已分配的内存能被正确回收，防止内存泄漏
    try
    {
        // 4. 定位 new (Placement new)
        // 在 ptr 指向的原始内存上调用 T 的构造函数。
        // 使用 ::new 确保调用的是全局的定位 new 操作符，避免被类成员重载的 new 干扰。
        // std::forward<Args>(args)... 实现了完美转发，保持了传入参数的左值/右值属性，
        // 确保调用最匹配的 T 构造函数。
        return ::new (ptr) T(std::forward<Args>(args)...);
    }
    catch (...)
    {
        // 5. 构造失败回滚
        // 如果 T 的构造函数抛出异常，进入此分支。
        // 必须将之前 ConcurrentAllocate 分配的内存归还，否则会造成死锁或内存泄漏。
        ConcurrentDeallocate(ptr, sizeof(T));
        
        // 6. 异常重新抛出
        // 使用 throw; （而不是 throw e;）重新抛出捕获的原始异常，
        // 让调用者知道对象构造失败，并保留完整的异常调用栈。
        throw;
    }
}
 
    
  template<typename T>
/**
 * 并发删除函数，用于在多线程环境下安全地删除对象
 * ptr 指向要删除对象的指针
 * T 要删除对象的类型
 */
static void ConcurrentDelete(T* ptr)
{
    // 检查指针是否为空，如果是空指针则直接返回
    if(ptr == nullptr)
    {
        return;
    }

    // 显式调用对象的析构函数
    ptr->~T();

    // 调用并发释放函数，释放对象所占的内存
    // 注意这里传递了对象的大小信息
    ConcurrentDeallocate(ptr,sizeof(T));
}
    private:

   static void* ConcurrentAllocate(size_t size);
   static void ConcurrentDeallocate(void* ptr,size_t bytes);
};
