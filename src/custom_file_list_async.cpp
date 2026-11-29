// 自绘文件列表的异步枚举登记表实现。
// worker 本体与完成回填都在 custom_file_list_load.cpp —— 判据锚点
// （check_cfl_doc 的 LoadItems 签名 / allItems_ = items_ / it.rawName = fd.cFileName）
// 钉在那边，登记表只管代次与存活。
#include "custom_file_list_async.h"

#include "custom_file_list.h"
#include "icon_resolve.h"  // ico::CachedEx（启动期预取用）

#include <map>

namespace {

struct AsyncState {
    unsigned gen = 0;      // 完成回交携带代号，不符即丢弃（换目录/重载/销毁都 ++）
    bool loading = false;  // 在途标志（占位绘制 / 选中同步守卫读）
    std::shared_ptr<std::atomic<bool>> alive =
        std::make_shared<std::atomic<bool>>(true);
    // "外部改动重载"的收尾参数（原 ReloadAfterExternalChange 的剪枝/夹取语义）。
    bool reloadKeep = false;
    std::set<std::wstring> keepSel;
    int keepScroll = 0;
};

// 按 view 指针登记。只在 UI 线程读写：worker 只持有 alive 的 shared_ptr 拷贝
// 与值拷贝，从不回头查表 —— 表里挂着悬垂键也不会被 worker 碰到。
// （容器值语义：map 下标插入的 AsyncState 自带成员初始化，alive 非空。）
std::map<const CustomFileListView*, AsyncState>& Registry() {
    static std::map<const CustomFileListView*, AsyncState> m;
    return m;
}

AsyncState* Find(const CustomFileListView* view) {
    const auto it = Registry().find(view);
    return it == Registry().end() ? nullptr : &it->second;
}

}  // namespace

bool CustomFileListLoading(const CustomFileListView* view) {
    const AsyncState* st = Find(view);
    return st && st->loading;
}

bool CustomFileListAnyLoading() {
    for (const auto& kv : Registry())
        if (kv.second.loading) return true;
    return false;
}

namespace {

// 启动期泵只许派发的消息号段：自绘文件列表那一族。
// 0x60 DirChanged / 0x61 SizesUpdated / 0x62 LoadDone / 0x63 DirAttrs
// 都落在 [0x60, 0x63] 闭区间内。
//
// 【为什么不能裸派】主循环对三类消息有专门处理，泵里一律 DispatchMessageW
// 会全部绕过：
//   · kbhook::kKeyMsg：lParam 是 new 出来的 KeyEvent*，主循环用
//     unique_ptr 接管释放。泵里没人接管 = 泄漏，而且那个键被静默丢弃
//     （钩子已经吞了它，却没交给输入路由）。
//   · WM_QUIT：PM_REMOVE 一摘就没了，泵返回后 GetMessageW 永远收不到 0
//     —— 启动期被要求退出就退不出去。
//   · 输入类（WM_KEYDOWN / WM_CHAR / WM_MOUSEWHEEL）：主循环要先经
//     input_.HandleKey / HandleChar / HandleWheel / bookmarkBar_ /
//     HandleCustomWheel 转交。
//
// 它们留在队列里不损一点：ShowWindow 之后的 GetMessageW 照旧把它们取走并按
// 原有逻辑处理，消息不会丢，只是晚几毫秒。
constexpr UINT kPumpMsgFirst = kMsgCustomListDirChanged;  // WM_APP + 0x60
constexpr UINT kPumpMsgLast = kMsgCustomListDirAttrs;     // WM_APP + 0x63

// 排障开关：设 EXBARBROWSER_NO_PREFETCH=1 关掉首帧预取。
//
// 【为什么留这个开关】预取是"用窗口出现时刻换首帧完整度"的权衡，哪边划算
// 取决于机器：冷缓存 7.74 ms/项，热缓存可能只要 0.3 ms。留一个不重编就能
// A/B 的开关，比在注释里争论"该不该预取"有用 —— 实测数据说话。
bool PrefetchEnabled() {
    wchar_t v[8] = L"";
    const DWORD n = GetEnvironmentVariableW(L"EXBARBROWSER_NO_PREFETCH", v, 8);
    return n == 0 || (v[0] == L'0' && v[1] == 0);
}

// 启动期图标预取：把首帧要画的图标提前放进 ico 缓存。
//
// 【为什么值得】首帧绘制时每行一次 ico::CachedEx，而冷 miss 是一次
// SHGetFileInfo（实测 7.74 ms/项，26 行约 200 ms）。这 200 ms 原本落在
// UpdateWindow 里 —— 也就是**窗口已经可见之后**才画，用户看到的是"窗口
// 出来了、图标还在陆续出现"。挪到这里：窗口还没 ShowWindow，用户看不见，
// 但同一份工作已经从"可见期"移到了"不可见期"，总时间不变而首帧变完整。
//
// 【为什么用剩余预算】泵的上限 maxMs 是"等枚举"的预算，预取不该无限延长
// 它 —— 慢盘上枚举已经顶满时，这里就一个都不取，宁可首帧慢一点，也不能
// 把"窗口出现"再往后推 200 ms。
//
// 【为什么只取第一个非 loading 的 view】启动期只有一个标签、一个列表；
// 多列表时用户也只看得见活动那个，给每个都取一遍纯属浪费。
void PrefetchFirstScreenIcons(ULONGLONG deadline) {
    for (const auto& kv : Registry()) {
        if (kv.second.loading) continue;
        const CustomFileListView* view = kv.first;
        const unsigned n = view->itemCount();
        // 首帧画的就是可见行：PaintRows 的 last = first + VisibleRows() + 1，
        // 而启动期滚动位置恒为 0。**不硬编码行数** —— 一屏多少行随窗口高度、
        // DPI、行高变，写死 32 会在 4K 上取不够、在小窗上多取（每多取一项
        // 就是一次 7.74 ms 的 SHGetFileInfo，白花在用户看不见的地方）。
        int vis = view->VisibleRows();
        // 【回退判据是 1 而不是 0】VisibleRows() 的实现是
        // `max(1, 可用高 / 行高)` —— **恒 ≥ 1**，窗口还没尺寸时它返回 1 而不是 0。
        // 所以原来写的 `if (vis <= 0)` 是一次都不会执行的死代码：真到没尺寸那天，
        // 这里会拿着 1 去算 limit=2，只预取两个图标，而注释还宣称"已保守回退"。
        // 正常启动路径上 Layout() 在 PumpUntilIdle 之前已经跑过，vis 是真值
        // （实测约 26 行）；这一句只兜"顺序将来被改动"那一种情况。
        if (vis <= 1) vis = 26;  // 713 px / 27 px
        unsigned limit = static_cast<unsigned>(vis) + 1;
        if (limit > n) limit = n;
        for (unsigned i = 0; i < limit; ++i) {
            if (GetTickCount64() >= deadline) return;
            ico::CachedEx(view->ItemAt(static_cast<int>(i)).path, true, nullptr);
        }
        return;
    }
}

}  // namespace

