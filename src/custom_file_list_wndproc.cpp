// 自绘文件列表：窗口过程（消息分发）。
//
// 【为什么从 custom_file_list.cpp 拆出】那个文件已顶 500 行棘轮，而 WndProc 是
// 一张纯分发表 —— 它只把消息转给成员函数，自己不含任何几何或业务。放在单独的
// TU 里之后，加一条消息不必重编"创建/销毁/尺寸"那一半。
//
// 【为什么消息号不在这里定义】自定义消息（0x60..0x64）在 custom_file_list_host.h
// 与各子系统头里，WndProc 只引用 —— 消息号是跨 TU 契约，写在分发处会诱使别处再抄一份。
#include "custom_file_list.h"

#include "ui_draw.h"   // PaintBuffered

#include "custom_file_list_async.h"  // 加载完成回投（kMsgLoadDone）
#include "custom_file_list_host.h"   // 定时器 id（与 SetTimer 侧共用）
#include "platform_win.h"            // win::ApplyCtlBackground（EDIT 底色）
#include "custom_file_list_tree.h"   // ChevronRowAt（折叠按钮上的手形光标）
#include "tab_uia.h"                 // uia::kMsg*（无障碍消息）

#include <windowsx.h>  // GET_X_LPARAM / GET_WHEEL_DELTA_WPARAM

