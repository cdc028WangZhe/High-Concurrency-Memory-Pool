#pragma once

#include <cstdlib>
#include <stdexcept>
#include <new>
#include <algorithm>

template<typename T>
class ObjectPool
{
private:
    struct FreeNode
    {
        FreeNode* next;
    };
    struct Block
    {
        Block* next;
    };
public:

/**
 *  对象池的构造函数，初始化对象池并分配内存块
 *  _poolSize 对象池的大小，即要创建的对象数量
 */
    ObjectPool(size_t _poolSize)
        : slotSize(0)              // 每个槽位的大小，初始为0
        , BlockHead(nullptr)       // 指向内存块链表的头节点，初始为空
        , start(nullptr)           // 当前内存块的起始位置，初始为空
        , cur(nullptr)            // 当前可用的内存位置，初始为空
        , end(nullptr)            // 当前内存块的结束位置，初始为空
        , poolsize(_poolSize)     // 对象池的大小，由参数初始化
        , freeListHead(nullptr)   // 空闲对象链表的头指针，初始为空
    {
    // 检查对象池大小是否有效
        if (poolsize == 0)
        {
            throw std::invalid_argument("Pool size must be greater than 0");
        }

        if (poolsize > 1000000)
        {
            throw std::invalid_argument("Pool size is too large");
        }

    // 计算槽位大小，考虑对齐要求
    // rawSize是T、FreeNode和Block三种类型中最大的size
    // alignment是三种类型中最大的对齐要求
    // slotSize是对齐后的实际槽位大小
        size_t rawSize = std::max(std::max(sizeof(T), sizeof(FreeNode)), sizeof(Block));
        size_t alignment = std::max(std::max(alignof(T), alignof(FreeNode)), alignof(Block));
        slotSize = align_up(rawSize, alignment);
    // 添加第一个内存块
        AddBlock();
    }

    // 析构函数：释放对象池中所有分配的内存块
    ~ObjectPool()
    {
        // 遍历并释放所有内存块
         while(BlockHead != nullptr)
         {
            // 保存下一个内存块的指针，防止当前块被释放后无法访问后续块
             Block* next = BlockHead->next;
            // 释放当前内存块
             std::free(BlockHead);
            // 移动到下一个内存块
             BlockHead = next;
         }
    }

    ObjectPool(const ObjectPool&) = delete;
    ObjectPool& operator=(const ObjectPool&) = delete;

   /**
 * 从对象池中分配一个新对象
 * return 指向新构造对象的指针
 * 
 * 核心功能：
 * 1. 优先从空闲链表分配（最快路径）
 * 2. 如果空闲链表为空，从当前内存块分配
 * 3. 如果当前内存块已用完，申请新的内存块
 * 4. 在分配的内存上构造对象
 * 
 * 关键设计：
 * - 使用空闲链表复用已释放的对象内存
 * - 批量预分配内存块减少系统调用
 * - 使用定位 new 构造对象
 */
T* New()
{
    void* memory = nullptr;  // 用于存储分配的内存地址

    // 1. 快速路径：从空闲链表分配
    // 如果有空闲对象，直接从链表头部取出
    if (freeListHead != nullptr)
    {
        // 1.1 取出链表头部的内存块
        memory = freeListHead;
        // 1.2 更新链表头指向下一个内存块
        freeListHead = freeListHead->next;
    }
    else
    {
        // 2. 慢速路径：从当前内存块分配
        // 2.1 检查当前内存块是否已用完
        if (cur == end)
        {
            // 2.1.1 当前内存块已用完，申请新的内存块
            AddBlock();
        }

        // 2.2 从当前内存块中分配空间
        memory = cur;
        // 2.3 更新当前指针，指向下一个可用位置
        cur += slotSize;
    }

    // 3. 在分配的内存上构造对象
    // 使用定位 new，在指定的内存地址上构造 T 类型的对象
    // 这避免了额外的内存分配，直接在预分配的内存上构造
    return new (memory) T();
}


   /**
 *  释放一个对象回对象池
 *  obj 要释放的对象指针
 * 
 * 核心功能：
 * 1. 调用对象的析构函数
 * 2. 将释放的内存块转换为空闲节点
 * 3. 将空闲节点添加到空闲链表头部
 * 
 * 关键设计：
 * - 手动调用析构函数，避免 delete 操作
 * - 使用 reinterpret_cast 转换内存块用途
 * - 采用头插法维护空闲链表
 */
void Delete(T* obj)
{
    // 1. 空指针检查
    // 如果传入的指针为空，直接返回
    if (obj == nullptr)
    {
        return;
    }

    // 2. 显式调用析构函数
    // 手动调用 T 类型的析构函数
    // 这样可以避免使用 delete 操作，防止内存被真正释放
    obj->~T();

    // 3. 将对象指针转换为空闲节点指针
    // FreeNode 结构体通常只包含一个 next 指针
    // 用于组织空闲内存块链表
    FreeNode* node = reinterpret_cast<FreeNode*>(obj);

    // 4. 将空闲节点添加到空闲链表头部
    // 4.1 新节点的 next 指向当前的链表头
    node->next = freeListHead;
    // 4.2 更新链表头指向新节点
    freeListHead = node;
}


private:
/**
 *  添加一个新的内存块到对象池
 * 
 * 核心功能：
 * 1. 计算并分配一块大的连续内存
 * 2. 将内存块信息添加到内存块链表
 * 3. 初始化当前内存块的使用范围
 * 
 * 关键设计：
 * - 一次性分配多个对象的内存（1个对象 + poolsize个对象）
 * - 使用链表管理所有内存块
 * - 维护当前内存块的使用指针
 */
void AddBlock()
{
    // 1. 计算需要分配的总内存大小
    // total_size = slotSize + poolsize * slotSize
    // slotSize: 单个对象的大小
    // poolsize: 预分配的对象数量
    // 额外的 slotSize 用于存储内存块头信息
    size_t total_size = slotSize + poolsize * slotSize;

    // 2. 向系统申请内存
    // 使用 malloc 分配一块连续的内存
    char* memory = static_cast<char*>(std::malloc(total_size));

    // 3. 检查内存分配是否成功
    if(memory == nullptr)
    {
        // 分配失败，抛出 bad_alloc 异常
        throw std::bad_alloc();
    }

    // 4. 创建内存块头并添加到内存块链表
    // 4.1 将内存转换为 Block 结构体指针
    Block* block = reinterpret_cast<Block*>(memory);
    // 4.2 将新块添加到链表头部
    block->next = BlockHead;
    BlockHead = block;

    // 5. 初始化当前内存块的使用范围
    // 5.1 设置起始地址（跳过 Block 头）
    start = memory + slotSize;
    // 5.2 设置当前指针（指向起始地址）
    cur = start;
    // 5.3 设置结束地址（指向内存末尾）
    end = memory + total_size;

    return;
}

    static size_t align_up(size_t size, size_t alignment)
    {
        return (size + alignment - 1) / alignment * alignment;
    }

private:
    size_t slotSize;
    
    Block* BlockHead;
    char* start;
    char* cur;
    char* end;

    size_t poolsize;
    FreeNode* freeListHead;
};