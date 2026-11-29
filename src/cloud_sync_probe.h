// 云状态探针：**按项缓存 + 单线程后台查询**，数据源是三个 shell 属性。
//
// 【为什么要问 shell 属性，而不是只看文件属性位】属性位只说得出文件（
// RECALL_ON_DATA_ACCESS / PINNED / OFFLINE），**文件夹的属性位里根本没有云信息**
// （本机实测 OneDrive 文件夹 attrs=0x10，只有 DIRECTORY）—— 只看属性位，整列文件夹
// 会全空。文件夹的云状态在 `System.FileOfflineAvailabilityStatus` 里（SDK 注明
// "folders only"）。所以必须问属性系统。
//
// 【三个属性各管什么】取值全部按 SDK 定义，不按某家 provider 的习惯：
//   System.FilePlaceholderStatus      {B2F9B9D6-…}, 2    → PLACEHOLDER_STATES
//       0x8 = 云占位符；0x2 = 主内容已完整在本地。两者一起才是"可用"。
//   System.FileOfflineAvailabilityStatus {FCEFF153-…}, 100 → 文件夹专用，0..5
//       0 = 不可离线、1 = 部分、2 = 完整、3 = 完整且固定、4 = 已排除、5 = 空文件夹
//   System.StorageProviderState       {E77E90DF-…}, 3    → 同步引擎状态（传输中/出错）
// 前两个答"内容在哪"，第三个答"正在同步/出错"。两件事分开，才不会在"还没问到
// 同步态"的时候把"仅在线"也一起丢掉。
//
// 【为什么不能在绘制里查】一次查询 = 一次属性存储打开 + 三次 GetValue，几十微秒
// 到几毫秒；一帧几十行就是几十次 COM 绑定，滚动必然掉帧。所以绘制只读缓存，
// 未命中的排进队列由后台线程查。结构与 Pulse 的 CloudSyncProbe 一致。
//
// 【为什么只查可见行】缓存条目由"被画过一次"驱动：不可见的行不查、不占内存。
#pragma once
#include <string>
#include <vector>

namespace cloudsync {

// 同步引擎状态的三分类（只答"正在同步/出错"，不答"内容在哪"）。
enum class Sync {
    Idle,     // 没有传输、没有错误（含"没有 provider"与各种稳态）
    Syncing,  // 待传输 / 传输中
    Error,    // 失败 / 警告
};

// 内容可用性（"内容在哪"）。
enum class Avail {
    Unknown = 0,  // 非云项 / 取不到（不画图标）
    OnlineOnly,   // 仅在线：内容不在本机（云朵）
    Available,    // 内容已完整在本机（勾）
    Pinned,       // 已固定，不会为省空间被移出（实心勾）
    Excluded,     // 已被 provider 排除，不同步（禁止）
};

// 一项的完整快照。known=false 表示探针还没答过（此时调用方退回属性位判断）。
struct Snapshot {
    Avail avail = Avail::Unknown;
    Sync sync = Sync::Idle;
    // provider 状态原值（System.StorageProviderState）。0 = 没问到。
    unsigned providerState = 0;
    // 状态列该画的图标**候选**资源串（"dll,index"），已按优先级排好：provider
    // 自定义状态在前，标准枚举配图兜底。空 = 这一项没有状态图标。
    // 来源见 cloud_status_icon.h；挑选（真去 ExtractIconEx）归 IconFromRefs。
    std::vector<std::wstring> iconRefs;
    // provider 自己给的文字（如 WPS 的"上传失败"）。多数为空，只给 tooltip 用。
    std::wstring text;
    bool known = false;
};

// provider 原值 → 三分类。取值边界与 Pulse 的 fs/cloud_state.h
// （CloudSyncFromProviderState）逐条对齐：4/5/6/10 = 待上传/待下载/传输中/待定，
// 7/8 = 失败/警告，其余（NONE / IN_SYNC / PINNED / EXCLUDED …）一律 Idle。
Sync Classify(unsigned providerState);

// 读缓存；未命中则排队由后台线程查，本次返回 known=false。
//
// 【stamp 的作用】调用方把"修改时间与属性位"揉成一个数传进来，变了就重问。
// 注意它**只覆盖"列表重枚举过"的情形**：Item 里的属性位是加载时快照，
// "释放空间 / 固定"不改它，那条路靠 NoteAttributesChanged 的代数作废。
// stamp 与缓存里记的不一致 ⇒ 排队重查。
//
// 【isFolder 的作用】只影响**排队顺序**：文件夹的属性位里没有云信息（实测
// attrs=0x10 只有 DIRECTORY），探针不回答它就一个图标都画不出来；文件则有属性位
// 兜底、第一帧就能画。所以队列里文件夹优先 —— 否则十几个文件的查询会把文件夹的
// 答案挤到 100 多毫秒之后，用户看到的就是"图标一个个冒出来"。
Snapshot Cached(const std::wstring& path, unsigned long long stamp, bool isFolder = false);

// 这个目录**自己**是不是云目录（自身带 FileOfflineAvailabilityStatus 或占位符属性）。
// 【为什么问目录而不是扫子项】文件夹的属性位里没有云信息（实测 OneDrive 文件夹
// attrs=0x10 只有 DIRECTORY），扫子项判"本目录有没有云项"会把整目录的文件夹判成
// 没有 ⇒ 探针永不被问 ⇒ 状态列整列空白。一次 COM 读换这个判断，代价可忽略。
bool DirectoryIsCloud(const std::wstring& dirPath);

// 缓存代数。变了就说明有答案更新过 —— 调用方据此把答案合并进行模型并重绘一次
// （本工程用 120ms 的路径轮询定时器顺带比对，不为它单开定时器）。
unsigned long long Revision();

// 告诉探针"现在在看哪个目录"。换目录时会把新目录里已结算的项标成"待重查"
// —— 切回来的那一刻状态可能早就变了。别的目录的条目不动，等下次画到再说。
void SetActiveDir(const std::wstring& dir);

// 属性位变化过：让**已结算的条目在下次被画到时重查**。
//
// 【为什么必须有这条】缓存键是"修改时间 ^ 属性位"，而"释放空间 / 固定 /
// 取消固定"只动属性位、不改修改时间；Item 里那份属性位又是加载时快照，
// 键因此永远不变 ⇒ 不主动作废，图标就永远停在旧状态。
//
// 【为什么是代数而不是"立刻扫全目录标脏"】后者在几万项目录里要把每一项都
// 重新问一遍（实测 5 ms/项），后台线程直接被压死。代数只让**被画到的**那几十
// 行作废，天然受视口规模约束。
//
// 触发源是文件系统通知（FILE_NOTIFY_CHANGE_ATTRIBUTES），不是定时器 ——
// 实测该过滤器独立于名/大小/写入时间，attrib +P/+R/+H 都只让它响。
// 见 custom_file_list_watch.cpp。
void NoteAttributesChanged();

// 整目录作废（刷新 / 重新加载后调）。条目直接删掉，下次画到时重查。
void InvalidateDir(const std::wstring& dir);

// 排空队列并停下后台线程（进程退出 / 测试收尾用；正常运行**不要**调：
// 线程自己空闲 5 秒退出，反复起停比让它睡着更贵）。
void Shutdown();

}  // namespace cloudsync
