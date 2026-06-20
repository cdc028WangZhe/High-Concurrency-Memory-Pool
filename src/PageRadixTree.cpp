#include"PageRadixTree.h"

#include<cassert>

PageRadixTree::PageRadixTree()
:internal_node_pool(PoolSize)
,leaf_node_pool(PoolSize)
,root(internal_node_pool.New())
{

}

PageRadixTree::~PageRadixTree()
{
    DestroyRadixTree(root);
    root = nullptr;
}

/**
 * 销毁基数树（Radix Tree）的递归函数
 *  node 要销毁的基数树节点指针
 */
void PageRadixTree::DestroyRadixTree(RadixNode* node)
{
    // 递归基线条件：如果节点为空，则直接返回
    if(node == nullptr)
    {
        return;
    }
     
    // 如果节点是叶子节点，则将其从叶子节点池中删除并返回
    if(node->type == NodeType::Leaf)
    {
        leaf_node_pool.Delete(static_cast<RadixTreeLeafNode*>(node));
        return;
    }

    // 将节点转换为内部节点
    RadixInternalNode* internal = static_cast<RadixInternalNode*>(node);

    // 遍历所有子节点
    for(std::size_t i = 0; i < RadixSize; i++)
    {
        // 以 relaxed 内存顺序加载子节点
        RadixNode* child = internal->children[i].load(std::memory_order_relaxed);
        // 如果子节点存在，则递归销毁
        if(child != nullptr)
        {
            DestroyRadixTree(child);
        }
    }

    // 将内部节点从内部节点池中删除
    internal_node_pool.Delete(internal);

}
PageRadixTree::RadixInternalNode::RadixInternalNode()
    : RadixNode(NodeType::Internal)
{
    for (std::size_t i = 0; i < RadixSize; ++i)
    {
        children[i].store(
            nullptr,
            std::memory_order_relaxed
        );
    }
}
PageRadixTree::RadixTreeLeafNode::RadixTreeLeafNode()
    : RadixNode(NodeType::Leaf)
{
    for (std::size_t i = 0; i < RadixSize; ++i)
    {
        data[i].store(
            nullptr,
            std::memory_order_relaxed
        );
    }
}

/**
 * 从基数树中获取指定页面ID对应的Span
 *  page_id 要查找的页面ID
 * return 如果找到则返回对应的Span指针，否则返回nullptr
 */
Span* PageRadixTree::GetSpan(PAGE_ID page_id) const
{
    // 从根节点开始遍历基数树
    RadixNode* node = static_cast<RadixNode*>(root);
     
    
    // 遍历基数树的内部节点，直到到达叶子节点的父节点
    for(size_t level = 0; level < RadixHeight -1; level++)
    {
        // 将当前节点转换为内部节点
        RadixInternalNode* internal = static_cast<RadixInternalNode*>(node);

        // 计算当前位的偏移量
        std::size_t shift = (RadixHeight - level - 1) * RadixBits;
        // 根据页面ID和当前位计算子节点的索引
        std::size_t index = (page_id >> shift) & RadixMask;

        // 获取子节点，使用内存获取顺序为memory_order_acquire
        node = internal->children[index].load(std::memory_order_acquire);

        // 如果子节点为空，说明该路径不存在，返回nullptr
        if(node == nullptr)
        {
             return nullptr;
        }
    }

    // 将当前节点转换为叶子节点
    RadixTreeLeafNode* leaf = static_cast<RadixTreeLeafNode*>(node);

    std::size_t index = page_id & RadixMask;

    return leaf->data[index].load(std::memory_order_acquire);
}
/**
 *  将一个 Span 关联到连续的多个页面
 *  start_page_id 起始页面 ID
 *  page_count 页面数量
 *  span 要关联的 Span 指针
 * 
 * 核心功能：
 * 1. 遍历从 start_page_id 开始的连续页面
 * 2. 将每个页面都映射到同一个 Span
 * 3. 实现页面到 Span 的批量映射
 */
