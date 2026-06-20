// concurrent memory pool vs glibc benchmark
//
// Patterns:
//   hot    — alloc one → touch → free one immediately
//   burst  — alloc N → free all N
//   random — maintain live set, randomly alloc or free on each step
//
// Allocators:
//   pool     — ConcurrentNew<T> / ConcurrentDelete<T>
//   malloc   — placement-new on malloc / free

#include "memory_pool/MemoryPool.h"

#include <algorithm>
#include <atomic>
// manual barrier — avoids C++20 dependency on std::barrier
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iostream>
#include <mutex>
#include <random>
#include <string>
#include <thread>
#include <vector>

// ══════════════════════════════════════════════════════════════════
//  POD  blob  type  parameterised on size
// ══════════════════════════════════════════════════════════════════
template <std::size_t N>
struct Blob {
    Blob()  noexcept = default;
    ~Blob() noexcept = default;
    std::byte data[N];
};

// ══════════════════════════════════════════════════════════════════
//  enums
// ══════════════════════════════════════════════════════════════════
enum class Allocator { Pool, Malloc };
enum class Pattern   { Hot, Burst, Random };

static const char* alloc_name(Allocator a) {
    switch (a) {
    case Allocator::Pool:   return "pool";
    case Allocator::Malloc: return "malloc";
    } return "?";
}
static const char* pattern_name(Pattern p) {
    switch (p) {
    case Pattern::Hot:    return "hot";
    case Pattern::Burst:  return "burst";
    case Pattern::Random: return "random";
    } return "?";
}

// ══════════════════════════════════════════════════════════════════
//  simple  barrier  (C++17  compatible, single-use, spin-based)
// ══════════════════════════════════════════════════════════════════
class Barrier {
public:
    explicit Barrier(int n) : counter_(n), total_(n) {}
    void arrive_and_wait() {
        int prev = counter_.fetch_sub(1, std::memory_order_acq_rel);
        if (prev == 1) {
            counter_.store(total_, std::memory_order_release);
        } else {
            while (counter_.load(std::memory_order_acquire) != total_) {}
        }
    }
private:
    std::atomic<int> counter_;
    const int total_;
};

// ══════════════════════════════════════════════════════════════════
//  global  sink  —  prevents the compiler from optimising away work
// ══════════════════════════════════════════════════════════════════
std::atomic<std::uint64_t> g_sink{0};

// ══════════════════════════════════════════════════════════════════
//  alloc / free  helpers  (typed, with placement-new destructor)
// ══════════════════════════════════════════════════════════════════
template <typename T>
T* alloc_one(Allocator kind) {
    switch (kind) {
    case Allocator::Pool: {
        return Concurrent_Memory_Pool::ConcurrentNew<T>();
    }
    case Allocator::Malloc: {
        void* raw = std::malloc(sizeof(T));
        if (raw == nullptr) throw std::bad_alloc();
        return ::new (raw) T();
    }
    }
    return nullptr;
}

template <typename T>
void free_one(Allocator kind, T* ptr) {
    switch (kind) {
    case Allocator::Pool:
        Concurrent_Memory_Pool::ConcurrentDelete(ptr);
        break;
    case Allocator::Malloc:
        ptr->~T();
        std::free(ptr);
        break;
    }
}

// ══════════════════════════════════════════════════════════════════
//  touch  —  force physical page mapping by writing first + last byte
// ══════════════════════════════════════════════════════════════════
template <typename T>
std::uint64_t touch(T* ptr, std::uint64_t value) {
    auto* bytes = reinterpret_cast<unsigned char*>(ptr->data);
    bytes[0]                      = static_cast<unsigned char>(value);
    bytes[sizeof(ptr->data) - 1]  = static_cast<unsigned char>(value >> 8);
    return static_cast<std::uint64_t>(bytes[0]) +
           static_cast<std::uint64_t>(bytes[sizeof(ptr->data) - 1]);
}

