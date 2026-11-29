// 自绘文件列表：就地重命名。
//
// 【要解决的问题】`file.rename` 走 `shellops::InvokeSelectionVerb(v, hwnd_, "rename")`，
// shell 把重命名编辑框建在 **DefView 里面**。而本控件是盖在 DefView 上的 HWND_TOP
// 兄弟窗口 —— 那个编辑框在自绘层下面：看不见、点不到、拿不到焦点，用户只能盲打。
// 所以只要自绘层开着，F2 就等于"改名但看不见在改什么"。
//
// 【做法】自己开一个 EDIT 子窗口贴在目标行的文件名文字上（**贴着文字长的小框**，不是
// 占满名称格 —— 照 Explorer / Directory Opus 的样子，见下面的几何常量），Enter 提交、Esc 取消。
// 三条纪律：
//   1. **不自己落盘**：提交走 `fs.rename`（`RenameTo` + `FOF_ALLOWUNDO` + 撤销记账 +
//      失败分类），全工程唯一一份。编辑框只收字符串。
//   2. **不抢 shell 的活**：本层不接（未启用 / 多选 / 不是文件系统目录）就返回 false，
//      由调用方原样回落到 shell 的 rename 动词 —— 两条路都还在，只是各管一段。
//   3. **编辑框不能浮在别的行上**：目标行被滚出视口就收摊，否则"看起来在改 A、
//      提交的是 B"。
//
// 【为什么编辑框用原生 EDIT 而不是自绘】输入法、选中、光标、剪贴板、无障碍
// 全是系统白送的；自绘一个文本编辑器等于把这些重做一遍还做不全。配色由父窗口的
// WM_CTLCOLOREDIT 交回（与导航栏地址框同一份主题令牌），外观不会突兀。
// 另外 InputRouter 对 `EDIT` 类名的焦点有 `inEdit` 放行表（见 input_router.cpp），
// 敲字母不会被当成热键/序列键 —— 这一点是"用原生 EDIT"的硬理由。
//
// 【为什么必须走 ui::edit 而不是裸 CreateWindowExW】**单行 EDIT 的文字恒贴客户区
// 顶**：`EM_POSFROMCHAR` 量到的 y 恒为 0，`EM_SETRECT` 对单行无效，挪窗口只能在
// "上宽下窄 / 上窄下宽"之间翻 —— 结果就是本控件第一版的样子：字比相邻行高一截，
// 看着像没对齐。Windows 唯一能精确指定文字行位置的公开机制是多行 EDIT 的
// `EM_SETRECT`，所以地址框/搜索框/设置项共用 `ui::edit`（`ES_MULTILINE` 取这个
// 能力，`ES_AUTOHSCROLL` 保证不真换行）。改名框没有理由自己再写一份。
// 代价：多行 EDIT 会吃 Enter / Tab，必须由 RenameEditSub 拦下（见下）。
#include "custom_file_list.h"

#include "centered_edit.h"
#include "custom_file_list_tree.h"   // kTreeSlot96：文字锚点要跳过折叠按钮槽
#include "custom_file_list_grid.h"   // GridCellRect：网格档名称区几何与绘制同源
#include "log.h"
#include "nav_metrics.h"
#include "str.h"
#include "ui_draw.h"

#include <commctrl.h>

