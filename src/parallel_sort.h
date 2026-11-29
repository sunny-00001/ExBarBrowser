// 并行稳定排序：把 O(n log n) 的比较阶段摊到多核上。
//
// 【为什么需要】大目录（WinSxS 23080 项）的排序实测 170 ms，占"加载完成"这一拍
// 的 64%，而其中 165 ms 是 `StrCmpLogicalW` 本身（实测：换成 wcscmp 后同一目录
// 排序降到 5 ms 以内）。比较器是纯函数、且我们无法在不改变排序结果的前提下换掉
// 它（`StrCmpLogicalW` 用多级排序：连字符在初级权重里被忽略，"a-b" 排在 "ab"
// 之后靠的是"更长者更大"，扁平的字符权重表复现不了 —— 实测 28342 条真实文件名
// 上出现 23543 处排列差异）。所以唯一既零风险又有效的手段是并行。
//
// 【为什么输出与 std::stable_sort 逐字节一致】
//   ① 各段内部用 std::stable_sort（同一比较器、同一稳定性）；
//   ② 段间用 std::inplace_merge —— 它也是稳定的，且"左段元素优先"的判定与
//      std::stable_sort 内部的归并判定相同。
//   于是"相等元素的相对次序"在两级归并中都不变 ⇒ 最终排列与一次性串行
//   stable_sort 完全相同。这一点由 tmp_probe 的对拍验证（见 parallel_sort_test）。
//
// 【为什么不直接开满核】线程创建 + 归并的固定开销约 0.2 ms/线程，而每段至少要有
// 上千项才摊得平。所以：规模不够就串行；核数上限 4（再多的收益被归并的串行部分
// 吃掉，而 UI 线程还要留给绘制）。
#pragma once

#include <algorithm>
#include <cstddef>
#include <mutex>
#include <thread>
#include <vector>

namespace par {

// 低于这个规模串行更快（线程开销压不住）。
constexpr std::size_t kMinParallel = 4096;
// 每段至少这么多项，避免把 5000 项切成 4 段后每段只剩 1250 项、收益被归并吃掉。
constexpr std::size_t kMinPerChunk = 1024;
// 线程数上限。实测（16 逻辑核，28342 条真实文件名，QPC 取三次最好值）：
//   K=1 73.4ms / K=2 60.4 / K=4 38.9 / K=6 39.0 / K=8 23.7 / K=12 27.6
// 8 是拐点，再往上被归并的串行部分与内存带宽吃掉。核数不足时按
// hardware_concurrency 自动降。
constexpr std::size_t kMaxThreads = 8;

// 【同一时刻只允许一个并行排序】双栏下两个窗格会同时导航大目录。若各自开 8 个
// 线程，16 逻辑核被吃满 —— UI 线程（负责绘制/响应输入）跟着抢不到核，表现为
// "排序变快了，但界面更卡"。所以第二个调用方直接走串行：它本来就排在后面，
// 串行做完的时间与"和第一个抢核"差不多，而 UI 线程始终有核可用。
//
// 用 try_lock 而不是阻塞：这里绝不能等 —— 等就等于把 UI 线程挂住。
inline std::mutex& SortGate() {
    static std::mutex m;
    return m;
}

// 与 std::stable_sort(first, first + n, cmp) 结果完全一致，只是更快。
template <typename T, typename Cmp>
void StableSort(T* first, std::size_t n, Cmp cmp) {
    if (n < kMinParallel) {
        std::stable_sort(first, first + n, cmp);
        return;
    }
    std::size_t k = std::thread::hardware_concurrency();
    if (k == 0) k = 2;
    k = std::min(k, kMaxThreads);
    if (k > n / kMinPerChunk) k = n / kMinPerChunk;
    if (k < 2) {
        std::stable_sort(first, first + n, cmp);
        return;
    }
    // 抢不到闸就走串行（见 SortGate 的说明）。unique_lock 保证异常时也释放。
    std::unique_lock<std::mutex> gate(SortGate(), std::try_to_lock);
    if (!gate.owns_lock()) {
        std::stable_sort(first, first + n, cmp);
        return;
    }

    // 段边界：b[i] 是第 i 段的起点，b[k] == n。
    std::vector<std::size_t> b(k + 1);
    for (std::size_t i = 0; i <= k; ++i) b[i] = n * i / k;

    // 第 0 段留给调用线程，其余交给新线程。**线程起不来不能算失败**：起不来的段
    // 就地串行排掉，后面的归并照样能拼成整体有序，只是少用几个核。
    std::vector<std::thread> pool;
    std::size_t spawned = 0;
    try {
        pool.reserve(k - 1);
        for (std::size_t i = 1; i < k; ++i) {
            pool.emplace_back(
                [&, i] { std::stable_sort(first + b[i], first + b[i + 1], cmp); });
            ++spawned;
        }
    } catch (...) {
        // 记下已起的个数，剩下的走串行分支
    }
    std::stable_sort(first + b[0], first + b[1], cmp);
    for (std::size_t i = spawned + 1; i < k; ++i)
        std::stable_sort(first + b[i], first + b[i + 1], cmp);
    for (auto& t : pool)
        if (t.joinable()) t.join();

    // 两两归并（稳定）。宽度 1、2、4… 直到所有段并成一段。
    for (std::size_t w = 1; w < k; w *= 2) {
        for (std::size_t i = 0; i + w < k; i += 2 * w) {
            T* lo = first + b[i];
            T* mid = first + b[i + w];
            T* hi = first + b[std::min(i + 2 * w, k)];
            std::inplace_merge(lo, mid, hi, cmp);
        }
    }
}

}  // namespace par
