// 字形图标登记表（唯一来源）。
//
// 【为什么要有这张表】句柄式图标（HICON）在深色主题下几乎不可见（系统给的是
// 深色位图），所以栏内图标一律走 Segoe Fluent Icons 字形 + 主题色。但以前
// 各处直接写裸码位：
//   nav_bar.cpp:71-75     0xE72B / 0xE72A / 0xE74A / 0xE72C / 0xE700
//   status_bar.cpp:23-35  另一张私有表（7 个码位，其中 0xE73E 与这里重复）
//   tab_strip_paint.cpp   0xE72E / 0xE70D
//   bookmark_bar.cpp      0xE712
// 同一个"后退箭头"在三处各写一遍数字，字形语义完全靠注释维系。
//
// 【纪律】新代码一律用 Glyph(IconId::Xxx)，不写数字。判据见
// tools/check_components.py 的"绕过 ui::DrawChevron 自绘箭头"规则。
#pragma once
#include "common.h"

namespace ico {

// 图标 id。命名按"它表示什么"，不按码位。
enum class IconId {
    None = 0,
    // 导航
    Back, Forward, Up, Refresh, Home,
    // 视图/菜单
    Menu, ViewMenu, More, Overflow,
    // 方向
    ChevronDown, ChevronUp, ChevronLeft, ChevronRight,
    // 状态
    Check, Add, Close, Lock, Search, Settings, Pin, Keyboard,
    // 云/同步状态（文件列表状态列）。Cloud 是「仅在线」的回落字形 ——
    // shell overlay 缺失（文件夹、桌面 ini 之类）时用它，而不是让状态列空着。
    Cloud,
    // 状态栏段
    Folder, Page, Calendar, HardDrive, Eye, Tag,
    // 菜单动作
    Edit, Copy, Delete, Undo,
    // 右键菜单动作
    NewWindow, Terminal, Sort, Import, Export,
    // 视图档位
    GridView, ListView, DetailsView,
    // 设置对话框的分组图标（见 settings_reg 的分组表）
    //
    // 【一条一栏】四条自绘栏（导航栏 / 标签栏 / 书签栏 / 状态栏）在设置左栏里
    // 各自占一个导航项，所以这四栏各有一个专属字形；其它分组复用既有字形。
    NavBar,    // 导航栏：前进箭头（与 Forward 同形）
    TabBar,    // 标签栏：标签牌（与 Tag 同形）
    Bookmark,  // 书签栏：图钉（与 Pin 同形）
    StatusBar, // 状态栏：带勾选的分段列表
    Window,    // 窗口几何：窗框
    History,   // 会话状态：时钟回转
    Bolt,      // 序列键：闪电
    Channel,   // AI 通道：信号波
    // 双栏协同（P0/P1 命令的界面入口共用；码位口径同 MDL2 通用区）
    Dual,      // 双栏：双框并列（开关/比例的行图标）
    SwapPane,  // 互换两栏目录：左右交换箭头
    PaneVertical, // 上下堆叠：上下交换箭头（方向切换）
    Mirror,    // 对侧打开当前目录：指向右侧的箭头
    CopyToPane, // 复制到对侧：内容复制
    MoveToPane, // 移动到对侧：内容剪切
    Pointer,    // 鼠标规则表：指针箭头
    Filter,     // 筛选漏斗：列头筛选态标识
    // 状态列的同步两档（口径同 Files / Pulse：E895 是 MDL2 的 Sync，E7BA 是 Warning）。
    // 追加在末尾：IconId 没有持久化（配置里存的是名字），加在尾部不会挪动既有值。
    Sync,       // 同步中：环形双箭头
    Warning,    // 同步出错：三角感叹号
    // 状态列再补两档：资源管理器用「圈内勾」区分"始终保留"，用「禁止」表示
    // "provider 已排除"。裸勾留给"此设备可用"，三者靠形状分级而不是只靠颜色。
    StatusCheck, // 始终保留：圈内勾（F13E StatusCircleCheckmark）
    Blocked,     // 已排除：禁止（E733 Blocked）
};

// id -> 字形（码位）。未登记的 id 返回兜底字形（放大镜，必然存在）。
// 需要按名字取（数据驱动处，如 keymap 的图标名）用 IconIdFromName + Glyph。
wchar_t Glyph(IconId id);

// 名字 -> id（"back" / "chevron_down" / ...）。未知返回 IconId::None。
IconId IconIdFromName(const wchar_t* name);

}  // namespace ico