namespace {

// 子类化 id：同一窗口只装一次，重装会返回 FALSE。
constexpr UINT_PTR kRenameSub = 0x4C53;

// 改名框相对文字的内缩（96dpi）。**照 Explorer / Directory Opus 的样子**：框**贴着
// 文字长**，四周只留一点点白 —— 不是占满整个名称列、也不是占满整行高。两张参考图
// 的共同点：框比行矮（行底色在框上下各露一条）、框比列窄（日期列不被压住）。
constexpr int kRenamePadH96 = 3;    // 左右：边框到文字
constexpr int kRenamePadV96 = 1;    // 上下：边框到文字行
constexpr int kRenameMinW96 = 44;   // 名字极短时也要有个能看见的框

// 主名与扩展名的分界：最后一个点，且不在首位（".gitignore" 整个都是主名）。
// 与 Explorer 同口径 —— 编辑框里放**原始文件名**，只选中主名：
// 用户直接敲就把主名换掉、扩展名保留（"改前半段"是最常见的意图）。
size_t BaseNameLength(const std::wstring& raw) {
    const size_t dot = raw.rfind(L'.');
    if (dot == std::wstring::npos || dot == 0) return raw.size();
    return dot;
}

std::wstring LeafName(const std::wstring& path) {
    const size_t cut = path.find_last_of(L"\\/");
    return cut == std::wstring::npos ? path : path.substr(cut + 1);
}

// 就地改名框的量算：文字行高 + 名字宽度。两者都取自同一份字体度量 —— 行高决定文字
// 的垂直位置（必须与 `PaintRows` 的 `DT_VCENTER` 同基线），宽度决定框的大小（框要
// 贴着文字，不是占满整列）。
struct RenameMetrics {
    int lineH = 0;
    int textW = 0;
};

RenameMetrics MeasureRename(const Theme& theme, HWND parent, const std::wstring& name) {
    RenameMetrics m;
    m.lineH = theme.S(kTextLineH96);   // 取不到 DC 时的退化值（字体实测行高）
    if (HDC dc = GetDC(parent)) {
        m.lineH = ui::EditLineHeight(dc, theme.font, m.lineH);
        m.textW = ui::MeasureText(dc, theme.font, name);
        ReleaseDC(parent, dc);
    }
    // 量不出宽度（几乎不可能）时框会退化成最小宽，仍可用 —— 但绝不会变成 0 宽。
    return m;
}

// 只拦"必然失败"的字符。重名 / 被占用 / 权限不足一律交给 `fs.rename` 的 why ——
// 那才是权威判据，这里再判一遍就是两套真相，且必然有一边先过期。
bool ValidNameChars(const std::wstring& name, std::wstring* why) {
    static const wchar_t* const kBad = L"\\/:*?\"<>|";
    if (name.empty()) {
        if (why) *why = L"名字不能为空。";
        return false;
    }
    if (name.find_first_of(kBad) != std::wstring::npos) {
        if (why) *why = std::wstring(L"名字里不能有这些字符：") + kBad;
        return false;
    }
    // 控制字符（含换行/制表）。**这条是多行 EDIT 带出来的**：编辑框为了垂直居中
    // 用了 ES_MULTILINE，粘贴一段多行文本进去就会把 \r\n 一起带进名字里，而
    // Windows 对 0x00-0x1F 一律拒绝 —— 与其让用户看到一个看不懂的 shell 报错，
    // 不如在这里就说清楚。
    for (wchar_t c : name) {
        if (c < 0x20) {
            if (why) *why = L"名字里不能有换行、制表符这类控制字符。";
            return false;
        }
    }
    // Windows 会把结尾的空格/点静默裁掉 —— 用户看到的和落盘的不是同一个名字，
    // 这种"成功但结果不同"比直接拒绝更伤人。
    if (name.back() == L' ' || name.back() == L'.') {
        if (why) *why = L"名字不能以空格或点结尾（Windows 会把它裁掉）。";
        return false;
    }
    return true;
}

}  // namespace