// ══════════════════════════════════════════════════════════════════
//  warmup
// ══════════════════════════════════════════════════════════════════
template <typename T>
void warmup(Allocator kind, Pattern pattern, std::size_t batch) {
    constexpr std::size_t obj_size = sizeof(T);
    constexpr std::size_t warm_cnt =
        obj_size <= 4096    ? 4096 :
        obj_size <= 262144  ? 256  :
        obj_size <= 524288  ? 32   : 8;

    if (pattern == Pattern::Hot || pattern == Pattern::Random) {
        for (std::size_t i = 0; i < warm_cnt; ++i) {
            T* p = alloc_one<T>(kind);
            (void)touch(p, i);
            free_one(kind, p);
        }
    } else { // Burst
        const std::size_t count = std::min(batch, warm_cnt);
        std::vector<T*> ptrs; ptrs.reserve(count);
        for (std::size_t i = 0; i < count; ++i) {
            T* p = alloc_one<T>(kind);
            (void)touch(p, i);
            ptrs.push_back(p);
        }
        for (T* p : ptrs) free_one(kind, p);
    }
}

// ══════════════════════════════════════════════════════════════════
//  run one case  —  return elapsed seconds
// ══════════════════════════════════════════════════════════════════
template <typename T>
double run_case(Allocator kind, Pattern pattern,
                std::size_t threads, std::size_t iterations,
                std::size_t batch)   // batch only used by Burst
{
    warmup<T>(kind, pattern, std::min<std::size_t>(batch, 256));

    Barrier start_barrier(static_cast<int>(threads + 1));
    Barrier finish_barrier(static_cast<int>(threads + 1));
    std::vector<std::thread> workers;
    workers.reserve(threads);

    for (std::size_t tid = 0; tid < threads; ++tid) {
        workers.emplace_back([&, tid] {
            // -- Hot -------------------------------------------------
            if (pattern == Pattern::Hot) {
                start_barrier.arrive_and_wait();
                std::uint64_t local_sink = 0;
                for (std::size_t i = 0; i < iterations; ++i) {
                    T* p = alloc_one<T>(kind);
                    local_sink ^= touch(p, (tid << 32) ^ i);
                    free_one(kind, p);
                }
                g_sink.fetch_xor(local_sink, std::memory_order_relaxed);
                finish_barrier.arrive_and_wait();
                return;
            }

            // -- Burst -----------------------------------------------
            if (pattern == Pattern::Burst) {
                std::vector<T*> ptrs; ptrs.reserve(batch);
                start_barrier.arrive_and_wait();
                std::uint64_t local_sink = 0;
                for (std::size_t r = 0; r < iterations; ++r) {
                    ptrs.clear();
                    for (std::size_t i = 0; i < batch; ++i) {
                        T* p = alloc_one<T>(kind);
                        local_sink ^= touch(p, (tid << 32) ^ (r * batch + i));
                        ptrs.push_back(p);
                    }
                    for (T* p : ptrs) free_one(kind, p);
                }
                g_sink.fetch_xor(local_sink, std::memory_order_relaxed);
                finish_barrier.arrive_and_wait();
                return;
            }

            // -- Random ---------------------------------------------
            {
                constexpr std::size_t MAX_LIVE = 256;
                std::vector<T*> live;
                live.reserve(MAX_LIVE);
                std::mt19937_64 rng(static_cast<std::uint64_t>(tid) * 0x9e3779b97f4a7c15ULL);
                std::uniform_int_distribution<int> coin(0, 1);

                start_barrier.arrive_and_wait();
                std::uint64_t local_sink = 0;
                for (std::size_t i = 0; i < iterations; ++i) {
                    bool do_alloc = live.empty() ||
                        (live.size() < MAX_LIVE && coin(rng) == 0);

                    if (do_alloc) {
                        T* p = alloc_one<T>(kind);
                        local_sink ^= touch(p, (tid << 32) ^ i);
                        live.push_back(p);
                    } else {
                        std::uniform_int_distribution<std::size_t> pick(0, live.size() - 1);
                        std::size_t idx = pick(rng);
                        free_one(kind, live[idx]);
                        live[idx] = live.back();
                        live.pop_back();
                    }
                }
                // drain remaining
                for (T* p : live) free_one(kind, p);
                g_sink.fetch_xor(local_sink, std::memory_order_relaxed);
                finish_barrier.arrive_and_wait();
            }
        });
    }

    start_barrier.arrive_and_wait();
    const auto begin = std::chrono::steady_clock::now();
    finish_barrier.arrive_and_wait();
    const auto end = std::chrono::steady_clock::now();
    for (auto& t : workers) t.join();

    return std::chrono::duration<double>(end - begin).count();
}

