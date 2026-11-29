// 导航栏 96 DPI 基准尺寸（对齐 ExBar mod 运行时生效值：栏高32 / 按钮框24 / 图标14）
// 注：mod 里 BAR_HEIGHT=30/BTN_SIZE=28/ICON_SIZE=16 只是宏初值，运行时在
//     Exbar.cpp:36505-36512 被 MulDiv(32/24/14, dpi, 96) 覆盖。此处取生效值。
//
// 【这里只放"几何"】按钮框、留白、槽宽属于本栏的布局，栏内改动只影响本栏。
// 图标/字形的**大小**不在这里 —— 它是跨栏观感，统一由 Theme 的尺寸令牌给出
// （theme.h 的 iconChevron / iconGlyph / iconCompact / iconSmall）。
// 原来的 kIcon96 = 14 是这条边界的反面教材：它和"栏内字形 S(11)""列表图标 S(16)"
// 并存，同一行里三个图标来自三个数字，且它自己零引用 —— 已删除。
#pragma once

constexpr int kBtn96 = 24;    // 按钮边长（独立于地址框高度）
//
// ---- 地址框/搜索框纵向几何（96 DPI）----
// 边框高 24 = 文字行 16 + 上下各 4（EDIT 用 EM_SETRECT 居中于边框内腔）。
// 选中高亮由原生 EDIT 画（高度 = 字体行高，Windows 无 API 拉高），
// 不再自绘圆角蓝块（父窗口画蓝块永远对不齐 GDI 的选区矩形）。
//
// 【布局口径】代码只写 96dpi 标准值，所有几何经 Theme::S() 交给系统缩放；
// 不在本文件里换算到某个具体 DPI，也不为凑物理像素改写公式。
constexpr int kRowH96 = 24;        // 地址栏/边框高（最外层，描边画它）
constexpr int kFrameH96 = 24;      // 外框高 = 地址栏高（同一矩形，无内缩）
constexpr int kSelBlockH96 = 22;   // EDIT 内腔（居中文字行用）= 24 - 2×1
constexpr int kTextLineH96 = 16;   // 文字行高（字体实测）
constexpr int kFrameInset96 = 0;   // 地址栏 → 外框 内缩（边框即最外层）
constexpr int kSelInset96 = 1;     // 外框 → EDIT 内腔 内缩
constexpr int kIconVPad96 = 3;     // 内容上下内边距 = (22-16)/2
// 规格自洽性编译期锁定：24 = 24 + 0×2，22 = 24 - 1×2，22 = 16 + 3×2。
static_assert(kFrameH96 + 2 * kFrameInset96 == kRowH96,
              "边框必须与地址栏同高：外框 + 上下内缩 = 地址栏高");
static_assert(kSelBlockH96 + 2 * kSelInset96 == kFrameH96,
              "22/24/1 不自洽：EDIT 内腔 + 上下内缩必须等于边框高");
static_assert(kTextLineH96 + 2 * kIconVPad96 == kSelBlockH96,
              "22/16/3 不自洽：文字行 + 上下内边距必须等于内腔");
// 字段圆角不在这里：它是跨栏观感，由 Theme::radiusField() 统一给出（受圆角总开关控制）。
constexpr int kArrow96 = 12;  // 分裂箭头宽
constexpr int kGap96 = 6;     // 按钮间距
constexpr int kX96 = 8;       // 左起
constexpr int kLpad96 = 6;    // 字段内左边距
constexpr int kLead96 = 18;   // 前导图标槽
constexpr int kSep96 = 20;    // 每级 chevron 区（分隔符前后留白：区宽的一半，兼作点击热区宽）
constexpr int kDrop96 = 24;   // 字段内下拉箭头宽
constexpr int kPad96 = 4;     // 箭头距右边框

// ---- 搜索框（常驻导航栏右侧）----
// 形态对齐 ExBar mod：左带（放大镜 + 下拉箭头，点开「搜索范围」）、中间输入条、
// 右带（箭头，点开「搜索历史」）。mod 的实测值（exbar.cpp:27590-27601）：
// SEARCH_W=200 / btnZone=26 / filterW=24 / rightPad=4 —— 这里照抄同一套数，
// 免得"参照实现"只参照了个大概，量出来又不是那个样子。
constexpr int kSearchW96 = 200;       // 搜索框总宽
constexpr int kSearchBtnZone96 = 26;  // 左带（放大镜 + 箭头）
constexpr int kSearchHistZone96 = 24; // 右带（历史箭头）
constexpr int kSearchGap96 = 4;       // 输入条与右带之间的留白
constexpr int kAddrMin96 = 160;       // 地址框最小宽：不够就让搜索框整体收起
