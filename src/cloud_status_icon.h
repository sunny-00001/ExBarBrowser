// 状态列图标：**全部由系统 / provider 给**，代码里没有一个资源号、没有一份白名单。
//
// 【真源 = System.StorageProviderUIStatus】资源管理器状态列读的就是它。它是一份
// 序列化属性存储（VT_BLOB），解开后是：
//   System.PropList.StatusIcons = "prop:System.StorageProviderState;System.StorageProviderCustomStates"
//   System.StorageProviderState = 1..10
//   System.StorageProviderCustomStates = 内嵌 blob，里面是 provider 自己的
//       System.ItemCustomState.IconReferences = ["...\kwpsdriverescore.dll,1"]
//       System.ItemCustomState.Values         = ["上传失败"]
// 于是"这一项画什么图"完全由 provider 决定，我们不枚举、不识别厂商：
//   · 标准状态 → 属性系统给该枚举值配的图（imageres.dll,-1400..-1405）
//   · 自定义状态 → provider 自己 DLL 里的图（WPS 的"冲突/上传失败"就是这条路）
// 本机实测 E:\199392754\WPS云盘\mcp.json：
//   state=9（枚举里**没有**配图）+ 自定义状态 kwpsdriverescore.dll,1 + 文字"上传失败"
// 把那张图提出来目视确认是**琥珀色圆圈感叹号** —— 就是资源管理器画的那个。
// 上一版只认 System.StorageProviderState 的枚举配图，于是 9 号取不到图，只能退回
// 属性位判成"始终保留"，与资源管理器对不上。
//
// 【怎么取】用父文件夹的 IShellFolder2::GetDetailsEx，不用按路径重开属性存储。
// 本机实测（WPS 云盘 36 项）：
//   SHGetPropertyStoreFromParsingName   22.6 ms/项（8 线程 250 ms，加速 5.4x）
//   SHGetPropertyStoreFromIDList         0.4 ms/项 但**全部返回空**（拿不到 provider 属性）
//   IShellFolder2::GetDetailsEx          5.1 ms/项 且 36/36 有值，并行无收益
// 文件夹对象是资源管理器详细信息视图自己用的，shell 在枚举时已经把属性缓存在对象里。
//
// 【两个坑】
// ① GetDetailsEx 对 blob 属性返回 VT_UNKNOWN，QI 出来是 **IStream**（不是
//    IPropertyStore）：实测 IStream=S_OK、IPropertyStore=E_NOINTERFACE。
// ② IPersistSerializedPropStorage 的 IID 是 e318ad57-0aa0-450f-aca5-6fab7103d917。
//    按记忆写 F9176EE2-... 会 QI 到 0x80004002，白查半天。
//
// 【线程】IShellFolder 有 COM 单元亲和：只在打开它的那个线程上用（探针后台线程）。
#pragma once
#include <windows.h>
#include <string>
#include <vector>

struct IShellFolder;
struct IShellFolder2;

