// 按目标像素取**真实尺寸**的图标位图（IShellItemImageFactory）。
//
// 【为什么从 icon_resolve.cpp 拆出来】那个文件已经 500+ 行，而这块是**另一套
// 生命周期契约**：HICON 缓存"只借不销毁、永不淘汰"（调用方跨帧持有句柄），
// 这里"有上限、会淘汰、借用期只有一次绘制"。两种契约写在一个文件里，读的人
// 很容易照着上面那段给下面也加"永不淘汰" —— 那就是 256KB × 几万项。
//
// 接口与借用契约见 icon_resolve.h 的 Sized()。
#include "icon_resolve.h"

#include <deque>
#include <unordered_map>

#include <shobjidl.h>  // IShellItemImageFactory / SIIGBF_ICONONLY

namespace ico {

namespace {

// 真实尺寸图标位图的缓存。键带像素档：同一路径的 96px 与 256px 是两张位图。
// 【为什么这里可以淘汰，而 HICON 缓存不行】HICON 的调用方会跨帧持有句柄
// （导航栏前导图标、状态栏图标），销毁别人手里的句柄会画错图甚至崩；
// 位图只有一个消费者（自绘列表的 Paint），借用期就是一次绘制，淘汰即安全。
struct SizedEntry {
    HBITMAP bmp = nullptr;
    int w = 0;
    int h = 0;
    int overlay = 0;
    // 非 0 = 取图失败的时刻。失败必须负缓存：绘制端每帧都会来问同一项，
    // 不记的话无权限/虚拟项会让 shell 查询按帧数重放（一屏 30 项 × 8 帧/秒）。
    unsigned long long failTick = 0;
};

// 失败项多久后允许重试。目录内容可能在这期间变得可取（权限授予、文件生成）。
constexpr unsigned long long kSizedFailRetryMs = 30000;

// ---- 分帧预算状态（只在 UI 线程用；绘制与轮询都在同一条线程上）----
int g_frameBudgetMs = 0;
unsigned long long g_frameDeadline = 0;
bool g_framePending = false;

// 256px 一枚 ≈ 256KB；192 项上限 ≈ 48MB 峰值，够覆盖两屏超大图标。
constexpr size_t kSizedCacheMax = 192;

std::unordered_map<std::wstring, SizedEntry>& SizedCache() {
    static std::unordered_map<std::wstring, SizedEntry> cache;
    return cache;
}

std::deque<std::wstring>& SizedOrder() {
    static std::deque<std::wstring> order;
    return order;
}

SizedEntry* FindEntry(const std::wstring& key) {
    auto& cache = SizedCache();
    const auto it = cache.find(key);
    return it == cache.end() ? nullptr : &it->second;
}

std::wstring MakeKey(const std::wstring& path, int px) {
    std::wstring key = std::to_wstring(px);
    key += L'|';
    key += path;
    return key;
}

}  // namespace

void TrimSizedCache() {
    for (const auto& kv : SizedCache())
        if (kv.second.bmp) DeleteObject(kv.second.bmp);
    SizedCache().clear();
    SizedOrder().clear();
}

HBITMAP Sized(const std::wstring& path, int px, int* outW, int* outH, int* overlayIndex) {
    if (outW) *outW = 0;
    if (outH) *outH = 0;
    if (overlayIndex) *overlayIndex = 0;
    if (path.empty() || px <= 0) return nullptr;

    const std::wstring key = MakeKey(path, px);
    auto& cache = SizedCache();
    auto& order = SizedOrder();
    // 表里已有一条**失败**记录且已过重试窗口 ⇒ 这次是重取。重取必须原地替换：
    // 再 emplace 一次不会覆盖旧 key，再 push 一次会让 order 里同一 key 出现两次
    // —— 淘汰时第一次 pop 就把刚拿到的位图删了，表现为"图标闪一下又变回占位"。
    bool isRetry = false;
    if (const SizedEntry* hit = FindEntry(key)) {
        if (hit->failTick && GetTickCount64() - hit->failTick < kSizedFailRetryMs)
            return nullptr;  // 负缓存未过期
        if (hit->bmp) {      // 成功项：直接给
            if (outW) *outW = hit->w;
            if (outH) *outH = hit->h;
            if (overlayIndex) *overlayIndex = hit->overlay;
            return hit->bmp;
        }
        isRetry = true;      // 失败记录已过期：往下重取，走原地替换
    }

    // 先腾位置再取图：取图失败时不留空壳，也不会让顺序表与映射表分叉。
    // 重取路径的 key 已在表里，不占新名额（腾了反而会误删别人的位图）。
    if (!isRetry) {
        while (order.size() >= kSizedCacheMax) {
            const std::wstring victim = order.front();
            order.pop_front();
            if (const auto vit = cache.find(victim); vit != cache.end()) {
                if (vit->second.bmp) DeleteObject(vit->second.bmp);
                cache.erase(vit);
            }
        }
    }

    // 覆盖索引只能从 SHGetFileInfo 的 iIcon 高 8 位拿（GetImage 不带徽标）。
    // 与基图标是两次查询，但第二档起就走缓存，只付一次。
    int overlay = 0;
    SHFILEINFOW sfi{};
    if (SHGetFileInfoW(path.c_str(), 0, &sfi, sizeof(sfi),
                       SHGFI_SYSICONINDEX | SHGFI_OVERLAYINDEX))
        overlay = static_cast<int>(sfi.iIcon >> 24);

    HBITMAP bmp = nullptr;
    IShellItemImageFactory* factory = nullptr;
    if (SUCCEEDED(SHCreateItemFromParsingName(path.c_str(), nullptr,
                                             IID_PPV_ARGS(&factory))) &&
        factory) {
        const SIZE want{px, px};
        if (FAILED(factory->GetImage(want, SIIGBF_ICONONLY | SIIGBF_BIGGERSIZEOK, &bmp)))
            bmp = nullptr;
        factory->Release();
    }
    if (!bmp) {
        // 失败也入表（空位图 + 时刻），并占一个淘汰名额，防止"坏项"把
        // 好项挤出缓存 —— 它们同样消耗调用方的绘制预算。
        // 重取失败只刷新时刻，不再入表（key 与 order 位置都已存在）。
        if (isRetry) {
            if (SizedEntry* e = FindEntry(key)) {
                e->failTick = GetTickCount64();
                e->overlay = overlay;
            }
        } else {
            cache.emplace(key, SizedEntry{nullptr, 0, 0, overlay, GetTickCount64()});
            order.push_back(key);
        }
        return nullptr;
    }

    BITMAP bm{};
    if (GetObjectW(bmp, sizeof(bm), &bm) != sizeof(bm)) {
        bm.bmWidth = px;
        bm.bmHeight = px;
    }
    const int w = bm.bmWidth;
    const int h = bm.bmHeight;
    if (isRetry) {
        // 原地填回（不新增 key、不动 order 位置）：这条 key 的顺序位次按首次
        // 失败时算，偏保守但绝不会出现"重复 key 被自己的淘汰删掉"。
        if (SizedEntry* e = FindEntry(key)) {
            e->bmp = bmp;
            e->w = w;
            e->h = h;
            e->overlay = overlay;
            e->failTick = 0;
        } else {  // 理论上到不了；兜底成新条目，别把位图漏掉
            cache.emplace(key, SizedEntry{bmp, w, h, overlay, 0});
            order.push_back(key);
        }
    } else {
        cache.emplace(key, SizedEntry{bmp, w, h, overlay, 0});
        order.push_back(key);
    }
    if (outW) *outW = w;
    if (outH) *outH = h;
    if (overlayIndex) *overlayIndex = overlay;
    return bmp;
}

void BeginSizedFrame(int budgetMs) {
    g_frameBudgetMs = budgetMs;
    g_frameDeadline = budgetMs > 0
        ? GetTickCount64() + static_cast<unsigned long long>(budgetMs) : 0;
    g_framePending = false;
}

bool SizedPending() { return g_framePending; }

HBITMAP SizedCached(const std::wstring& path, int px, int* outW, int* outH,
                    int* overlayIndex) {
    if (outW) *outW = 0;
    if (outH) *outH = 0;
    if (overlayIndex) *overlayIndex = 0;
    if (path.empty() || px <= 0) return nullptr;
    const SizedEntry* hit = FindEntry(MakeKey(path, px));
    if (!hit || !hit->bmp) return nullptr;
    if (outW) *outW = hit->w;
    if (outH) *outH = hit->h;
    if (overlayIndex) *overlayIndex = hit->overlay;
    return hit->bmp;
}

HBITMAP SizedFrame(const std::wstring& path, int px, int* outW, int* outH,
                   int* overlayIndex) {
    if (HBITMAP bmp = SizedCached(path, px, outW, outH, overlayIndex)) return bmp;
    // 预算用完：这一项留给下一帧。**不**调 Sized —— 那是本帧最贵的操作。
    if (g_frameDeadline && GetTickCount64() >= g_frameDeadline) {
        g_framePending = true;
        if (outW) *outW = 0;
        if (outH) *outH = 0;
        if (overlayIndex) *overlayIndex = 0;
        return nullptr;
    }
    return Sized(path, px, outW, outH, overlayIndex);
}

}  // namespace ico