// ══════════════════════════════════════════════════════════════════
//  dispatch  to  typed  template  +  compute  metrics
// ══════════════════════════════════════════════════════════════════
template <typename T>
void dispatch_size(Allocator kind, Pattern pattern,
                   std::size_t threads, std::size_t iterations,
                   std::size_t batch,   std::size_t requested_size,
                   std::ofstream& out)
{
    const double seconds = run_case<T>(kind, pattern, threads, iterations, batch);

    // total  alloc+free  pairs
    std::uint64_t pairs;
    if (pattern == Pattern::Random) {
        // approximate: each iteration does either 1 alloc or 1 free
        // after draining leftover, allocs ≈ frees ≈ iterations/2
        pairs = static_cast<std::uint64_t>(threads) * iterations / 2;
    } else {
        pairs = static_cast<std::uint64_t>(threads) * iterations *
                (pattern == Pattern::Burst ? batch : 1);
    }

    const double pairs_per_sec = static_cast<double>(pairs) / seconds;
    const double ns_per_pair   = seconds * 1e9 / static_cast<double>(pairs);

    out << alloc_name(kind)        << ','
        << pattern_name(pattern)   << ','
        << requested_size          << ','
        << threads                 << ','
        << iterations              << ','
        << batch                   << ','
        << pairs                   << ','
        << seconds                 << ','
        << pairs_per_sec           << ','
        << ns_per_pair             << ','
        << g_sink.load(std::memory_order_relaxed)
        << '\n';
}

// ══════════════════════════════════════════════════════════════════
//  size  switch
// ══════════════════════════════════════════════════════════════════
void run_for_size(std::size_t size,
                  Allocator kind, Pattern pattern,
                  std::size_t threads, std::size_t iterations,
                  std::size_t batch,
                  std::ofstream& out)
{
    switch (size) {
    case 32:       return dispatch_size<Blob<32>>(kind, pattern, threads, iterations, batch, size, out);
    case 256:      return dispatch_size<Blob<256>>(kind, pattern, threads, iterations, batch, size, out);
    case 4096:     return dispatch_size<Blob<4096>>(kind, pattern, threads, iterations, batch, size, out);
    case 65536:    return dispatch_size<Blob<65536>>(kind, pattern, threads, iterations, batch, size, out);
    case 262144:   return dispatch_size<Blob<262144>>(kind, pattern, threads, iterations, batch, size, out);
    case 307200:   return dispatch_size<Blob<307200>>(kind, pattern, threads, iterations, batch, size, out);
    case 524288:   return dispatch_size<Blob<524288>>(kind, pattern, threads, iterations, batch, size, out);
    case 614400:   return dispatch_size<Blob<614400>>(kind, pattern, threads, iterations, batch, size, out);
    case 1048576:  return dispatch_size<Blob<1048576>>(kind, pattern, threads, iterations, batch, size, out);
    default:
        std::cerr << "unsupported size " << size << '\n';
    }
}

// ══════════════════════════════════════════════════════════════════
//  sensible  defaults  per size
// ══════════════════════════════════════════════════════════════════
struct Params {
    std::size_t hot_iter;
    std::size_t burst_iter;
    std::size_t burst_batch;
    std::size_t rand_iter;
};

static Params get_params(std::size_t size) {
    // scale: small sizes → more iterations; large → fewer
    if (size <= 256)
        return { 500'000,   500,  256,  500'000 };
    if (size <= 4096)
        return { 200'000,   400,  64,   200'000 };
    if (size <= 65536)
        return {  50'000,   200,  16,    50'000 };
    if (size <= 262144)
        return {  10'000,   100,  4,     10'000 };
    if (size <= 307200)
        return {   8'000,    80,  4,      8'000 };
    if (size <= 524288)
        return {   5'000,    50,  2,      5'000 };
    if (size <= 614400)
        return {   4'000,    40,  2,      4'000 };
    // 1 MB
    return { 3'000, 30, 2, 3'000 };
}

