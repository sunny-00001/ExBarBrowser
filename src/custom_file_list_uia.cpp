// 自绘文件列表的 UIA（无障碍）接入。
//
// 【为什么这么短】provider 本体在 tab_uia.cpp —— 它早就是"自绘条目容器"的通用
// 实现（Traits 参数化），标签栏与书签栏共用。本控件只是第三个宿主，所以这里
// 只放两样东西：
//   1. 一份 Traits（根名 / List 控件类型 / automationId 前缀 / 多选）；
//   2. CustomFileListView::OnUiaMessage —— provider 的查询落到成员上的那一端。
//
// 【为什么查询入口是成员函数而不是自由函数】provider 在 UIA 的线程上跑，
// 它要的每一样东西（items_ / selectedPaths_ / focusPath_ / 行几何）都是私有成员。
// 走 SendMessage 回 UI 线程后，只有成员函数能直接回答；写成自由函数就得把
// 这些东西逐个开成 public，等于为了 UIA 把封装拆掉。
//
// 【列值走 ItemStatus，不做单元格子元素树】读屏软件读列表项时念的是
// Name + ItemStatus，把"类型 · 大小 · 修改时间"拼成一句就够它念出列值。
// 做成每格一个 Text 子元素要 Item→Cell 两层 provider（各自实现 Fragment 的
// 父/子/兄弟导航与边界），体量翻倍，而 NVDA/Narrator 对列表项的默认朗读
// 并不遍历子格。将来若要支持"按列导航"，补 CellProvider 是纯增量改动 ——
// 现在这版先把"读得到行、读得到选中态、能选中、能打开"做对。
#include "custom_file_list.h"
#include "tab_uia.h"

namespace {

// "类型 · 大小 · 修改时间"，跳过空段（文件夹没有大小）。
// 分隔符用中点而不是逗号：读屏会把逗号念成停顿，句子里再套一句很吵。
std::wstring StatusText(const CustomFileListView::Item& it) {
    std::wstring s;
    auto add = [&s](const std::wstring& part) {
        if (part.empty()) return;
        if (!s.empty()) s += L" · ";
        s += part;
    };
    add(it.type);
    add(it.sizeText);
    add(it.dateText);
    return s;
}

}  // namespace