void CustomFileListPumpUntilIdle(int maxMs) {
    const ULONGLONG span = static_cast<ULONGLONG>(maxMs < 0 ? 0 : maxMs);
    const ULONGLONG deadline = GetTickCount64() + span;
    MSG msg;
    for (;;) {
        if (!CustomFileListAnyLoading()) {
            // 枚举已完成、items_ 已就位 —— 正是预取的最佳时机（数据齐了、
            // 窗口还没显示）。超出上限就不取：宁可首帧慢，不把窗口往后推。
            if (GetTickCount64() < deadline && PrefetchEnabled()) PrefetchFirstScreenIcons(deadline);
            return;
        }
        if (GetTickCount64() >= deadline) return;
        // 退出意图提前收摊：只看不摘。摘走就没人再看到它了 —— 主循环的
        // GetMessageW 必须还能拿到 0，否则进程退不出去（那是本函数第一版
        // 的 bug）。
        if (PeekMessageW(&msg, nullptr, WM_QUIT, WM_QUIT, PM_NOREMOVE)) return;
        // 号段过滤是 PeekMessage 的本分事：段内的取出，段外的原地不动。
        // 不能改成"PM_NOREMOVE 看队首"——队首一旦不是自己的就再也够不到后面
        // 的 LoadDone，泵会一直空转到上限。
        // 本族都是 PostMessage 的窗口消息，不需要 TranslateMessage（那是给
        // WM_KEYDOWN 生成 WM_CHAR 用的）。
        while (PeekMessageW(&msg, nullptr, kPumpMsgFirst, kPumpMsgLast, PM_REMOVE))
            DispatchMessageW(&msg);
        // 不用 GetMessage：队列一空它就把线程挂起，而"枚举完成"是另一条线程
        // PostMessage 过来的，挂起期间收不到也没人叫醒。Sleep(1) 让出 CPU，
        // 同时保证上限内必定返回（无 timeBeginPeriod 时实际粒度约 15 ms，
        // 300 ms 上限下够用）。
        Sleep(1);
    }
}

void CustomFileListAsyncBegin(CustomFileListView* view, bool reloadKeep,
                              std::set<std::wstring> keepSel, int keepScroll) {
    AsyncState& st = Registry()[view];
    if (st.alive) st.alive->store(false);  // 旧代 worker 尽早收摊（枚举循环里就退）
    st.alive = std::make_shared<std::atomic<bool>>(true);
    ++st.gen;
    st.loading = false;
    st.reloadKeep = reloadKeep;
    st.keepSel = std::move(keepSel);
    st.keepScroll = keepScroll;
}

bool CustomFileListAsyncToken(const CustomFileListView* view, unsigned* gen,
                              std::shared_ptr<std::atomic<bool>>* alive) {
    const AsyncState* st = Find(view);
    if (!st || !st->alive) return false;
    *gen = st->gen;
    *alive = st->alive;
    return true;
}

void CustomFileListAsyncMarkLoading(const CustomFileListView* view) {
    if (AsyncState* st = Find(view)) st->loading = true;
}

void CustomFileListAsyncClearLoading(const CustomFileListView* view) {
    if (AsyncState* st = Find(view)) st->loading = false;
}

bool CustomFileListAsyncFinish(const CustomFileListView* view, unsigned gen,
                               bool* reloadKeep, std::set<std::wstring>* keepSel,
                               int* keepScroll) {
    AsyncState* st = Find(view);
    if (!st || st->gen != gen) return false;  // 旧代：丢弃（含销户后的迟到回交）
    st->loading = false;
    *reloadKeep = st->reloadKeep;
    *keepSel = std::move(st->keepSel);
    st->keepSel.clear();
    *keepScroll = st->keepScroll;
    return true;
}

void CustomFileListAsyncStop(const CustomFileListView* view) {
    if (AsyncState* st = Find(view)) {
        st->alive->store(false);
        st->loading = false;
    }
    Registry().erase(view);
}