// ══════════════════════════════════════════════════════════════════
//  main
// ══════════════════════════════════════════════════════════════════
int main(int argc, char** argv) {
    // --------  quick-mode  (single case from CLI)  -----------------
    if (argc == 7) {
        // legacy / manual mode
        const std::string alloc_s   = argv[1];
        const std::string pattern_s = argv[2];
        const std::size_t size      = std::stoull(argv[3]);
        const std::size_t threads   = std::stoull(argv[4]);
        const std::size_t iterations= std::stoull(argv[5]);
        const std::size_t batch     = std::stoull(argv[6]);

        if (threads == 0 || iterations == 0 || batch == 0) return 2;

        Allocator kind;
        if      (alloc_s   == "pool")   kind = Allocator::Pool;
        else if (alloc_s   == "malloc") kind = Allocator::Malloc;
        else { std::cerr << "unknown allocator\n"; return 2; }

        Pattern pat;
        if      (pattern_s == "hot")    pat = Pattern::Hot;
        else if (pattern_s == "burst")  pat = Pattern::Burst;
        else if (pattern_s == "random") pat = Pattern::Random;
        else { std::cerr << "unknown pattern\n"; return 2; }

        std::ofstream out("bench_results.csv", std::ios::app);
        // write header only if file is empty
        out.seekp(0, std::ios::end);
        if (out.tellp() == 0) {
            out << "allocator,pattern,size,threads,iterations,batch,"
                   "pairs,seconds,pairs_per_sec,ns_per_pair,sink\n";
        }
        run_for_size(size, kind, pat, threads, iterations, batch, out);
        out.close();
        std::cout.flush();
        std::cerr.flush();
        std::_Exit(0);
    }

    // --------  full-suite  mode  -----------------------------------
    const bool only = (argc == 2);   // one optional filter:  pool / malloc
    std::string filter;
    if (only) filter = argv[1];

    const std::string out_path = "bench_results.csv";
    std::ofstream out(out_path);
    if (!out) {
        std::cerr << "cannot open " << out_path << "\n";
        return 1;
    }

    // CSV header
    out << "allocator,pattern,size,threads,iterations,batch,"
           "pairs,seconds,pairs_per_sec,ns_per_pair,sink\n";

    const std::size_t sizes[] = {32, 256, 4096,
                                 65536, 262144, 307200,
                                 524288, 614400, 1048576};

    const Allocator kinds[] = {Allocator::Pool,
                               Allocator::Malloc};

    const Pattern   pats[]  = {Pattern::Hot,
                               Pattern::Burst,
                               Pattern::Random};

    const int max_cores = static_cast<int>(std::thread::hardware_concurrency());
    std::vector<int> thread_counts;
    for (int t : {1, 2, 4, 8, max_cores})
        if (t > 0 && t <= max_cores && std::find(thread_counts.begin(), thread_counts.end(), t) == thread_counts.end())
            thread_counts.push_back(t);

    int total = 0, done = 0;
    for (auto s : sizes) for (auto k : kinds) for (auto p : pats)
        for (auto t : thread_counts) {
            if (t > max_cores || t <= 0) continue;
            ++total;
        }

    std::cerr << "Running " << total << " benchmark cases → " << out_path << "\n";

    for (auto s : sizes) {
        Params pr = get_params(s);
        for (auto k : kinds) {
            if (only && alloc_name(k) != filter) continue;
            for (auto p : pats) {
                for (auto t : thread_counts) {
                    if (t > max_cores || t <= 0) continue;

                    std::size_t iter, batch = 1;
                    switch (p) {
                    case Pattern::Hot:    iter = pr.hot_iter;   break;
                    case Pattern::Burst:  iter = pr.burst_iter; batch = pr.burst_batch; break;
                    case Pattern::Random: iter = pr.rand_iter;  break;
                    }

                    std::cerr << "  [" << ++done << "/" << total << "] "
                              << alloc_name(k) << ' ' << pattern_name(p) << ' '
                              << s << "B  t=" << t << " ... ";

                    run_for_size(s, k, p, static_cast<std::size_t>(t),
                                 iter, batch, out);
                    out.flush();
                    std::cerr << "done\n";
                }
            }
        }
    }

    out.close();
    std::cerr << "\nResults written to " << out_path << "\n";
    std::_Exit(0);
}
