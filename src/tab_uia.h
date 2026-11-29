// 自绘条目容器的 UIA（UI Automation）桥 —— 标签栏、书签栏、文件列表共用。
//
// 自绘窗口默认对读屏软件是"一整块空白"：Narrator/检查器拿不到条目名、
// 选中态，也没法用 UIA 选中某个条目。这里提供最小但完整的 provider：
//   · 根：条目容器（ControlType 由 Traits 给），子项是各条目；
//   · 项：Name/选中/边界/Invoke/SelectionItem。选中（Select）= 走到该条目，
//     激活（Invoke）= 执行默认动作（标签栏=切换，书签栏=打开，文件列表=打开项）。
//
// 只做"读 + 选中"，不暴露关闭/拖动等复合动作 —— 那些走命令与菜单，
// 可访问性不该成为第二套操作模型。
//
// 【泛化】provider 本体与容器的具体类型无关（数据全走 kMsg* 消息回 UI 线程），
// 各容器的差别只有 traits：根名称 / 两个 ControlType / automationId 前缀 /
// 单选还是多选 / 宿主类指针。谁接入，谁在自己的 TU 里填一份 Traits
// （tab_uia.cpp 的 TabTraitsFor、bookmark_bar_uia.cpp 的 bmuia::TraitsFor、
// custom_file_list_uia.cpp 的 OnUiaMessage 就地构造）。文件名里的 "tab" 是历史
// 遗留（它原本只服务标签栏），provider 本体早就是通用的。
#pragma once
#include "common.h"

#include <string>

class TabStrip;
class BookmarkBar;

namespace uia {

// 跨线程查询用的消息（provider → UI 线程）。同一进程、SendMessage 同步，
// 所以 ItemInfo 里的 std::wstring 在返回前一直有效。
// 消息号是"窗口类私有语义"：两栏都用 0x51..0x54 没有冲突（不同 hwnd）。
constexpr UINT kMsgCount = WM_APP + 0x51;   // 返回条目数
constexpr UINT kMsgItem = WM_APP + 0x52;    // wParam=index, lParam=ItemInfo*
// wParam=index。单选容器的"选中"（标签/书签：焦点过去即选中）。
constexpr UINT kMsgSelect = WM_APP + 0x53;
// wParam=index（UIA 激活：真的打开/切换）。
// 【为什么必须与 kMsgSelect 分开】UIA 规范里 SelectionItem.Select 与
// Invoke.Invoke 是两个语义：前者"选中"（焦点过去），后者"激活"（执行默认动作）。
// 两者发同一条消息时，读屏软件"激活一个书签"只会把焦点移过去、不打开 ——
// 对键盘/读屏用户来说，那个入口是坏的。标签栏的"激活"就是切换标签，
// 书签栏的"激活"就是打开（与鼠标左键同一条语义）。
constexpr UINT kMsgInvoke = WM_APP + 0x54;
// 多选容器的追加/移除（wParam=index）。只在 Traits.multiSelect 为真时发。
// 【为什么不能复用 kMsgSelect】kMsgSelect 是"单选替换"（清空再选这一个）；
// 而 ctrl+点击那套手势是**切换**，在已选中项上会反选 —— UIA 的
// AddToSelection/RemoveFromSelection 是"置位/清位"，两者都不是它的语义。
constexpr UINT kMsgAddSelect = WM_APP + 0x55;
constexpr UINT kMsgRemoveSelect = WM_APP + 0x56;
// 多选容器的"只移焦点行，不动选中集"（wParam=index）。只在 multiSelect 时发。
//
// 【为什么 SetFocus 不能复用 kMsgSelect】实测：UIA 客户端调
// SelectionItemPattern.AddToSelection() 之前会**先调 SetFocus()**（.NET 的
// SelectionItemPattern 就是这么实现的，Select/Add/Remove 三条都会先 SetFocus）。
// 多选容器若把 SetFocus 也做成"单选替换"，Add 到达时目标项已经是被选中的唯一
// 一项 —— Add 只能变成空操作，"加选第二个"永远不生效，而每一步看起来都成功。
// 单选容器（标签/书签）保持 SetFocus == 选中：那里的"焦点过去"就是"选中"。
constexpr UINT kMsgFocus = WM_APP + 0x57;

struct ItemInfo {
    std::wstring name;
    std::wstring path;
    // 稳定身份：标签栏 = TabRef::id 的字符串，书签栏 = 书签 id，
    // 文件列表 = 完整路径。provider 用它在集合增删/重排后重新定位自己，
    // 绝不能拿下标当身份。
    std::wstring id;
    // 附加说明（UIA_ItemStatus）：文件列表放"类型 · 大小 · 修改时间"，
    // 让读屏软件念得出一行的列值。空串 = 不提供该属性（VT_EMPTY）。
    std::wstring status;
    RECT rect{};          // 客户区坐标；空矩形 = 当前不可见（滚出视口）
    bool selected = false;
    // 键盘焦点项。三态：-1 = 宿主未提供，回落到 selected；
    // 0/1 = 显式给出。文件列表多选时"选中"与"有焦点"是两件事 ——
    // 用 selected 冒充会让读屏把 12 个选中项都念成"当前焦点"。
    int focused = -1;
};

// 各容器的差异面：根名称、两个 ControlType、automationId 前缀、单选/多选、
// 宿主类指针。provider 只认这份 traits，不知道后面站着的是标签、书签还是文件。
//
// 两个 ControlType 的默认值是标签栏那一套（Tab 容器 / TabItem）。写成默认值
// 而不是"0 = 让宿主自己填"：漏填时 UIA 会拿到 ControlType=0 的非法元素，
// 读屏软件直接跳过它 —— 那是静默失效，比默认成别的类型更难查。
struct Traits {
    const wchar_t* rootName = nullptr;     // 根元素的可读名（"标签栏"/"书签栏"/"文件列表"）
    int rootControlType = 50018;           // UIA_TabControlTypeId；文件列表用 50008(List)
    int itemControlType = 50019;           // UIA_TabItemControlTypeId；文件列表用 50007(ListItem)
    const wchar_t* automationPrefix = nullptr;  // 项 id 前缀（"tab."/"bmk."/"file."）
    // 多选容器才发 kMsgAddSelect/kMsgRemoveSelect。默认单选：标签栏与书签栏
    // 的 AddToSelection/RemoveFromSelection 至今是空实现，保持零行为变化。
    bool multiSelect = false;
    void* owner = nullptr;                 // 宿主类指针（只透传，provider 不解引用）
};

// Traits 的具体值：TabTraitsFor 在 tab_uia.cpp；书签栏的 TraitsFor 在
// bookmark_bar_uia.cpp（namespace bmuia，两栏各自的类型归属更清晰）。
Traits TabTraitsFor(TabStrip* s);

// WM_GETOBJECT 入口：lParam == OBJID_CLIENT 时返回 raw element provider。
LRESULT HandleGetObject(const Traits& traits, HWND hwnd, WPARAM w, LPARAM l);

// 窗口销毁时释放该 hwnd 的根 provider（UIA 客户端仍持有的引用由 COM 计数管）。
void Release(HWND hwnd);

}  // namespace uia
