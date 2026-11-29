// 自绘文件列表的拖入：OLE IDropTarget。
//
// 【为什么必须自己实现】`IDropTarget` 是**按窗口**注册的，而自绘层是盖在 shell
// 视图之上的最顶层子窗口。拖放落在自绘层上时，shell 视图的 drop target 根本
// 收不到 —— 于是「打开自绘列表 ⇒ 文件区拖放整体失效」。这不是缺一个新功能，
// 是把已有能力弄坏了，所以它是本文件存在的唯一理由。
//
// 【落点语义（与资源管理器一致）】
//   · 光标压在某个**文件夹行**上 → 放进那个文件夹（行路径就是目标）；
//   · 压在文件行 / 表头 / 滚动条 / 空白 → 放进当前目录。
//   · 效果：默认同盘移动、跨盘复制；按 Ctrl 强制复制、按 Shift 强制移动。
//
// 【为什么不另写一份"复制到目录"】落盘复用 `shellops::ApplyPathOps`
// （整批合成**一次** IFileOperation）。另写一份就会与撤销栈那条路分叉：
// 冲突处理、权限报错、进度框数量、取消语义迟早各说各话。
// 代价是它带 `FOF_RENAMEONCOLLISION` —— 同名时不弹"替换还是跳过"，而是
// **自动改名**。宁可多出一个"xxx (2).txt"也绝不静默覆盖用户文件，这与本工程
// 其它所有落盘路径同一口径。
#include "custom_file_list.h"

#include "custom_file_list_tree.h"  // 落点可能压在展开出来的子项文件夹上
#include "drop_paths.h"
#include "shell_ops_path.h"

#include <cwctype>
#include <map>

namespace {

POINT PointFrom(POINTL pt) {
    return POINT{static_cast<LONG>(pt.x), static_cast<LONG>(pt.y)};
}

// 同一个盘才默认"移动"。用盘符前缀判断而不走 GetVolumePathName：
// 后者对网络路径/挂载点会给出意料之外的答案，而"同盘移动"本来就是启发式。
bool SameVolume(const std::wstring& a, const std::wstring& b) {
    // 原实现只比盘符（a[1]==':' && b[1]==':'），UNC 路径一律不满足，于是同一个
    // 网络共享内拖动被判跨盘 → 默认复制，而 Explorer 默认移动。改用卷挂载点：
    // 本地盘给 "C:\"，UNC 给 "\\server\share\"，卷装入点也给真实卷根。
    wchar_t ra[MAX_PATH]{}, rb[MAX_PATH]{};
    if (!GetVolumePathNameW(a.c_str(), ra, MAX_PATH) ||
        !GetVolumePathNameW(b.c_str(), rb, MAX_PATH))
        return false;
    return str::IEquals(ra, rb);
}

DWORD DefaultEffect(DWORD keys, const std::wstring& src, const std::wstring& dst) {
    if (keys & MK_CONTROL) return DROPEFFECT_COPY;
    if (keys & MK_SHIFT) return DROPEFFECT_MOVE;
    return SameVolume(src, dst) ? DROPEFFECT_MOVE : DROPEFFECT_COPY;
}

class CustomDropTarget final : public IDropTarget {
public:
    explicit CustomDropTarget(CustomFileListView* view) : view_(view) {}

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        if (riid == IID_IUnknown || riid == IID_IDropTarget) {
            *ppv = static_cast<IDropTarget*>(this);
            AddRef();
            return S_OK;
        }
        *ppv = nullptr;
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return ++ref_; }
    ULONG STDMETHODCALLTYPE Release() override {
        const ULONG r = --ref_;
        if (r == 0) delete this;
        return r;
    }