LRESULT CALLBACK CustomFileListView::WndProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    if (m == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(l);
        SetWindowLongPtrW(h, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(cs->lpCreateParams));
        return DefWindowProcW(h, m, w, l);
    }
    auto* self = reinterpret_cast<CustomFileListView*>(GetWindowLongPtrW(h, GWLP_USERDATA));
    if (!self) return DefWindowProcW(h, m, w, l);

    switch (m) {
        case WM_ERASEBKGND:
            return 1;  // PaintBuffered 自己铺背景，别让系统先刷白。
        case WM_PAINT:
            // 整窗底与行底同判据（theme_.bg）：listBg 是"下拉列表底"令牌，
            // 拿它铺文件列表会让行区之外的空白亮一档（见 Paint 的说明）。
            ui::PaintBuffered(h, SurfaceBackgroundFill(self->theme_, self->theme_.bg),
                              [self](HDC dc, const RECT& rc) { self->Paint(dc, rc); });
            return 0;
        case WM_SIZE:
            self->NormalizeScroll();
            // 窗口变宽/变窄会改"要不要横向滚动"：不夹的话偏移留在旧值上，
            // 列会整体左移出画面（看起来像"表头少了几列"）。
            self->ClampHScroll();
            // 编辑框是子窗口，位置是**算出来的**（贴在某一行上），父窗口尺寸变了
            // 就必须重算，否则它会留在旧坐标上、指向别的行。
            self->LayoutRenameEdit();
            InvalidateRect(h, nullptr, FALSE);
            return 0;
        case WM_TIMER:
            if (w == kCflTimerPoll) {
                self->RefreshFromShell();
            } else if (w == kCflTimerDirDebounce) {
                // 尾部防抖到期：停止写入之后才真正重枚举（见 kCflTimerDirDebounceMs）。
                KillTimer(h, kCflTimerDirDebounce);
                self->ReloadAfterExternalChange();
                // 目录内容变了 ⇒ 文件夹大小也可能变了：这一次**无视缓存**重算。
                // 缓存的时间戳判据只看得到"直接子项增删改名"，而这里正是唯一
                // 能确定"真的变了"的地方 —— 不强制的话，用户刚删掉半个目录，
                // 大小列还挂着旧数字（比空白更糟：看起来像已经算过了）。
                CustomFileListSizesRetarget(h, self->contentOk_ ? self->path_ : std::wstring(),
                                            true);
                // 【扩展列**不**跟着强制重读】理由与文件夹大小相反：属性值（作者/
                // 标题/标记）不会因为"目录里多了一个文件"就变，而一次重读是每项
                // 10.87ms。这里用 5 分钟 TTL 兜底（见 custom_file_list_extvals.cpp），
                // 与"改文件属性"这种真变化的时间尺度相比完全够用。
            }
            return 0;
        case kMsgCustomListDirChanged:
            // 目录内容变了。一次批量写入会连发几十条，这里只是"重置计时"：
            // 同 id 的 SetTimer 会重新开始计间隔，所以最后一条之后的 150ms
            // 才触发一次重枚举。
            SetTimer(h, kCflTimerDirDebounce, kCflTimerDirDebounceMs, nullptr);
            return 0;
        case kMsgCustomListDirAttrs: {
            // 属性位变了：云盘的"释放空间 / 固定 / 取消固定"只动属性位，名字、
            // 大小、写入时间全都不变，所以内容通道一次都不会响 —— 这条是它们的
            // 唯一刷新入口。**不重枚举**（那会把滚动位置和选中打回去，而这次变的
            // 只是状态列）：作废探针缓存 + 只重绘状态列，被画到的行立刻重查。
            cloudsync::NoteAttributesChanged();
            const auto cols = self->Columns();
            RECT rc{};
            GetClientRect(h, &rc);
            rc.left = cols[kStatus].left;
            rc.right = cols[kStatus].right;
            InvalidateRect(h, &rc, FALSE);
            return 0;
        }
        case kMsgCustomListSizesUpdated: {
            // 后台算完一批文件夹大小。Take 取完即清（同一个批次不会被画两遍）。
            CustomListSizeBatch batch;
            if (CustomFileListSizesTake(h, &batch)) self->ApplyFolderSizes(batch);
            return 0;
        }
        case extvals::kMsgExtValsUpdated: {
            // 后台读回一批扩展属性列的值。同样 Take 取完即清。
            extvals::Batch batch;
            if (extvals::Take(h, &batch)) self->ApplyExtValues(batch);
            return 0;
        }
        case kMsgCustomListLoadDone:
            // 异步枚举回交：job 所有权随消息移交，OnLoadDone 无论代次/归属
            // 是否匹配都会释放（换目录/重载/销毁后的迟到结果在这里被丢弃）。
            self->OnLoadDone(l);
            return 0;
        case WM_SETFOCUS:
            self->hasFocus_ = true;
            self->BringToTop();
            InvalidateRect(h, nullptr, FALSE);
            return 0;
        case WM_KILLFOCUS:
            // 焦点交给自己的改名编辑框不算"失去焦点"：否则一开始改名，
            // 整片选中行就变灰，看起来像是选中被取消了。
            if (self->renameEdit_ && GetFocus() == self->renameEdit_) return 0;
            self->hasFocus_ = false;
            InvalidateRect(h, nullptr, FALSE);
            return 0;
        case WM_CTLCOLOREDIT: {
            // 改名编辑框的配色：与导航栏地址框同源 —— 直接复用
            // win::ApplyCtlBackground（全工程唯一实现），不自建画刷。
            HDC dc = reinterpret_cast<HDC>(w);
            SetTextColor(dc, self->theme_.text);
            return reinterpret_cast<LRESULT>(
                win::ApplyCtlBackground(dc, self->theme_, win::CtlBacking::kField));
        }
        case WM_KEYDOWN:
            return self->OnKeyDown(w, l);
        // ---- UIA（无障碍）----
        // 自绘窗口对读屏软件默认是"一整块空白"：没有 WM_GETOBJECT 就没有
        // provider，Narrator/检查器拿不到行名、选中态，也没法选中或打开某一项。
        // 这条链与标签栏、书签栏同一套 provider（见 tab_uia.h 的泛化说明）。
        case WM_GETOBJECT:
        case uia::kMsgCount:
        case uia::kMsgItem:
        case uia::kMsgSelect:
        case uia::kMsgFocus:
        case uia::kMsgAddSelect:
        case uia::kMsgRemoveSelect:
        case uia::kMsgInvoke:
            return self->OnUiaMessage(m, w, l);
        case WM_CHAR:
            // 键入即定位：DLGC_WANTCHARS 之前只是声明，这里才真正消费。
            self->OnChar(w);
            return 0;
        case WM_MBUTTONUP: {
            // 中键：按光标所在行在新标签打开（Explorer/Opus 同款手势）。
            const POINT pt{static_cast<short>(LOWORD(l)), static_cast<short>(HIWORD(l))};
            const int idx = self->ItemFromPoint(pt);
            if (idx >= 0 && self->navNewTabFn_)
                self->navNewTabFn_(self->items_[static_cast<size_t>(idx)].path);
            return 0;
        }
        case WM_XBUTTONUP: {
            // 侧键：X1 后退、X2 前进，与导航栏/浏览器同一语义。自绘层盖住 shell
            // 视图后，落在列表上的侧键只到本窗口；不接就静默失效（A7）。
            const int button = (HIWORD(w) == XBUTTON1) ? 0 : 1;
            if (self->sideNavFn_) self->sideNavFn_(button);
            return TRUE;  // 已处理：别再退给系统当默认侧键手势
        }
        case WM_LBUTTONDOWN: {
            const POINT pt{static_cast<short>(LOWORD(l)), static_cast<short>(HIWORD(l))};
            if (self->OnHeaderLButtonDown(pt, static_cast<DWORD>(w))) return 0;
            return self->OnLButtonDown(pt, static_cast<DWORD>(w));
        }
        case WM_LBUTTONDBLCLK: {
            const POINT pt{static_cast<short>(LOWORD(l)), static_cast<short>(HIWORD(l))};
            if (self->OnHeaderLButtonDblClk(pt)) return 0;
            return self->OnLButtonDblClk(pt);
        }
        case WM_LBUTTONUP: {
            if (self->OnHeaderLButtonUp()) return 0;
            // 捕获是按下时自己设的，抬起必须自己还 —— 系统**不会**因为按钮抬起
            // 自动释放捕获，不还的话后续鼠标消息全被本窗口吃掉（别的栏点不动）。
            if (self->draggingScroll_ || self->hDragFromX_ >= 0 || self->marquee_ ||
                self->dragPending_) {
                const bool wasMarquee = self->marquee_;
                self->draggingScroll_ = false;
                self->hDragFromX_ = -1;
                self->marquee_ = false;
                self->dragPending_ = false;
                self->marqueeBase_.clear();
                ReleaseCapture();
                if (wasMarquee) InvalidateRect(h, nullptr, FALSE);
            }
            return 0;
        }
        case WM_RBUTTONUP: {
            const POINT pt{static_cast<short>(LOWORD(l)), static_cast<short>(HIWORD(l))};
            POINT screen = pt;
            ClientToScreen(h, &screen);
            if (self->OnHeaderRButtonUp(pt, screen)) return 0;
            return self->OnRButtonUp(pt);
        }
        case WM_CONTEXTMENU:
            // 键盘唤出（VK_APPS / Shift+F10）走 lParam == -1：用焦点行。
            // 鼠标右键不走这里（在 WM_RBUTTONUP 里弹，才能拿到正确坐标）。
            if (l == static_cast<LPARAM>(-1)) {
                POINT pt{-1, -1};
                return self->OnRButtonUp(pt);
            }
            return 0;
        case WM_CAPTURECHANGED:
            // 捕获被别人抢走（弹菜单、拖放开始、Alt+Tab）：把拖拽状态清干净，
            // 否则下一次 WM_MOUSEMOVE 会按陈旧的 lastDragY_ 跳一段。
            self->draggingScroll_ = false;
            self->hDragFromX_ = -1;
            self->marquee_ = false;
            self->dragPending_ = false;
            self->marqueeBase_.clear();
            self->resizing_ = false;
            return 0;
        case WM_GETDLGCODE:
            // 方向键/Home/End 归自己处理，别被宿主当对话框导航键吃掉。
            return DLGC_WANTARROWS | DLGC_WANTCHARS;
        case WM_SETCURSOR:
            // 压在折叠按钮上时换成手形：箭头只有 10px，不给光标反馈的话用户
            // 不知道"这里能点"。只在这一小块换，别整行都变手（那会让人以为
            // 整行是一个链接）。
            if (LOWORD(l) == HTCLIENT) {
                POINT cur{};
                if (GetCursorPos(&cur) && ScreenToClient(h, &cur) &&
                    customlist::ChevronRowAt(*self, self->theme_, cur) >= 0) {
                    SetCursor(LoadCursorW(nullptr, IDC_HAND));
                    return TRUE;
                }
            }
            return DefWindowProcW(h, m, w, l);
        case WM_MOUSEMOVE: {
            const POINT pt{static_cast<short>(LOWORD(l)), static_cast<short>(HIWORD(l))};
            if (self->OnHeaderMouseMove(pt)) return 0;
            return self->OnMouseMove(pt);
        }
        case WM_MOUSELEAVE:
            self->hoverPath_.clear();
            self->hoverTracked_ = false;
            self->RebuildTooltip();
            self->OnHeaderMouseLeave();
            InvalidateRect(h, nullptr, FALSE);
            return 0;
        case WM_MOUSEWHEEL:
        case WM_MOUSEHWHEEL:
            // 正常路径由 App::Run 按光标位置转交（见 HandleWheelAt）；这里兜住
            // 焦点恰在本控件时系统直接投递的那一份，避免同一次滚动被算两遍。
            (void)self->HandleWheelAt(m, w, l);
            return 0;
        case WM_DESTROY:
            // 异步枚举在途：先掐掉存活标志并销户，worker 枚举完发现失效就不
            // 再回交（父窗口被直接销毁时走不到 Destroy()，这里是兜底）。
            CustomFileListAsyncStop(self);
            KillTimer(h, kCflTimerPoll);
            KillTimer(h, kCflTimerDirDebounce);
            // 释放 UIA 根 provider：与 TabStrip/BookmarkBar 的析构契约一致。
            // 之后 UIA 客户端再查这个 hwnd 会拿到空 provider，而不是一个
            // 指向已销毁窗口的对象。
            uia::Release(h);
            // 父窗口被直接销毁时走不到 Destroy()：在这里停监听，否则线程会
            // 一直往一个已不存在的窗口投消息（Detach 是幂等的）。
            CustomFileListWatchDetach(h);
            CustomFileListSizesDetach(h);
            extvals::Detach(h);
            // 拖放目标同理：RegisterDragDrop 是按 HWND 注册的。不在这里撤销，
            // Registry 会留下这个 HWND 的旧条目；HWND 一旦被系统复用，新窗口
            // 在 AttachDrop 里命中旧条目就以为已经注册过，拖入从此永久失效。
            CustomFileListDetachDrop(h);
            // 父窗口被外部直接销毁（非本对象 Destroy()）时也要把句柄清空：
            // 否则对象仍持死 HWND，IsWindow 判活可能撞上被系统复用的新窗口，
            // Create() 误以为"已创建"而跳过建窗，表现是自绘层永久失效。
            self->hwnd_ = nullptr;
            // 改名编辑框是**子窗口**，父窗口销毁时系统会一并销毁它，但成员里还留着
            // 那个 HWND —— 句柄被复用后 BeginRename 会以为"正在改名"而永久拒绝。
            // 清成员（不 DestroyWindow：已经随父窗口一起没了）。
            self->renameEdit_ = nullptr;
            self->renamePath_.clear();
            self->renameRect_ = RECT{};
            return 0;
        default:
            return DefWindowProcW(h, m, w, l);
    }
}
