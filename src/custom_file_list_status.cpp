// 自绘文件列表：云状态的**语义**判定（属性位兜底 + 探针快照 → CloudState）。
//
// 【为什么单独一个 TU】这份判据要被五处共用：枚举（load）、排序（actions）、
// 筛选（filter）、绘制（paint）、提示（tooltip）。放进任何一个已有 TU，其余四处
// 就得反向依赖那个 TU 的私有细节；而塞进 load.cpp 又会顶破 500 行棘轮。
//
// 【两段式，两个来源，各管一件事】
//   ① 内容在哪 —— System.FilePlaceholderStatus（文件）/ FileOfflineAvailabilityStatus
//      （文件夹）。这是 shell 属性，provider 无关，文件夹也有值。
//   ② 正在同步 / 同步出错 —— System.StorageProviderState。同步引擎自己的报告。
// 为什么不能只看属性位：**文件夹的属性位里没有云信息**（本机实测 OneDrive 文件夹
// attrs=0x10，只有 DIRECTORY）。上一版只判属性位，于是整列文件夹全空 —— 那不是
// "文件夹没有云状态"，是问错了地方。
//
// 【为什么属性位这一档还要留】探针是异步的（见 cloud_sync_probe.h），第一帧还没
// 答案时至少要能画出"仅在线/已固定"。属性位对**文件**是可靠且免费的兜底，
// 对文件夹只能给 None（这时靠探针补）。
//
// 【实测依据】本机 OneDrive 根目录逐项对照资源管理器状态列（探针见
// tmp_probe/probe_cloud_attrs.cpp）：
//   文件  fpo=8 (PS_CLOUDFILE_PLACEHOLDER, 无 0x2)        → 云朵
//   文件  fpo=14 (0x8|0x4|0x2)                            → 勾
//   文件夹 fpo=14 foa=0/1 (NOTAVAILABLEOFFLINE / PARTIAL)  → 云朵
//   文件夹 fpo=14 foa=2/5 (COMPLETE / FOLDER_EMPTY)        → 勾
// 与 Files 的 CloudDriveSyncStatus 11 档逐条对得上；差别只有"固定"一档 —— 它的
// 枚举里没有，而资源管理器用实心勾区分，所以按 FILE_ATTRIBUTE_PINNED 补回来。
#include "custom_file_list.h"

CustomFileListView::CloudState CustomFileListView::DetectCloudState(DWORD attrs) {
    // 这一档只服务**文件**的兜底（文件夹靠探针，见文件头）。
    // RECALL_ON_DATA_ACCESS：内容不在本地，读取时才触发下载 —— 这就是「仅在线」。
    // 判定顺序第一位：它与 PINNED 同时出现时（理论上不该有），"内容不在本地"
    // 更值得告诉用户。
    if ((attrs & FILE_ATTRIBUTE_RECALL_ON_DATA_ACCESS) != 0) return CloudState::OnlineOnly;
    // OFFLINE：老式分层存储 / 脱机文件用这一位表达同一件事（内容不在本地）。
    // 放在 PINNED 之前：一个被固定的项不该是 OFFLINE，两者同时出现说明内容
    // 已经不在本地了，按"仅在线"报比按"此设备可用"报更接近事实。
    if ((attrs & FILE_ATTRIBUTE_OFFLINE) != 0) return CloudState::OnlineOnly;
    // PINNED：已固定在此设备（资源管理器的实心勾）。
    //
    // 注：这里**不看** FILE_ATTRIBUTE_RECALL_ON_OPEN(0x40000)。它与
    // FILE_ATTRIBUTE_EA 同值，是"有扩展属性"而非云占位符语义 —— 拿它判云状态
    // 会把普通带 EA 的文件误标成云文件。
    if ((attrs & FILE_ATTRIBUTE_PINNED) != 0) return CloudState::Pinned;
    // 只有 UNPINNED 的项（已下载、可被逐出）**不给状态**：实测 shell 对它们
    // 返回 ov=0，资源管理器也不画图标。给它一个图标反而与系统不一致。
    return CloudState::None;
}

const wchar_t* CustomFileListView::CloudStateText(CloudState s) {
    switch (s) {
        case CloudState::OnlineOnly: return L"仅在线";
        case CloudState::Available:  return L"可用";
        case CloudState::Pinned:     return L"始终保留";
        case CloudState::Syncing:    return L"同步中";
        case CloudState::Error:      return L"同步错误";
        case CloudState::Excluded:   return L"已排除";
        default:                     return L"";   // 非云项：不给文字
    }
}

const wchar_t* CustomFileListView::CloudStateLabel(CloudState s) {
    switch (s) {
        case CloudState::OnlineOnly:
            return L"仅在线（内容在云端，打开时才下载）";
        case CloudState::Available:
            return L"可用（内容已完整下载到这台设备）";
        case CloudState::Pinned:
            return L"始终保留在此设备（已固定，不会为省空间被移出）";
        case CloudState::Syncing:
            return L"同步中（同步引擎正在传输这个项目）";
        case CloudState::Error:
            return L"同步错误（同步引擎报告失败或警告）";
        case CloudState::Excluded:
            return L"已排除（provider 不再同步这个项目）";
        default:
            // 无状态不给文案：调用方据此不挂 tooltip。
            return L"";
    }
}

CustomFileListView::CloudState CustomFileListView::FromSnapshot(
    CloudState byAttrs, const cloudsync::Snapshot& snap) {
    // 探针还没答过：只能用属性位那一档（文件夹会是 None，等下一拍补）。
    if (!snap.known) return byAttrs;
    // 同步态优先：正在传 / 出错了，比"内容在哪"更该被看见。
    // 取值边界只有一份：cloudsync::Classify（与 Pulse 逐条对齐）。
    switch (snap.sync) {
        case cloudsync::Sync::Syncing: return CloudState::Syncing;
        case cloudsync::Sync::Error:   return CloudState::Error;
        default:                       break;
    }
    switch (snap.avail) {
        case cloudsync::Avail::OnlineOnly: return CloudState::OnlineOnly;
        case cloudsync::Avail::Available:  return CloudState::Available;
        case cloudsync::Avail::Pinned:     return CloudState::Pinned;
        case cloudsync::Avail::Excluded:   return CloudState::Excluded;
        // Unknown：属性系统说"不是云项"。此时若属性位说有（比如 provider 没填
        // 属性但文件带 RECALL_ON_DATA_ACCESS），仍按属性位报 —— 宁可有图标。
        default:                           return byAttrs;
    }
}

unsigned long long CustomFileListView::CloudStamp(const Item& it) {
    ULARGE_INTEGER t{};
    t.LowPart = it.modified.dwLowDateTime;
    t.HighPart = it.modified.dwHighDateTime;
    return t.QuadPart ^ (static_cast<unsigned long long>(it.cloudState) * 0x9E3779B97F4A7C15ull);
}

CustomFileListView::CloudState CustomFileListView::EffectiveCloud(const Item& it,
                                                                  cloudsync::Snapshot* out) const {
    // anyCloud_ 为假 = 本目录一个云项都没有（枚举收尾时算一次，见 load.cpp）：
    // 此时问探针是白花几十次 COM 绑定，直接给属性位结果。
    if (!anyCloud_) {
        if (out) *out = cloudsync::Snapshot();
        return it.cloudState;
    }
    const cloudsync::Snapshot snap = cloudsync::Cached(it.path, CloudStamp(it), it.isFolder);
    if (out) *out = snap;
    return FromSnapshot(it.cloudState, snap);
}