LRESULT CALLBACK CustomFileListView::RenameEditSub(HWND h, UINT m, WPARAM w, LPARAM l,
                                                  UINT_PTR id, DWORD_PTR ref) {
    auto* self = reinterpret_cast<CustomFileListView*>(ref);
    if (!self) return DefSubclassProc(h, m, w, l);
    switch (m) {
        case WM_KEYDOWN:
            if (w == VK_RETURN) {
                self->CommitRename(false);
                return 0;
            }
            if (w == VK_ESCAPE) {
                self->EndRenameEdit();
                return 0;
            }
            if (w == VK_TAB) {
                // 多行 EDIT 默认把 Tab 当"插入制表符"，而制表符在文件名里是非法的。
                // Tab = 提交并离开：与 WM_KILLFOCUS 同走静默口径 —— 名字非法就放弃
                // 编辑、落盘失败只记日志，绝不弹模态框再把焦点抢回编辑框（否则按 Tab
                // 想离开的人反被困住）。只有 Enter 才是"允许弹框纠正"的提交。
                self->CommitRename(true);
                return 0;
            }
            // 编辑期间不接管其它键：方向键/Home/End/Delete 由 EDIT 自己处理，
            // 这里是文本框，不是列表。
            break;
        case WM_CHAR:
            // 多行 EDIT 收到 \r 会**真的换行**（单行时只是 beep）。Enter/Tab 已经
            // 在 WM_KEYDOWN 里处理掉了，这里再把字符咽一遍，防止输入法或长按
            // 之类的路径绕过 WM_KEYDOWN 直接投递字符。
            if (w == L'\r' || w == L'\n' || w == L'\t') return 0;
            break;
        case WM_KILLFOCUS:
            // 点别处 = 提交（与 Explorer 一致）。destroy 自身也会派发这条消息，
            // 那时 renameEdit_ 已经是空，CommitRename 会直接返回。
            self->CommitRename(true);
            break;
        case WM_NCDESTROY:
            RemoveWindowSubclass(h, &CustomFileListView::RenameEditSub, id);
            break;
        default:
            break;
    }
    return DefSubclassProc(h, m, w, l);
}

bool CustomFileListView::BeginRename() {
    if (!hwnd_ || !IsWindow(hwnd_) || renameEdit_) return false;
    // 自绘层没盖着（开关关掉 / 当前目录不可枚举，窗口被隐藏）时不要接：
    // 那种情形下 shell 自己的重命名框是看得见的，走 shell 那条路才对。
    if (!visible_ || !contentOk_) return false;
    // 与 `file.rename` 同口径：只改"唯一选中的那一项"。多选时交回 shell ——
    // 两条路对同一个动作给出不同语义，比"这一条不支持"更糟。
    if (selectedPaths_.size() != 1) return false;
    const std::wstring target = *selectedPaths_.begin();
    const int idx = IndexOfPath(target);
    if (idx < 0) return false;

    // 先滚进视口：编辑框是子窗口，行在视口外它就会落在客户区外面（看不见）。
    // 滚动量是**行**下标，idx 是项下标 —— 分组开启后两者不等，必须换算。
    const int vis = VisibleRows();
    const int row = RowOfItem(idx);
    if (row >= 0) {
        if (row < scroll_) scroll_ = row;
        if (row >= scroll_ + vis) scroll_ = row - vis + 1;
    }
    NormalizeScroll();

    const Item& it = items_[static_cast<size_t>(idx)];
    renamePath_ = target;
    // 共享组件（与地址框/搜索框/设置项同一份）：ES_MULTILINE + EM_SETRECT 才能
    // 把文字行放到行高的垂直正中。它刻意不设 WS_VISIBLE（地址框只在编辑态露），
    // 显示时机由这里给 —— 摆好位再 ShowWindow，否则会先在 (0,0) 闪一下。
    renameEdit_ = ui::edit::Create(hwnd_, theme_);
    if (!renameEdit_) {
        renamePath_.clear();
        LogDbg(L"[customlist] 就地改名：创建编辑框失败（err=%lu）", GetLastError());
        return false;
    }
    SetWindowTextW(renameEdit_, it.rawName.c_str());
    // 深色主题下光标/选中高亮也要跟着换；只靠父窗口的 WM_CTLCOLOREDIT 只管
    // 背景与文字色，控件自身的视觉样式还是系统浅色。
    ui::edit::ApplyTheme(renameEdit_, theme_.dark);
    if (!SetWindowSubclass(renameEdit_, &CustomFileListView::RenameEditSub, kRenameSub,
                           reinterpret_cast<DWORD_PTR>(this))) {
        // 子类化失败 = Enter/Esc 都不生效，编辑框就成了一个"能敲字但提交不了"的假控件。
        // 宁可收掉、回落到 shell 动词，也不要留一个看起来能用实际没用的框。
        LogDbg(L"[customlist] 就地改名：子类化失败（err=%lu）", GetLastError());
        EndRenameEdit();
        return false;
    }
    LayoutRenameEdit();
    ShowWindow(renameEdit_, SW_SHOW);
    InvalidateRect(hwnd_, nullptr, FALSE);
    SetFocus(renameEdit_);
    // 只选中主名，扩展名留给用户（直接敲 = 换主名，敲点再敲 = 换扩展名）。
    SendMessageW(renameEdit_, EM_SETSEL, 0, static_cast<LPARAM>(BaseNameLength(it.rawName)));
    return true;
}

