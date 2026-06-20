# 高并发内存池（Concurrent Memory Pool）

一个借鉴 TCMalloc 分层思想、使用 C++ 从零实现的高并发内存池。

项目面向**多线程频繁申请与释放内存**的场景，通过 `ThreadCache → CentralCache → PageCache` 三级缓存结构，尽可能将高频小对象分配收敛到线程私有的无锁路径中，从而减少对共享分配结构的访问与锁竞争。

> `malloc` 和 `free` 本身是线程安全的。本项目的目标不是解决线程安全问题，而是研究分层缓存、批量获取、页级管理等机制，分析它们在不同负载下的性能收益与并发瓶颈。

---

## 目录

* [设计概览](#设计概览)
* [三级缓存结构](#三级缓存结构)
* [核心机制](#核心机制)
* [项目结构](#项目结构)
* [构建与运行](#构建与运行)
* [使用方式](#使用方式)
* [性能测试](#性能测试)
* [已知局限](#已知局限)
* [参考资料](#参考资料)

---

## 设计概览

一次内存请求会根据申请大小进入不同的分配路径：

| 申请大小                   | 分配路径                                                        |
| ---------------------- | ----------------------------------------------------------- |
| `size ≤ 256KB`         | 优先访问 `ThreadCache`；本地缓存不足时依次向 `CentralCache`、`PageCache` 补给 |
| `256KB < size ≤ 512KB` | 跳过 `ThreadCache` 和 `CentralCache`，直接由 `PageCache` 按页分配和回收   |
| `size > 512KB`         | 绕过各级缓存桶，直接使用 `mmap` / `munmap`                              |

其中：

```text
256KB = MaxBytes

512KB = MaxPageBytes
      = NPageNum × PageSize
      = 128 × 4KB
```

整体内存流动是双向的：

* 下层缓存向上层缓存提供内存；
* 上层缓存中的空闲内存达到条件后，再归还给下层缓存。

```text
                ┌──────────────┐
   补给 ↑        │ ThreadCache  │  线程私有 · 无锁 · 按规格分桶
   归还 ↓        └──────┬───────┘
                       │ 桶为空时批量补给
                       │ 缓存过多时批量归还
                ┌──────┴───────┐
   补给 ↑        │ CentralCache │  多线程共享 · 桶级锁 · Span 管理
   归还 ↓        └──────┬───────┘
                       │ 无可用 Span 时申请
                       │ Span 完全空闲时归还
                ┌──────┴───────┐
   补给 ↑        │  PageCache   │  页级管理 · 全局锁 · Span 拆分与合并
   归还 ↓        └──────┬───────┘
                       │ 无可用连续页时
                ┌──────┴───────┐
                │ 操作系统 mmap │
                └──────────────┘
```

---

## 三级缓存结构

### ThreadCache：线程私有缓存

每个线程通过 `thread_local` 持有独立的 `ThreadCache` 实例。

常规申请和释放只访问当前线程自己的桶数组与自由链表，因此不需要加锁，是小对象分配中的高频路径。

主要特点：

* 内部维护 `FreeList free_Lists[NFreelists]` 自由链表数组；
* 共有 208 个桶，每个桶对应一种固定对象规格；
* 申请大小先通过 `SizeClass::RoundUp` 向上对齐；
* 再通过 `SizeClass::index` 计算桶下标；
* 桶内有空闲对象时直接返回；
* 桶为空时向 `CentralCache` 批量获取对象；
* 桶内缓存对象过多时批量归还给 `CentralCache`。

#### 分段对齐规则

项目使用分段对齐策略，在桶数量和内部碎片之间进行权衡：

| 字节范围                | 对齐粒度 | 桶数量 |
| ------------------- | ---: | --: |
| `[1, 128]`          |   8B |  16 |
| `[129, 1024]`       |  16B |  56 |
| `[1025, 8KB]`       | 128B |  56 |
| `[8KB + 1, 64KB]`   |  1KB |  56 |
| `[64KB + 1, 256KB]` |  8KB |  24 |

合计：

```text
16 + 56 + 56 + 56 + 24 = 208
```

---

### CentralCache：中心共享缓存

`CentralCache` 是多个线程共享的中心缓存，位于 `ThreadCache` 与 `PageCache` 之间。

它与 `ThreadCache` 使用相同的规格划分和桶下标映射，相同下标对应相同大小的对象。

不同之处在于：

* `ThreadCache` 的桶中挂载单个空闲对象；
* `CentralCache` 的桶中挂载 `Span` 链表。

主要职责：

* 为 `ThreadCache` 批量提供空闲对象；
* 将从 `PageCache` 获得的连续页切分成固定大小对象；
* 接收 `ThreadCache` 批量归还的对象；
* 维护每个 `Span` 的对象使用计数；
* 当某个 `Span` 中的对象全部归还后，将整个 `Span` 交还给 `PageCache`。

#### 桶级锁

每个大小类别使用独立的锁。

因此：

* 不同线程访问不同大小类别时，可以并发执行；
* 只有多个线程同时访问同一个大小类别时，才会竞争同一把锁。

#### 批量获取

`FetchRangeObj` 会从存在空闲对象的 `Span` 中截取一批对象，提供给 `ThreadCache`，同时增加该 `Span` 的使用计数。

#### 批量归还

`ReleaseListToSpans` 接收 `ThreadCache` 归还的一批对象，并执行：

1. 根据对象地址计算页号；
2. 通过基数树查询对象所属的 `Span`；
3. 将对象重新插入该 `Span` 的自由链表；
4. 减少 `Span` 的对象使用计数；
5. 当使用计数归零时，将整个 `Span` 归还给 `PageCache`。

---

### PageCache：页级缓存

`PageCache` 是内存池的底层页级管理模块。

它按照页数管理空闲 `Span`：

```cpp
SpanLists Span_List[NPageNum];
```

当前管理范围为 1～128 页，每页大小为 4KB。

主要职责：

* 以页为单位申请和回收内存；
* 为 `CentralCache` 提供连续页；
* 处理 256KB～512KB 的中等大小申请；
* 从较大的 `Span` 中拆分出指定页数；
* 合并地址连续的空闲 `Span`；
* 在缓存中没有可用页时，通过 `mmap` 向操作系统申请内存。

#### 全局锁

当前实现使用一把全局锁保护整个 `PageCache`。

一次 `NewSpan` 操作可能涉及：

* 跨多个页桶扫描；
* 从链表中摘除 `Span`；
* 拆分较大的 `Span`；
* 将剩余部分重新挂入其他页桶；
* 更新页号到 `Span` 的映射。

采用全局锁可以简化这些复合操作的一致性维护，但也会串行化页级共享路径，是当前实现的重要并发瓶颈之一。

#### NewSpan

`NewSpan(K)` 的基本流程：

1. 检查第 `K` 个页桶是否存在可用 `Span`；
2. 如果存在，直接摘取并返回；
3. 如果不存在，向更大的页桶扫描；
4. 找到更大的 `Span` 后，拆分出 `K` 页；
5. 将剩余部分重新挂入对应页桶；
6. 如果所有页桶都没有可用内存，则通过 `mmap` 申请新的连续内存。

#### Span 回收与合并

`ReleaseSpanToPageCache` 回收一个 `Span` 时，会查询其前后相邻页是否属于空闲 `Span`。

满足以下条件时进行合并：

* 两个 `Span` 地址连续；
* 相邻 `Span` 当前处于空闲状态；
* 合并后的页数不超过缓存管理上限。

合并后需要同步更新：

* 起始页号；
* 管理页数；
* 页桶归属；
* 页号到 `Span` 的映射关系。

---

## 核心机制

### Span：连续虚拟页的元数据

`Span` 用于描述一段连续虚拟页，其本身只保存元数据，并不直接拥有独立的数据缓冲区。

主要字段包括：

* 起始页号；
* 管理页数；
* 对象切分规格；
* 空闲对象链表；
* 已分配对象数量；
* 当前是否处于使用状态；
* 前驱和后继指针。

其管理的地址区间为左闭右开区间：

```text
[page_id << 12, (page_id + n) << 12)
```

---

### 对象使用计数

每个供 `CentralCache` 使用的 `Span` 都会记录当前已经分配给各个 `ThreadCache`、但尚未归还的对象数量。

* 从 `Span` 中取出 `n` 个对象时，计数增加 `n`；
* 对象归还到 `Span` 时，计数减少；
* 当计数归零时，说明该 `Span` 中的所有对象均已回收。

此时整个 `Span` 可以归还给 `PageCache`，并参与相邻空闲区域合并。

---

### 按需增长的批量补给策略

`ThreadCache` 不会每次只从 `CentralCache` 获取一个对象，而是批量获取一组对象，以减少访问共享缓存的频率。

单次允许移动的对象数量根据对象大小计算：

```text
NumMoveSize = 256KB / size
```

并限制在：

```text
[2, 512]
```

因此：

* 对象越小，单次可以批量获取更多；
* 对象越大，单次批量获取数量越少；
* 每次移动的总字节数大致保持在一个可控范围。

当前桶的批量获取阈值从较小值开始。当该桶被再次取空时，阈值逐步增长，直到达到当前规格的批量上限。

这种策略可以：

* 避免偶发申请导致线程囤积大量内存；
* 让热点大小类别逐渐扩大本地缓存；
* 减少热点线程访问 `CentralCache` 的次数。

---

### PageRadixTree：页号到 Span 的映射

项目使用四层基数树维护：

```text
页号 → Span*
```

用于根据任意对象地址快速查询其所属的 `Span`。

#### 地址划分

当前实现按照 47 位用户态虚拟地址处理。

低 12 位表示页内偏移，因此地址右移 12 位后得到 35 位页号：

```text
47 位用户态虚拟地址
┌───────────────────────────────┬────────────┐
│           35 位页号            │ 12 位页内偏移 │
└───────────────────────────────┴────────────┘
```

35 位页号被划分为：

```text
9 位 / 9 位 / 9 位 / 8 位
```

形成四层索引结构：

```text
Root
 └── Level 1：9 bit
      └── Level 2：9 bit
           └── Level 3：9 bit
                └── Level 4：8 bit
                     └── Span*
```

#### 并发设计

* 查询路径通过原子加载读取节点和 `Span*`；
* 读路径不获取互斥锁；
* 发布节点时使用 release 语义；
* 查询节点时使用 acquire 语义；
* 注册、清除映射等写操作在 `PageCache` 全局锁保护下进行。

#### 使用范围

常规小对象释放接口会同时获得对象大小，因此可以直接定位 `ThreadCache` 桶，不需要查询基数树。

只有在以下场景中需要根据地址查询 `Span`：

* `ThreadCache` 向 `CentralCache` 批量归还对象；
* `PageCache` 查找相邻 `Span`；
* `Span` 拆分、合并和映射更新。

---

### ObjectPool：定长对象池

项目内部实现了定长对象池，用于分配：

* `Span` 元数据；
* 基数树内部节点；
* 其他固定大小的管理对象。

对象池通过块级批量申请和自由链表复用，减少频繁调用 `malloc` 的次数。

其主要机制包括：

* 一次申请一块连续内存；
* 将连续内存划分为固定大小槽位；
* 使用 placement new 构造对象；
* 对象释放后将槽位挂回自由链表；
* 对象池析构时统一释放所有底层内存块。

---

### ConcurrentNew 与 ConcurrentDelete

项目在裸内存申请接口之上封装了对象级接口。

#### ConcurrentNew

```cpp
template<class T, class... Args>
T* ConcurrentNew(Args&&... args);
```

执行流程：

1. 申请 `sizeof(T)` 字节内存；
2. 使用 placement new 在指定地址构造对象；
3. 返回构造完成的对象指针；
4. 如果构造函数抛出异常，则先归还内存，再继续抛出异常。

#### ConcurrentDelete

```cpp
template<class T>
void ConcurrentDelete(T* ptr);
```

执行流程：

1. 显式调用对象析构函数；
2. 根据 `sizeof(T)` 将内存归还到对应分配路径。

---
## 项目结构

```text
.
├── include/
│   └── memory_pool/
│       └── MemoryPool.h          # 对外公开的内存池接口
├── src/
│   ├── Common.h
│   ├── Common.cpp
│   ├── ObjectPool.hpp
│   ├── ThreadCache.h
│   ├── ThreadCache.cpp
│   ├── CentralCache.h
│   ├── CentralCache.cpp
│   ├── PageCache.h
│   ├── PageCache.cpp
│   ├── PageRadixTree.h
│   ├── PageRadixTree.cpp
│   └── MemoryPool.cpp
├── benchmark.cpp                 # 功能测试与性能基准测试
├── bench_results.csv             # 性能测试结果
├── Makefile                      # 项目构建规则
├── .gitignore                    # Git 忽略规则
└── README.md                     # 项目说明文档
```

各模块职责：

| 模块                                 | 作用                                    |
| ---------------------------------- | ------------------------------------- |
| `include/memory_pool/MemoryPool.h` | 对外提供内存申请、释放以及对象构造、析构接                |
| `Common`                           | 自由链表、大小类别计算、`Span` 和 `SpanList` 等公共结构 |
| `ObjectPool`                       | 为 `Span` 和基数树节点等固定大小元数据提供对象池          |
| `ThreadCache`                      | 线程私有的小对象缓存                            |
| `CentralCache`                     | 共享 `Span` 管理与批量对象分配                   |
| `PageCache`                        | 页级内存申请、拆分、回收与合并                       |
| `PageRadixTree`                    | 维护页号到 `Span` 的映射                      |
| `MemoryPool.cpp`                   | 实现小块、中块和大块内存的分流逻辑                     |
| `benchmark.cpp`                    | 功能测试、多线程测试和性能对比测试                     |

### 关键常量

| 常量             |     值 | 含义                     |
| -------------- | ----: | ---------------------- |
| `NFreelists`   |   208 | 小对象自由链表桶数量             |
| `MaxBytes`     | 256KB | 进入三级缓存的小对象上限           |
| `NPageNum`     |   128 | `PageCache` 管理的最大页数    |
| `PageShift`    |    12 | 页大小位移，页大小为 4KB         |
| `MaxPageBytes` | 512KB | `PageCache` 页桶管理的最大字节数 |

---

## 构建与运行

项目使用 Makefile 构建，面向 Linux 环境，依赖 `mmap`、`munmap` 和 POSIX 线程库。

### 环境要求

* Linux
* GCC / G++
* GNU Make
* C++17
* pthread

当前开发与测试环境使用：

```text
Ubuntu
g++ 13.3.0
GNU Make 4.3
```

绝对性能数据会受到 CPU、内存、内核版本以及系统负载影响，因此仓库中的测试结果主要用于同一环境和同一测试配置下的相对比较。

### 获取项目

```bash
git clone https://github.com/cdc028WangZhe/High-Concurrency-Memory-Pool.git
cd High-Concurrency-Memory-Pool
```

### 编译

```bash
make
```

编译完成后会在项目根目录生成：

```text
benchmark
```

默认编译参数：

```text
-std=c++17 -O3 -march=native -DNDEBUG -lpthread
```

参数说明：

| 参数              | 作用                        |
| --------------- | ------------------------- |
| `-std=c++17`    | 使用 C++17 标准               |
| `-O3`           | 开启高级编译优化                  |
| `-march=native` | 针对当前 CPU 指令集进行优化          |
| `-DNDEBUG`      | 定义 `NDEBUG`，关闭标准 `assert` |
| `-lpthread`     | 链接 POSIX 线程库              |

### 运行完整测试

```bash
make run
```

也可以直接运行：

```bash
./benchmark
```

完整测试会运行：

* 多种对象大小；
* hot、burst、random 三种模式；
* 多种线程数量；
* 内存池与 glibc `malloc/free` 对照测试。

测试结果写入：

```text
bench_results.csv
```

### 运行单个用例

```bash
./benchmark pool burst 4096 2 400 64
```

参数含义：

```text
分配器 模式 对象大小 线程数 迭代次数 批量大小
```

例如：

```bash
./benchmark malloc hot 256 1 100000 1
```

### 清理编译产物

```bash
make clean
```

建议 `make clean` 只删除生成的可执行文件，不删除准备提交到仓库中的正式性能测试结果。

对应 Makefile 规则建议为：

```makefile
clean:
	rm -f $(TARGET)
```

---

## 使用方式

```cpp
#include "memory_pool/MemoryPool.h"

struct Foo
{
    int a;
    double b;

    Foo(int x, double y)
        : a(x)
        , b(y)
    {
    }
};

int main()
{
    Foo* ptr =
        Concurrent_Memory_Pool::ConcurrentNew<Foo>(1, 3.14);

    // 使用 ptr

    Concurrent_Memory_Pool::ConcurrentDelete(ptr);

    return 0;
}
```

---

## 性能测试

项目通过自行编写的测试程序完成验证，当前测试未使用 AddressSanitizer、UndefinedBehaviorSanitizer 或 ThreadSanitizer。

测试内容包括：

* 基础内存申请和释放；
* 不同大小对象的分配；
* 释放后内存的重新复用；
* 多线程并发申请与释放；
* placement new 对象构造；
* 对象析构和内存回收；
* `Span` 拆分、回收与合并；
* 页号到 `Span` 的映射维护；
* 内存池与 glibc `malloc/free` 的性能对比。

### 内存访问处理

每次申请后，测试代码会写入对象的首字节和尾字节。

这样可以：

* 产生实际内存访问；
* 降低相关操作被编译器完全优化掉的可能性；
* 对新映射内存触发对象边界所在页面的实际访问。

需要注意的是，该方式不会访问一个大对象覆盖的全部页面，因此不能将其理解为完整触碰整段物理内存。

---

### Hot 模式

执行流程：

```text
申请一个对象 → 写入对象 → 立即释放
```

该模式模拟单对象紧凑申请释放。

glibc 的线程缓存同样能够在该模式下提供较快路径，因此本项目在 hot 模式下通常与 `malloc/free` 接近，部分小对象场景可能因额外封装而存在一定开销。

---

### Burst 模式

执行流程：

```text
连续申请 N 个对象 → 写入对象 → 集中释放全部对象
```

该模式能够体现批量补给、批量归还以及缓存复用的效果。

#### 单线程 Burst 测试

|  对象大小 | 本项目（ns/pair） | glibc malloc（ns/pair） |   加速比 | 延迟下降 |
| ----: | -----------: | --------------------: | ----: | ---: |
|  256B |         71.0 |                 103.1 |  1.5× |  31% |
|   4KB |        152.2 |                  1019 |  6.7× |  85% |
|  64KB |         1333 |                 20914 | 15.7× |  94% |
| 256KB |         5189 |                 83973 | 16.2× |  94% |

在本次测试环境和 burst 访问模式下，glibc 通用分配器在部分中大块场景中的分配与回收成本较高。

本项目通过缓存并复用 `Span`，减少了重复进入底层分配路径的次数，因此在这些用例中表现出较明显的优势。

---

### Random 模式

random 模式会维护一个活跃对象集合，每轮随机执行申请或释放，更接近申请和释放交错发生的负载。

#### 两线程 Random 测试

|  对象大小 | 本项目（ns/pair） | glibc malloc（ns/pair） |   加速比 | 延迟下降 |
| ----: | -----------: | --------------------: | ----: | ---: |
|  64KB |         2371 |                  3844 | 1.62× |  38% |
| 256KB |        13920 |                 25498 | 1.83× |  45% |
| 512KB |        27680 |                 52096 | 1.88× |  47% |

由于 random 模式每轮只执行一次申请或释放，其 `alloc + free` 操作对数根据总迭代次数近似计算。

因此，该模式中的 `ns/pair` 主要用于相同测试配置下的相对比较。

---

### 测试结论

在当前测试环境中：

* hot 模式下，本项目与 glibc `malloc/free` 大致接近；
* burst 模式下，中大对象的批量复用收益较明显；
* random 模式下，部分中大对象场景仍然具有稳定优势；
* 线程数量增加后，性能并不一定线性提升；
* `PageCache` 全局锁和共享写路径是当前主要并发瓶颈；
* 将页号映射替换为基数树，只能优化映射查询，无法消除共享锁竞争。

完整原始测试数据见：

[`bench_results.csv`](bench_results.csv)

---

### 可选调试构建

当前仓库中的性能数据未启用 Sanitizer。

开发者可以在调试阶段使用以下配置辅助检查问题。

#### AddressSanitizer 与 UndefinedBehaviorSanitizer

```bash
make clean

make CXXFLAGS="-std=c++17 -g -O1 \
-fsanitize=address,undefined \
-fno-omit-frame-pointer"
```

#### ThreadSanitizer

ThreadSanitizer 需要单独构建，不应和 AddressSanitizer 同时启用：

```bash
make clean

make CXXFLAGS="-std=c++17 -g -O1 \
-fsanitize=thread \
-fno-omit-frame-pointer"
```

---

## 已知局限

### 大于 512KB 的分配存在性能悬崖

当前实现中：

```text
size > 512KB
```

会直接使用：

```text
mmap / munmap
```

该路径没有额外的大块缓存。

因此，频繁申请和释放超过 512KB 的对象时，每次操作都可能进入系统调用和虚拟内存映射路径，性能会明显下降。

|         对象大小 | 本项目（ns/pair） | glibc malloc（ns/pair） |     差距 |
| -----------: | -----------: | --------------------: | -----: |
| 512KB（burst） |        12526 |                 12644 |   基本持平 |
|   600KB（hot） |       229776 |                 10422 | 慢约 22× |
|     1MB（hot） |       413797 |                 18954 | 慢约 22× |

这说明当前实现的主要优势集中在 512KB 以内的缓存管理路径。

后续可以考虑：

* 为大块内存增加按页数划分的缓存；
* 缓存和复用空闲的大 `Span`；
* 减少频繁 `mmap` 和 `munmap`；
* 为大块申请设计独立的回收策略。

---

### PageCache 全局锁限制页级并发

当前 `PageCache` 使用全局锁保护：

* 跨桶扫描；
* `Span` 拆分；
* `Span` 合并；
* 空闲链表修改；
* 页号映射更新。

该设计简化了一致性维护，但在频繁访问 `PageCache` 的负载下会限制并发扩展能力。

---

### 基数树依赖当前地址位数假设

当前基数树按照以下假设实现：

```text
47 位用户态虚拟地址
12 位页内偏移
35 位有效页号
```

该实现适用于当前目标 Linux x86-64 环境，但如果运行环境采用不同的虚拟地址宽度或页大小，需要重新调整基数树层数和索引划分。

---

### 仅面向 Linux

项目依赖：

* `mmap`
* `munmap`
* POSIX 线程库

当前没有提供 Windows 平台实现。

---

### 非生产级内存分配器

本项目主要用于学习和研究：

* C++ 内存管理；
* 多线程缓存结构；
* 页级内存管理；
* 基数树；
* placement new；
* 锁粒度设计；
* 性能测试和瓶颈分析。

当前版本没有经过生产环境所需的完整可靠性、兼容性和长期稳定性验证，不建议直接用于生产系统。

---

## 参考资料

* [Google TCMalloc](https://github.com/google/tcmalloc)
* [高并发内存池原理与实现博客](https://blog.csdn.net/2301_80260194/article/details/162149305)

---

本项目用于个人学习、技术研究与交流，欢迎提交 Issue 或 Pull Request。
