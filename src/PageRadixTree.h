#pragma once

#include "Common.h"
#include "ObjectPool.hpp"

#include <atomic>
#include <cstddef>

/**
 *  PageRadixTree 类实现了一个基于基数树的页面映射结构
 * 用于高效管理页面ID到Span的映射关系
 */
class PageRadixTree
{
private:
 
    /**
     *  节点类型枚举
     * 包含两种节点类型：内部节点(Internal)和叶子节点(Leaf)
     */
     enum class NodeType
     {
    Internal,  // 内部节点，用于树的中间层级
    Leaf       // 叶子节点，存储实际的Span数据
     };

using PAGE_ID = std::size_t;  // 定义页面ID类型为无符号大小类型



    // 常量定义
static constexpr std::size_t UserAddressBits = 47;
  // 用户地址位数
static constexpr std::size_t PageIdBits = UserAddressBits - PageShift;  // 页面ID位数

static constexpr std::size_t RadixBits = 9;  // 基数树的基数位数

static constexpr std::size_t RadixHeight = (PageIdBits + RadixBits - 1) / RadixBits;  // 树的高度

static constexpr std::size_t RadixSize = ((std::size_t)1) << RadixBits;  // 基数大小(2^RadixBits)

static constexpr std::size_t RadixMask = RadixSize - 1;  // 用于提取RadixBits位的掩码

static constexpr std::size_t PoolSize = 32;  // 对象池大小

    private:
    /**
     *  RadixNode 是基数树的基本节点类
     */
    class RadixNode
    {
      public:

        // 构造函数，根据节点类型初始化节点
     RadixNode(NodeType node_type)
        : type(node_type)
    {

    }
    NodeType type;  // 节点类型
    };

    /**
     *  RadixTreeLeafNode 是基数树的叶子节点类
     * 继承自RadixNode，用于存储实际的Span数据
     */
    class RadixTreeLeafNode:public RadixNode
    {
    public:
        RadixTreeLeafNode();  // 构造函数

        // 使用原子指针数组存储Span数据，支持并发访问
        std::atomic<Span*> data[RadixSize];
    };

    /**
     *  RadixInternalNode 是基数树的内部节点类
     * 继承自RadixNode，用于树的中间层级
     */
    class RadixInternalNode:public RadixNode
    {
    public:
        RadixInternalNode();  // 构造函数

        // 使用原子指针数组存储子节点，支持并发访问
        std::atomic<RadixNode*> children[RadixSize];
    };
    
    // 销毁基数树节点的辅助函数
    void DestroyRadixTree(RadixNode* node);

    using Node = RadixInternalNode;  // 定义节点类型别名为RadixInternalNode

private:
    // 对象池，用于管理节点的内存分配
    ObjectPool<RadixInternalNode> internal_node_pool;
    ObjectPool<RadixTreeLeafNode> leaf_node_pool;
    
    Node* root;  // 根节点指针

public:
    // 构造函数和析构函数
    PageRadixTree();
    ~PageRadixTree();

    // 禁用拷贝构造和赋值操作
    PageRadixTree(const PageRadixTree&) = delete;
    PageRadixTree& operator=(const PageRadixTree&) = delete;

    // 禁用移动构造和赋值操作
    PageRadixTree(PageRadixTree&&) = delete;
    PageRadixTree& operator=(PageRadixTree&&) = delete;

public:
    // 获取指定页面ID对应的Span
   Span* GetSpan(PAGE_ID page_id) const;    
   
   // 设置指定页面范围的Span
   void SetSpan(PAGE_ID start_page_id,std::size_t page_count,Span* span);

   // 清除指定页面范围的Span
   void ClearSpan(PAGE_ID start_page_id,std::size_t page_count);

private:
   // 设置单个页面的Span
  void SetOnePage(PAGE_ID page_id,Span* span);

   // 清除单个页面的Span
  void ClearOnePage(PAGE_ID page_id);
};