void CustomFileListView::LayoutRenameEdit() {
    if (!renameEdit_) return;
    const int idx = IndexOfPath(renamePath_);
    if (idx < 0) {   // 这一行没了（外部删掉/筛选掉了）：收摊，别改错东西。
        EndRenameEdit();
        return;
    }
    const int vis = VisibleRows();
    const int row = RowOfItem(idx);
    if (row < 0 || row < scroll_ || row >= scroll_ + vis) {   // 滚出视口：浮在别的行上等于骗人
        EndRenameEdit();
        return;
    }
    const int pad = TextPadding();
    const Item& it = items_[static_cast<size_t>(idx)];
    const RenameMetrics m = MeasureRename(theme_, hwnd_, it.rawName);
    const int hPad = theme_.S(kRenamePadH96) + 1;   // +1 = 边框
    const int vPad = theme_.S(kRenamePadV96) + 1;   // +1 = 边框

    // 名称文字所在的矩形 + 框可延伸的左右边界。两种视图几何完全不同源：
    //   · 详细信息档：PaintRows 的 kName 格（让开折叠槽与图标）；
    //   · 网格/列表/平铺/内容档：PaintGridCells 的 nameRect 口径。
    // 拿详细信息档的列几何去摆网格档的框，框会飘到窗口左侧、盖在别的格子上，
    // 而提交时改的是焦点项 —— 所见非所得。
    RECT nameArea{};
    int frameL = 0;
    int frameR = 0;
    if (viewMode_ != 5) {
        const customlist::GridLayout g =
            customlist::LayoutForMode(viewMode_, theme_.dpi, ContentWidth());
        RECT rc{};
        if (hwnd_ && IsWindow(hwnd_)) GetClientRect(hwnd_, &rc);
        const int col = g.perRow > 0 ? idx % g.perRow : 0;
        const RECT cell = customlist::GridCellRect(g, row, col, rc.left, rc.top, scroll_,
                                                   ContentWidth());
        // 与 PaintGridCells 的 iconSlot/nameRect **逐项同源**：那里图标槽内缩
        // kGridInsetDip96、名称区内缩 kGridNameInsetDip96，这里不能改用 TextPadding()
        // —— 两者值不同（8 vs 4/3），混用会让改名框比文字偏几个像素。
        const int inset = std::max(1, theme_.S(customlist::kGridInsetDip96));
        const int nameInset = std::max(1, theme_.S(customlist::kGridNameInsetDip96));
        if (g.kind == customlist::ViewKind::List) {
            // 列表档：图标在左、名称在右（与 PaintGridCells 的 horizontal 分支同源）。
            nameArea = RECT{cell.left + pad + g.iconPx + pad, cell.top, cell.right - pad,
                            cell.bottom};
        } else {
            // 图标档 / 平铺 / 内容：名称在图标下方 nameGap 处（与纵向分支同源）。
            const int nameTop = std::min(static_cast<int>(cell.bottom) - 1,
                                         static_cast<int>(cell.top) + inset + g.iconPx +
                                             theme_.S(customlist::kGridNameGapDip96));
            nameArea = RECT{cell.left + nameInset, nameTop, cell.right - nameInset,
                            cell.bottom};
        }
        frameL = cell.left + inset / 2;
        frameR = cell.right - inset / 2;
    } else {
        const auto cols = Columns();
        const int rh = RowHeight();
        const int iconPx = theme_.iconSmall();
        const int y = HeaderHeight() + (row - scroll_) * rh;
        // 文字锚点与 PaintRows 的名称格同源（左侧让开折叠按钮槽与图标）。
        nameArea = RECT{cols[kName].left + pad * 2 + iconPx + theme_.S(customlist::kTreeSlot96),
                        y, cols[kName].right - pad, y + rh};
        frameL = cols[kName].left + pad;    // 不压住图标
        frameR = cols[kName].right - pad;
    }

    // 横向：框 = 文字 + 左右留白 + 两侧各 1px 边框。名字再长也不越出边界，
    // 太短则给一个最小宽 —— 否则 1 个字的名字只剩一道竖线。
    int left = nameArea.left - hPad;
    int right = nameArea.left + std::max(m.textW, theme_.S(kRenameMinW96) - 2 * hPad) + hPad;
    if (left < frameL) left = frameL;
    if (right > frameR) right = frameR;
    if (right - left < theme_.S(kRenameMinW96)) {   // 名称区太窄（列被隐藏 / 极窄窗口）
        left = frameL;
        right = left + theme_.S(160);
    }
    const int w = std::max(1, right - left);

    // 纵向：**先钉文字行，再让框围着它长**。文字行顶 = 名称区顶 + (区高 - 字高)/2，
    // 与相邻行由 DT_VCENTER 得到的位置逐像素相同；框高 = 文字行 + 上下留白 + 边框，
    // 于是行底色会在框上下各露一条（参考图就是这样）。这样写不管区高是奇是偶，
    // 文字都钉在同一个 y —— 而"先定框高再居中"会在奇数时把文字整体挪 1px。
    const int areaH = nameArea.bottom - nameArea.top;
    const int textCellTop = nameArea.top + (areaH - m.lineH) / 2;
    const int boxTop = textCellTop - vPad;
    const int boxH = m.lineH + 2 * vPad;

    // 边框：父窗口画 1px（颜色 `theme_.text`：浅色近黑、深色近白，随主题反转 ——
    // 参考图里那条**强边框**就是它，`editBorder` 是输入框常态的淡边，不够用）。
    const RECT want{left, boxTop, left + w, boxTop + boxH};
    if (!EqualRect(&want, &renameRect_)) {
        const RECT old = renameRect_;
        renameRect_ = want;
        if (old.right > old.left) InvalidateRect(hwnd_, &old, FALSE);   // 擦掉旧边框
        InvalidateRect(hwnd_, &renameRect_, FALSE);                     // 画新边框
    }
    // 这里**不能**用 SetWindowPos 挪窗口来"调垂直位置"：单行 EDIT 的字恒贴客户区
    // 顶，挪窗口只是把整块往上/往下搬，字相对窗口的位置不变 —— 那正是第一版
    // "文字上移、没上下对齐"的成因。
    //
    // 横向要让文字回到 `textLeft`：编辑框左缘在 left+1（让出 1px 边框），所以文字
    // 还需要再内缩 `hPad - 1`。少了这一步，按 F2 的瞬间名字会**横向跳 3px** ——
    // 编辑框比可见文字宽，文字若贴框左缘就不在原来的 x 上。
    ui::edit::Place(renameEdit_, left + 1, boxTop + 1, w - 2, boxH - 2, m.lineH, hPad - 1);
}