namespace cloudsync {

// 语义档 → provider 状态值。
// 【取值从哪来】不是 SDK/WinRT 的 StorageProviderState 枚举（InSync=0/Syncing=1/...），
// 而是**属性系统**给 System.StorageProviderState 登记的枚举表。两者编号完全不同 ——
// WinRT 那套 0..5，属性系统这套 0..10，按 WinRT 写解析会让每个值都错位。
// 本机 probe_enum_dump.exe 打出的官方枚举表（显示名是属性系统自己给的权威答案）：
//   1 联机时可用        2 在此设备上可用   3 始终在此设备上可用
//   4/5/6/10 同步被挂起  7 错误             8 警告
//   9 已排除(未同步)     0 无显示名         11 及以上**不存在**
// 配图：1→imageres,-1404  2→-1400  3→-1405  4/5/6/10→-1401  7→-1402  8→-1403；9/0 无配图。
//
// 【这组常量**不是白名单**】它只服务于"探针还没答上来"时的第三档兜底（见
// custom_file_list_paint.cpp 的 ProviderStateOf）。探针答上来之后画什么，用的是
// System.StorageProviderState 的**原始值**直查枚举配图 —— 将来属性系统扩了枚举、
// 给新值配了图，代码一行都不用改。
enum : unsigned {
    kStateOnlineOnly = 1,   // 联机时可用
    kStateAvailable = 2,    // 在此设备上可用
    kStatePinned = 3,       // 始终在此设备上可用
    kStateSyncing = 4,      // 同步被挂起 / 正在同步（5/6/10 同图）
    kStateError = 7,        // 错误
    kStateWarning = 8,      // 警告
    kStateExcluded = 9,     // 已排除(未同步)：枚举里没有配图，图标只能来自自定义状态
};

// 一项的状态图标解析结果。
struct StatusIcon {
    unsigned providerState = 0;   // System.StorageProviderState 原值；0 = 没有
    // 候选图标资源串（"dll,index"），**已按优先级排好**：provider 自定义状态在前，
    // 标准枚举配图在最后兜底。
    //
    // 【为什么是向量而不是挑好的一个】"能不能取到图"要真去 ExtractIconEx 才知道，
    // 而 provider 给的 IconReferences 本身就是**向量**（它可以同时挂着好几个自定义
    // 状态）。只认第 0 项的话：第 0 项的 DLL 正被覆盖写 / 已经卸载 / 串拼错，整格就
    // 空白 —— 明明第 1 项能取到图。所以解析层一个不落地交出去，挑图归 IconFromRefs。
    std::vector<std::wstring> iconRefs;
    std::wstring text;            // provider 自定义状态的文字（如"上传失败"）；多数为空
};

// 一个目录的文件夹对象。**只在打开它的那个线程上用**。
class ShellFolder {
public:
    ShellFolder() = default;
    ~ShellFolder();
    ShellFolder(const ShellFolder&) = delete;
    ShellFolder& operator=(const ShellFolder&) = delete;

    // 绑定目录（绑一次，之后随便查）。失败返回 false，此时 valid() 为假。
    bool Open(const std::wstring& dir);
    void Close();
    bool valid() const { return folder2_ != nullptr; }
    const std::wstring& dir() const { return dir_; }

    // 取某一子项的状态图标。name 是**文件名**（不带目录）。
    // 返回 false = 这一项问不到（目录不对 / 名字对不上 / 不是文件系统项）。
    bool Query(const std::wstring& name, StatusIcon* out) const;

private:
    std::wstring dir_;
    IShellFolder* base_ = nullptr;
    IShellFolder2* folder2_ = nullptr;
};

// 图标资源串 → HICON。**借出，不销毁**；同一个串只解一次（进程级缓存）。
// ref 为空或解不出来时返回 nullptr，调用方据此不画。
HICON IconFromRef(const std::wstring& ref);

// 一串候选里取第一个能解出来的。全解不出来返回 nullptr。
// 顺序由解析层定好（provider 自定义状态在前，标准枚举配图兜底）。
HICON IconFromRefs(const std::vector<std::wstring>& refs);

// 把缓存里"解不出来"的项清掉，让它们下次被画到时再试一次。
//
// 【为什么必须有】失败分两种：串本身是错的（永久），和暂时取不到（DLL 正被覆盖写、
// 网络盘还没挂上、provider 服务刚重启）。后者不清缓存就**永久空白到进程重启**。
// 由属性变化通知捎带调用（cloud_sync_probe 的 NoteAttributesChanged），
// 正常路径零额外成本。
void ClearFailedIcons();

// 某个 provider 状态值的**标准枚举配图**。没有配图（如 9）时返回 nullptr。
// 只在"没有自定义状态图标"时用 —— 自定义状态优先，那是 provider 自己的意思。
HICON StatusIconForState(unsigned providerState);

}  // namespace cloudsync