    HRESULT STDMETHODCALLTYPE DragEnter(IDataObject* pdo, DWORD keys, POINTL pt,
                                        DWORD* effect) override {
        if (!effect) return E_POINTER;
        KeepData(pdo);
        *effect = Evaluate(keys, PointFrom(pt));
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE DragOver(DWORD keys, POINTL pt, DWORD* effect) override {
        if (!effect) return E_POINTER;
        // DragOver 的签名里没有 IDataObject* —— 只能用 DragEnter 存下的那份。
        *effect = Evaluate(keys, PointFrom(pt));
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE DragLeave() override {
        ClearData();
        if (view_) view_->SetDropHighlight(std::wstring());
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE Drop(IDataObject* pdo, DWORD keys, POINTL pt,
                                  DWORD* effect) override {
        if (!effect) return E_POINTER;
        const POINT screen = PointFrom(pt);
        const std::wstring dst = view_ ? view_->DropTargetPath(screen) : std::wstring();
        const std::vector<std::wstring> srcs =
            pdo ? ExtractDroppedPaths(pdo) : std::vector<std::wstring>();
        ClearData();
        if (view_) view_->SetDropHighlight(std::wstring());
        if (dst.empty() || srcs.empty()) {
            *effect = DROPEFFECT_NONE;
            return S_OK;
        }

        const DWORD eff = DefaultEffect(keys, srcs.front(), dst);
        const auto kind = (eff == DROPEFFECT_MOVE) ? shellops::PathOp::Kind::Move
                                                   : shellops::PathOp::Kind::Copy;
        std::vector<shellops::PathOp> ops;
        ops.reserve(srcs.size());
        for (const auto& s : srcs) {
            // 自己拖到自己、或把一个目录拖进它自己的后代（循环路径）：shell 会拒，
            // 提前剔掉既少一次无谓失败，也避免 IFileOperation 报错时整批受影响。
            if (CustomFileListView::IsDropIntoSelf(s, dst)) continue;
            shellops::PathOp op;
            op.kind = kind;
            op.src = s;
            op.dstDir = dst;
            ops.push_back(std::move(op));
        }
        if (ops.empty()) {
            *effect = DROPEFFECT_NONE;
            return S_OK;
        }

        std::wstring why;
        const bool ok = shellops::ApplyPathOps(view_ ? view_->hwnd() : nullptr, ops, nullptr, &why);
        // 成功失败都要重枚举：部分成功时列表同样需要如实反映现状。
        if (view_) view_->ReloadAfterExternalChange();
        LogDbg(L"[customlist] drop %s %d 项 -> %s ok=%d", kind == shellops::PathOp::Kind::Move
                                                              ? L"move"
                                                              : L"copy",
               static_cast<int>(ops.size()), dst.c_str(), ok ? 1 : 0);
        *effect = ok ? eff : DROPEFFECT_NONE;
        return S_OK;
    }

private:
    // 跨帧保存的 COM 指针必须 AddRef：借用指针在拖拽过程中会失效。
    void ClearData() {
        if (data_) data_->Release();
        data_ = nullptr;
        srcs_.clear();
    }

    // 返回 true = 换了新数据对象，需要重新解析。
    bool KeepData(IDataObject* pdo) {
        if (data_ == pdo) return false;
        ClearData();
        data_ = pdo;
        if (data_) data_->AddRef();
        srcs_ = pdo ? ExtractDroppedPaths(pdo) : std::vector<std::wstring>();
        return true;
    }

    DWORD Evaluate(DWORD keys, POINT screen) {
        if (!view_ || srcs_.empty()) return DROPEFFECT_NONE;
        // 拖到列表上下边缘时自动滚动，否则长列表里没法把目标文件夹滚进视野。
        view_->AutoScrollOnDrag(screen);
        const std::wstring dst = view_->DropTargetPath(screen);
        if (dst.empty()) {
            view_->SetDropHighlight(std::wstring());
            return DROPEFFECT_NONE;
        }
        // 高亮只标"会落进某个子文件夹"的情形；落进当前目录时不高亮任何行，
        // 否则用户会以为整个列表是目标（资源管理器也是这样）。
        view_->SetDropHighlight(view_->FolderPathAt(screen));
        return DefaultEffect(keys, srcs_.front(), dst);
    }

    ULONG ref_ = 1;
    CustomFileListView* view_ = nullptr;
    IDataObject* data_ = nullptr;          // DragEnter 存下并 AddRef
    std::vector<std::wstring> srcs_;       // data_ 的解析缓存，换对象才重算
};

// 一个窗口一个目标。用 map 而不是全局单例：双栏下两个窗格各有一个自绘列表，
// 单例会让第二个窗格注册失败（或者把第一个的目标顶掉）。
std::map<HWND, CustomDropTarget*>& Registry() {
    static std::map<HWND, CustomDropTarget*> m;
    return m;
}

}  // namespace

bool CustomFileListView::IsDropIntoSelf(const std::wstring& src, const std::wstring& dst) {
    if (str::IEquals(src, dst)) return true;
    // 拼前缀前先把 src 归一成"单个尾随反斜杠"：盘根 src="C:\" 本身已带反斜杠，
    // 直接 src+L"\" 会得到 "C:\\"，IStartsWith 匹配不上 "C:\子目录"，过滤静默失效。
    // 同时兼容用户配置里可能出现的正斜杠。
    const std::wstring sDir = (!src.empty() && (src.back() == L'\\' || src.back() == L'/'))
                                  ? src.substr(0, src.size() - 1) + L"\\"
                                  : src + L"\\";
    return str::IStartsWith(dst, sDir);
}

bool CustomFileListAttachDrop(CustomFileListView* view) {
    if (!view) return false;
    HWND h = view->hwnd();
    if (!h || !IsWindow(h)) return false;
    if (Registry().count(h)) return true;
    auto* t = new CustomDropTarget(view);
    if (FAILED(RegisterDragDrop(h, t))) {
        // OLE 未初始化或窗口不接受注册：拖入不可用，但列表本身照常工作。
        t->Release();
        LogDbg(L"[customlist] RegisterDragDrop 失败，拖入不可用");
        return false;
    }
    Registry()[h] = t;   // 持有 RegisterDragDrop 建立的那份引用
    return true;
}

void CustomFileListDetachDrop(HWND hwnd) {
    const auto it = Registry().find(hwnd);
    if (it == Registry().end()) return;
    // 先撤销注册：撤销之后不会再有 DragEnter/Drop 回调进到即将销毁的对象里。
    if (hwnd && IsWindow(hwnd)) RevokeDragDrop(hwnd);
    it->second->Release();
    Registry().erase(it);
}

// ---------------------------------------------------------------- 拖放落点
// 几何与高亮放在这里而不是 actions.cpp：唯一调用方是本文件的 IDropTarget
// 回调（DragOver / Drop 都要问"光标压在哪个文件夹行上"）。
std::wstring CustomFileListView::FolderPathAt(POINT screen) const {
    if (!hwnd_ || !IsWindow(hwnd_)) return std::wstring();
    POINT client = screen;
    ScreenToClient(hwnd_, &client);
    const int idx = ItemFromPoint(client);
    if (idx < 0) {
        // 子项行（展开出来的文件夹）：拖到它上面就该落进**那个**文件夹。
        // ItemFromPoint 对它返回 -1，不补这一条的话光标压在"子项文件夹"上，
        // 高亮却落在当前目录 —— 用户看到的是"拖到这里"，落盘却进了上一层，
        // 是最难事后发现的一类错（文件确实复制了，只是复制到别处）。
        const int row = RowFromPoint(client);
        if (row < 0) return std::wstring();
        const customlist::Node* n = customlist::NodeAt(this, rows_[static_cast<size_t>(row)].nodeIndex);
        if (!n || n->kind != customlist::NodeKind::Entry) return std::wstring();
        const Item* sub = customlist::NodeItem(this, *n);
        return (sub && sub->isFolder) ? sub->path : std::wstring();
    }
    const Item& it = items_[static_cast<size_t>(idx)];
    return it.isFolder ? it.path : std::wstring();
}

std::wstring CustomFileListView::DropTargetPath(POINT screen) const {
    // 枚举不了（此电脑/搜索/库）时不接受拖放：那是 shell 的内容页在显示，
    // 拖放该由它自己处理，我们不该抢。
    if (!contentOk_ || path_.empty()) return std::wstring();
    const std::wstring folder = FolderPathAt(screen);
    return folder.empty() ? path_ : folder;
}

void CustomFileListView::SetDropHighlight(const std::wstring& path) {
    if (dropHighlight_ == path) return;
    dropHighlight_ = path;
    if (hwnd_ && IsWindow(hwnd_)) InvalidateRect(hwnd_, nullptr, FALSE);
}