void CustomFileListView::CommitRename(bool fromFocusLoss) {
    if (!renameEdit_ || renameFinishing_) return;
    renameFinishing_ = true;

    wchar_t buf[512] = {};
    GetWindowTextW(renameEdit_, buf, static_cast<int>(std::size(buf)));
    const std::wstring newName = str::Trim(buf);
    const std::wstring oldPath = renamePath_;

    // 名字没变 = 取消。不白跑一次 shell 操作：那会记一条"改回原名"的无意义撤销，
    // 用户按 Ctrl+Z 时会被这一条挡住真正想撤的那一步。
    if (newName == LeafName(oldPath)) {
        EndRenameEdit();
        renameFinishing_ = false;
        return;
    }

    std::wstring why;
    if (!ValidNameChars(newName, &why)) {
        if (fromFocusLoss) {   // 焦点正在迁移，不弹模态框；名字不合法就放弃这次编辑
            LogDbg(L"[customlist] 就地改名放弃：%s", why.c_str());
            EndRenameEdit();
            renameFinishing_ = false;
            return;
        }
        // 留在编辑态让用户改：把文字全选，直接敲就是替换。
        MessageBoxW(hwnd_, why.c_str(), L"重命名", MB_ICONINFORMATION | MB_OK);
        SendMessageW(renameEdit_, EM_SETSEL, 0, -1);
        SetFocus(renameEdit_);
        renameFinishing_ = false;
        return;
    }

    // 先收编辑框再落盘：RenameTo 会触发目录通知 → 本控件重枚举，
    // 编辑框还挂在窗口上就会指向一行已经不存在的数据。
    EndRenameEdit();
    std::wstring shellWhy;
    const bool ok = renameFn_ && renameFn_(oldPath, newName, &shellWhy);
    renameFinishing_ = false;
    if (ok) {
        // 立刻重枚举，不等目录监听那 120ms 防抖：改完名马上要能看到新名字。
        ReloadAfterExternalChange();
    } else if (!fromFocusLoss) {
        // 只有人按 Enter 才弹框。焦点迁移（点别处/切窗口）触发的提交不能弹模态框，
        // 否则会从用户正在切换的目标那里把焦点抢回来。
        MessageBoxW(hwnd_, shellWhy.empty() ? L"重命名失败。" : shellWhy.c_str(), L"重命名",
                    MB_ICONWARNING | MB_OK);
        LogDbg(L"[customlist] 就地改名失败：%s", oldPath.c_str());
    } else {
        LogDbg(L"[customlist] 就地改名失败（焦点迁移触发，不弹框）：%s", oldPath.c_str());
    }
}