void PageRadixTree::SetSpan(PAGE_ID start_page_id, std::size_t page_count, Span* span)
{
    // 1. 参数有效性检查
    // 确保页面数量大于 0
    assert(page_count > 0);
    // 确保 Span 指针有效
    assert(span != nullptr);

    // 2. 遍历连续的页面，逐个设置 Span
    // 从 start_page_id 开始，连续设置 page_count 个页面
    for(size_t i = 0; i < page_count; i++)
    {
        // 2.1 计算当前页面的 ID
        PAGE_ID current_page_id = start_page_id + i;
        
        // 2.2 调用 SetOnePage 设置单个页面的 Span
        // 将当前页面映射到同一个 Span
        SetOnePage(current_page_id, span);
    }
}

/**
 * 设置单个页面对应的Span指针
 *  page_id 页面ID
 *  span 对应的内存Span对象
 */

void PageRadixTree::SetOnePage(PAGE_ID page_id,Span* span)
{
    // 从根节点开始遍历基数树
    RadixNode* node = static_cast<RadixNode*>(root);

    // 遍历基数树的每一层，直到到达叶子节点的父节点
    for(size_t level = 0; level < RadixHeight - 1; level++)
    {
        // 将当前节点转换为内部节点
        RadixInternalNode* internal = static_cast<RadixInternalNode*>(node);

        // 计算当前层的位移量，用于提取page_id中对应的位
        std::size_t shift = (RadixHeight - level - 1) * RadixBits;
        // 计算当前层的索引值
        std::size_t index = (page_id >> shift) & RadixMask;

        // 获取子节点，使用 relaxed 内存序
        RadixNode* child = internal->children[index].load(std::memory_order_relaxed);

        // 如果子节点不存在，则创建新的子节点
        if(child == nullptr)
        {
            // 如果是倒数第二层，创建叶子节点
            if(level == RadixHeight - 2)
            {
                child = leaf_node_pool.New();
            }else
            {
                child = internal_node_pool.New();
            }

            internal->children[index].store(child,std::memory_order_release);
        }

        node = child;
    }

    // 将节点转换为叶子节点
    RadixTreeLeafNode* leaf = static_cast<RadixTreeLeafNode*>(node);

    // 计算在叶子节点中的索引位置
    std::size_t index = page_id & RadixMask;

    // 存储对应的Span，使用 release 内存序确保可见性
    leaf->data[index].store(span,std::memory_order_release);
}

/**
 * 清除指定范围的页面
 *  start_page_id 起始页面ID
 *  page_count 需要清除的页面数量
 */
void PageRadixTree::ClearSpan(PAGE_ID start_page_id, std::size_t page_count)
{
    // 断言确保页面数量大于0
    assert(page_count > 0);


    // 遍历所有需要清除的页面
    for(size_t i = 0; i < page_count; i++)
    {
        // 逐个清除页面
        ClearOnePage(start_page_id + i);
    }
}

/**
 * 清除指定页面ID的数据
 *  page_id 要清除的页面ID
 */
void PageRadixTree::ClearOnePage(PAGE_ID page_id)
{
    // 从根节点开始遍历基数树
    RadixNode* node = static_cast<RadixNode*>(root);
    
    // 遍历基数树的每一层，直到到达叶子节点的上一层
    for(size_t level = 0; level < RadixHeight - 1; level++)
    {
        // 将当前节点转换为内部节点
        RadixInternalNode* internal = static_cast<RadixInternalNode*>(node);

        // 计算当前层的位移量，用于确定页面ID的哪几位用于索引
        std::size_t shift = (RadixHeight - level - 1) * RadixBits;
        // 根据位移量获取页面ID的对应位作为索引
        std::size_t index = (page_id >> shift) & RadixMask;

        // 移动到子节点
        node = internal->children[index].load(std::memory_order_relaxed);

        // 如果子节点为空，说明该页面不存在，直接返回
        if(node == nullptr)
        {
            return;
        }
    }

    // 将当前节点转换为叶子节点
    RadixTreeLeafNode* leaf = static_cast<RadixTreeLeafNode*>(node);

    // 计算在叶子节点中的索引
    std::size_t index = page_id & RadixMask;

    // 将叶子节点中对应位置的数据置为nullptr，使用release内存序确保其他线程能看到这个更新
    leaf->data[index].store(nullptr,std::memory_order_release);
}