LRESULT CustomFileListView::OnUiaMessage(UINT msg, WPARAM wParam, LPARAM lParam) {
    if (msg == WM_GETOBJECT) {
        uia::Traits t;
        t.rootName = L"文件列表";
        // 根是 List、行是 ListItem：写成标签栏那套（Tab/TabItem）会让读屏
        // 把文件区念成"标签栏，12 个标签页"。
        t.rootControlType = 50008;   // UIA_ListControlTypeId
        t.itemControlType = 50007;   // UIA_ListItemControlTypeId
        t.automationPrefix = L"file.";
        t.multiSelect = true;        // Ctrl/Shift 与框选都支持
        t.owner = this;
        return uia::HandleGetObject(t, hwnd_, wParam, lParam);
    }

    if (msg == uia::kMsgCount) return static_cast<LRESULT>(items_.size());

    if (msg == uia::kMsgItem) {
        auto* out = reinterpret_cast<uia::ItemInfo*>(lParam);
        if (!out) return 0;
        *out = uia::ItemInfo{};
        const int idx = static_cast<int>(wParam);
        if (idx < 0 || idx >= static_cast<int>(items_.size())) return 0;
        const Item& it = items_[static_cast<size_t>(idx)];
        // 行矩形只给可见行：滚出视口的返回空矩形，否则
        // ElementProviderFromPoint 会把屏幕外的行也判成"点在这儿"。
        // 与 PaintRows 同一份几何（HeaderHeight + (行下标 - scroll_) * RowHeight）；
        // UIA 的 idx 是**项**下标，分组开启后要换成行下标再算 y。
        RECT client{};
        GetClientRect(hwnd_, &client);
        const int rh = RowHeight();
        const int y = HeaderHeight() + (RowOfItem(idx) - scroll_) * rh;
        RECT row{};
        if (y + rh > HeaderHeight() && y < client.bottom)
            row = RECT{client.left, y, client.right, y + rh};
        out->name = it.name;
        out->path = it.path;
        // 稳定身份就是路径：重排/筛选/滚动都不变（改名之后它确实是另一项）。
        out->id = it.path;
        out->status = StatusText(it);
        out->rect = row;
        out->selected = selectedPaths_.count(it.path) != 0;
        out->focused = (it.path == focusPath_) ? 1 : 0;
        return 1;
    }

    const int idx = static_cast<int>(wParam);
    if (idx < 0 || idx >= static_cast<int>(items_.size())) return 0;
    const std::wstring& path = items_[static_cast<size_t>(idx)].path;

    // 单选替换：与鼠标单击同一条语义（清空再选这一项，并回写 shell）。
    if (msg == uia::kMsgSelect) {
        SelectAt(idx, false, false);
        return 0;
    }
    // 只移焦点行：UIA 的 SetFocus。**不能**转成 SelectAt —— 多选列表里
    // "焦点在这儿"不等于"这一项被选中"，而且 UIA 客户端在 AddToSelection
    // 之前就会先调 SetFocus，做成单选替换会把加选变成空操作（见 tab_uia.h）。
    if (msg == uia::kMsgFocus) {
        focusPath_ = path;
        ScrollRowIntoView(idx);
        // 这里在 UI 线程上（SendMessage 回到本窗口的线程），SetFocus 才真的生效；
        // provider 那边对别的线程的窗口调 ::SetFocus 是空操作。
        if (hwnd_ && IsWindow(hwnd_)) {
            ::SetFocus(hwnd_);
            InvalidateRect(hwnd_, nullptr, FALSE);
        }
        // 焦点真的落到本窗格了 ⇒ 活动窗格也要跟着走。与鼠标单击同一条：
        // SelectAt 末尾就是调 activateFn_。双栏时读屏把焦点送进"非活动窗格"的
        // 某一行，若不报激活，App 的 activePane 会一直停在旧窗格（侧栏/状态栏/
        // 后续命令的作用对象全是错的）。
        if (activateFn_) activateFn_();
        return 0;
    }
    // 激活 = 默认动作 = 打开（与双击同一条语义）。UIA 规范里 Select 与 Invoke
    // 是两件事：读屏用户"激活一个文件"必须真的打开它，不能只把焦点移过去。
    if (msg == uia::kMsgInvoke) {
        OpenItem(idx);
        return 0;
    }
    // 多选容器的置位/清位。**不能**转成 SelectAt(idx, ctrl=true)：那是 ctrl+点击
    // 的**切换**语义，在已选中项上会把人家取消掉。
    if (msg == uia::kMsgAddSelect || msg == uia::kMsgRemoveSelect) {
        const bool want = (msg == uia::kMsgAddSelect);
        if (want == (selectedPaths_.count(path) != 0)) return 0;  // 已经是目标状态
        if (want) {
            selectedPaths_.insert(path);
            focusPath_ = path;
            anchorPath_ = path;
        } else {
            selectedPaths_.erase(path);
            if (focusPath_ == path) focusPath_.clear();
            // 与 add 分支对称：锚点项被减选后若不清，下一次 Shift+点的区间起点
            // 会落到一个已不在选中集里的陈旧路径上（SelectAt 的 anchor 语义）。
            if (anchorPath_ == path) anchorPath_.clear();
        }
        // 回写 shell：选中真相只有一份（见 custom_file_list_sync.cpp）。
        NotifySelection();
        if (hwnd_ && IsWindow(hwnd_)) InvalidateRect(hwnd_, nullptr, FALSE);
        return 0;
    }
    return 0;
}