void CustomFileListView::EndRenameEdit() {
    if (!renameEdit_) return;
    HWND e = renameEdit_;
    // 只有编辑框**自己**拿着焦点时才把焦点还回来。否则（目录变更/换目录/切标签
    // 触发的收摊）会把焦点从用户正在用的地方抢走。
    const bool hadFocus = GetFocus() == e;
    // 先清成员再销毁：DestroyWindow 会**同步**派发 WM_KILLFOCUS，
    // 那里看到 renameEdit_ 非空就会再提交一次。
    renameEdit_ = nullptr;
    RemoveWindowSubclass(e, &CustomFileListView::RenameEditSub, kRenameSub);
    DestroyWindow(e);
    renamePath_.clear();
    // 边框是父窗口画的：不清矩形就得等下一次整窗重绘，否则行上会留一圈"没有框的框"。
    const RECT oldFrame = renameRect_;
    renameRect_ = RECT{};
    if (hadFocus && hwnd_ && IsWindow(hwnd_)) {
        // 焦点必须还回来：不还就落在已销毁的窗口上（系统会转给父窗口，
        // 但方向键/type-ahead 会先失灵一拍）。
        SetFocus(hwnd_);
        InvalidateRect(hwnd_, nullptr, FALSE);
    } else if (hwnd_ && IsWindow(hwnd_) && oldFrame.right > oldFrame.left) {
        InvalidateRect(hwnd_, &oldFrame, FALSE);
    }
}
