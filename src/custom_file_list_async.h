// 自绘文件列表：异步枚举的在途状态登记（代次 / 存活标志 / 收尾参数）。
//
// 【为什么按 view 指针登记而不是做成成员】双栏下每个窗格各有一个自绘列表，
// 在途枚举的代次、存活标志、"外部改动重载"的收尾参数都跟着各自实例走。做成
// 成员要动 custom_file_list.h 的类布局（那边正被状态列/大小列两条线同时演进，
// 每加一个成员都是一片冲突面）；做成按指针的登记表与 custom_file_list_drop.cpp
// 的 Registry、custom_file_list_watch.cpp 的 DirWatcher 同一范式 —— 只在 UI
// 线程读写，不需要锁。worker 绝不回头查表：它只持有 alive 的 shared_ptr 拷贝
// 与全部值拷贝，表里挂着悬垂键也不会被它碰到。
//
// 【数据流】LoadItems 在 UI 线程只做一次 FindFirstFileW（判定可枚举 + 拿句柄）
// → Begin（作废旧代、开新代）→ Spawn（句柄/首项移交 worker 线程，worker 只
// 枚举不装饰不排序）→ worker PostMessage(kMsgCustomListLoadDone) 回交 →
// OnLoadDone 校验代次后装饰（所有 shell 调用只许 UI 线程）→ 筛选/排序 → 重载
// 收尾。换目录、外部改动重载、窗口销毁都会让旧代作废 —— 代次不符的回交直接
// 丢弃，天然互斥，不需要显式取消协议。
#pragma once
#include "common.h"

#include <atomic>
#include <memory>
#include <set>

class CustomFileListView;

// 异步枚举完成回交。wParam=0，lParam=LoadJob*（所有权随消息移交 UI 线程，
// 消费方无论代次/归属是否匹配都必须释放）。号段与目录变更(+0x60)、文件夹大小
// 回填(+0x61)相邻，仍在 WM_APP…0xBFFF 应用私有区。
constexpr UINT kMsgCustomListLoadDone = WM_APP + 0x62;

// 是否有在途异步枚举（"正在读取…"占位绘制、选中同步守卫读）。无登记 = false。
bool CustomFileListLoading(const CustomFileListView* view);

// 是否有**任意**已登记视图在途。启动期"首屏等齐"读它；运行期没人用。
bool CustomFileListAnyLoading();

// 启动期专用：把所有在途枚举等完，最多 maxMs。**不显示窗口**，也**不派发**
// 本族之外的消息。
//
// 【为什么需要】Run 在 ShowWindow 之前就把不可见的活（AI 通道 / 面板 / stdio /
// 键盘钩子）做完了，此时自绘列表的首次枚举通常已经在 worker 上跑完、只等一条
// 回投消息。不在这里泵掉，那条消息就要等到 ShowWindow 之后才被处理 —— 用户看到
// 的第一帧是"正在读取…"，几十毫秒后才变成文件行，也就是"其他地方陆续渲染"。
//
// 【派发范围 = 自绘列表那一族】只处理 kMsgCustomListDirChanged…DirAttrs
// （WM_APP+0x60…0x63），其余消息一律留在队列里交给主循环。这不是保守，是
// 必须：主循环对 kbhook::kKeyMsg（lParam 是待释放的 KeyEvent*）、WM_QUIT、
// 以及 WM_KEYDOWN / WM_CHAR / WM_MOUSEWHEEL 的宿主级转交都有专门处理，在这里
// 裸 DispatchMessageW 会把它们全部绕过 —— 泄漏、丢键、退出失效、输入法拦截
// 与按光标转交全都会失灵。
//
// 【必须有上限】此电脑 / 库 / 无权限目录压根不会回投（contentOk_ 为假，在途标志
// 当场就清了），没有超时就成了"窗口永不出现"。上限内没等齐也照常返回，由调用方
// 决定是否显示 —— 宁可慢一点，也不许卡死。
void CustomFileListPumpUntilIdle(int maxMs);

// ——以下只由 custom_file_list_load.cpp 在 UI 线程调用——

// 作废旧代（在途 worker 回交时因代次不符被丢弃）并开启新代。
// reloadKeep=true：完成回调按"外部改动重载"收尾 —— 用 keepSel/keepScroll
// 剪枝选中、夹取滚动（原 ReloadAfterExternalChange 的收尾语义）。
void CustomFileListAsyncBegin(CustomFileListView* view, bool reloadKeep,
                              std::set<std::wstring> keepSel, int keepScroll);

// 取当前代的回交令牌（worker 捕获用）：alive 拷贝 + gen。无登记返回 false。
bool CustomFileListAsyncToken(const CustomFileListView* view, unsigned* gen,
                              std::shared_ptr<std::atomic<bool>>* alive);

// 标记在途（worker 起线程成功后调；占位绘制据此显示"正在读取…"）。
void CustomFileListAsyncMarkLoading(const CustomFileListView* view);

// "没起线程"的路径（探测失败 / 无窗口 / 建线程失败）：清掉在途标志。
// Begin 记下的收尾参数保留 —— 下一次 Begin 会整体覆盖。
void CustomFileListAsyncClearLoading(const CustomFileListView* view);

// 完成回填的入口校验 + 参数取走：gen 匹配才返回 true 并清在途标志。
// 不匹配（换目录/重载已再发起/窗口已销户）返回 false，调用方丢弃结果。
bool CustomFileListAsyncFinish(const CustomFileListView* view, unsigned gen,
                               bool* reloadKeep, std::set<std::wstring>* keepSel,
                               int* keepScroll);

// 窗口销毁（Destroy 与 WM_DESTROY 两路都要调）：alive 置 false 并销户。
// 之后 worker 枚举完发现失效就不再回交；已在队列里的回交消息会因销户被丢弃。
void CustomFileListAsyncStop(const CustomFileListView* view);
