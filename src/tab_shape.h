// 标签形状：经典圆角矩形 / 斜切弧边（slant）。
//
// 【为什么单独一个头】"形状"不是"一个圆角半径"能表达的：斜切样式的轮廓是
// 「水平顶边 + 两条三次贝塞尔凸弧侧边」，顶角处两条边相交成尖角。GDI 的
// RoundRect 只能画四角圆角矩形，画不出它 —— 于是轮廓的采样算法必须有一份
// **唯一**实现：画出来的是同一条线，才谈得上"看起来是同一个形状"。
//
// 【几何来自对目标图的亚像素反推】目标图 823x51，标签顶边 y=14、栏底 y=42
// （标签高 H=28）。逐行反推描边中心线后拟合（残差 RMS 0.13px / 最大 0.29px）：
//   · 顶角是**斜切**不是圆角：顶边左端 x=48.73，往下一行就外移到 46.12；
//   · 侧边是上陡下缓的凸弧，每侧从顶到底外扩 D = 16.36px（D/H = 0.584）；
//   · 相邻标签顶边之间的缝宽 G = 18.49px（G/H = 0.660）；
//   · 侧边控制点 P1 = (-0.664D, 0.103H)、P2 = (-0.466D, 0.698H)
//     （左边界；右边界镜像）。
//
// 【D 与 G 为什么给比例】标签栏高度本身是个设置项（18..48dp）：写死像素在
// 18px 栏高下会把标签吃掉一半，在 48px 栏高下又显得太小。比例跟着高度走。
//
// 【相邻标签为什么会交叠】侧边外扩 D 大于半条顶隙 G/2，于是相邻两个标签
// 的轮廓在**底部**是交叠的（交叠量 2D - G ≈ 14px）。这正是目标图的样子：
// 楔形缝越往下越窄，在标签高 28% 处闭合，之后可见的分隔线是**左边那个标签**
// 的右弧 —— 所以绘制顺序必须是右→左（左边压上层），见 tab_strip_paint.cpp。
#pragma once

#include <cmath>
#include <vector>

#include "common.h"

namespace tabshape {

// 形状标识：settings.json 里 tabShape 的取值。
// 用稳定标识而不是下标 —— 落盘值会被人手改，中文或下标都撑不住一次枚举增删
// （理由与 themeMode / tabNewPos 同源，见 config.h 的 themeMode 注释）。
inline constexpr const wchar_t* kClassic = L"classic";
inline constexpr const wchar_t* kSlant = L"slant";

// 一次贝塞尔求值（t ∈ [0,1]）。
inline double Bezier(double p0, double p1, double p2, double p3, double t) {
    const double u = 1.0 - t;
    return u * u * u * p0 + 3.0 * u * u * t * p1 + 3.0 * u * t * t * p2 + t * t * t * p3;
}

// 斜切样式的三个几何量（全部按**标签高度**换算，见文件头）。
//
// 【为什么集中成一个结构】布局与绘制都要用这三个数，而它们之间有硬关系
// （over = d - g/2）：各写一遍必然漂。经典样式下三者全为 0，于是调用方
// 不必为"是不是斜切"写分支 —— 只有轮廓生成与边距需要区分。
struct Metrics {
    bool slant = false;
    int d = 0;     // 每侧从顶到底的外扩量（像素）
    int g = 0;     // 相邻标签顶边之间的缝宽（像素）
    int over = 0;  // 形状比它的槽位左右各多伸出多少（像素）= d - g/2
};

// 由"是不是斜切"与两个几何量算出上面三个量。
//
// 【d/g 为什么由调用方给】比例（D/H = 0.584、G/H = 0.660）住在 theme.h 的两个
// 令牌里，像素换算也归主题做 —— 形状这里只负责"给定 d/g 之后轮廓长什么样"。
// 两边各管一件事，就不会出现"形状里写死 584、主题里写 0.58"这种双份数值。
//
// d/g 必须是**物理**像素（已含 DPI 换算）：比例乘在物理高度上才等于物理比例，
// 若把逻辑高度传进来，DPI 一放大形状就与设计比例脱节。
inline Metrics MetricsOf(bool slant, int d, int g) {
    Metrics m;
    if (!slant || d <= 0 || g <= 0) return m;
    m.slant = true;
    m.d = d;
    m.g = g;
    m.over = m.d - m.g / 2;
    return m;
}

// 侧边三次贝塞尔的控制点（x 按 D、y 按 H 归一化；左边界，右边界镜像）。
inline constexpr double kSideC1x = 0.664, kSideC1y = 0.103;
inline constexpr double kSideC2x = 0.466, kSideC2y = 0.698;

// 一条侧边的采样段数。
// 12 段时折线与实测描边中心线的最大偏差已经落到测量噪声（0.27px）以内，
// 再多只是白费；20 段给更高的栏高留余量（偏差随高度线性放大）。
inline constexpr int kSideSamples = 20;

// 侧边在高度 y 处已外扩多少（像素）。
//
// 侧边是三次贝塞尔：y 分量单调递增（控制点 0 / 0.103H / 0.698H / H），所以给定
// y 可以二分反解 t 再取 dx(t)。二分 20 次的误差远小于 1px。
//
// 【谁用它】命中测试。相邻两个标签的轮廓在**底部**是交叠的（交叠量 2*over），
// 而左边那个压在上层 —— 所以"这块像素属于谁"由左标签的右弧决定，而不是由
// 槽位中点决定。弧线在每个高度的 x 位置就是这里的 dx。
inline double SideDxAtY(const Metrics& m, int h, int y) {
    if (!m.slant || m.d <= 0 || h <= 0) return 0.0;
    const double H = static_cast<double>(h);
    const double D = static_cast<double>(m.d);
    double lo = 0.0, hi = 1.0;
    for (int i = 0; i < 20; ++i) {
        const double t = (lo + hi) * 0.5;
        if (Bezier(0.0, kSideC1y * H, kSideC2y * H, H, t) < static_cast<double>(y)) lo = t;
        else hi = t;
    }
    const double t = (lo + hi) * 0.5;
    return Bezier(0.0, kSideC1x * D, kSideC2x * D, D, t);
}

// 侧边在某高度的外扩量（整数像素，四舍五入）。命中测试用 ——
// 调用方不必各自 <cmath> 与四舍五入，两处各写一遍必然差半个像素。
inline int SideDxAtYInt(const Metrics& m, int h, int y) {
    return static_cast<int>(std::lround(SideDxAtY(m, h, y)));
}

// 生成斜切标签的轮廓点（客户区坐标，顺时针：左上 → 顶边 → 右上 → 右弧 →
// 右下 → 底边 → 左下 → 左弧 → 回到左上）。
//
// x/w 是标签的**槽位**（命中区用的那个矩形）；m.d/m.g 是外扩量与顶隙；
// h 是标签高度。槽位与轮廓的关系：
//   顶边 = [x + g/2, x + w - g/2]        （相邻标签的顶边之间正好留出 g）
//   底边 = [x + g/2 - d, x + w - g/2 + d]  （每侧比顶边再外扩 d）
//
// out 为空或 w/h 不为正时不产出任何点（调用方据此退回经典形状）。
inline void BuildOutline(int x, int w, int h, const Metrics& m, std::vector<POINT>* out) {
    if (!out || w <= 0 || h <= 0) return;
    out->clear();
    const double D = static_cast<double>(m.d);
    const double H = static_cast<double>(h);
    const double topL = x + m.g / 2.0;
    const double topR = x + w - m.g / 2.0;
    const auto lround = [](double v) { return static_cast<LONG>(std::lround(v)); };

    // 顶边
    out->push_back({lround(topL), 0});
    out->push_back({lround(topR), 0});
    // 右弧：顶 → 底（向外为正）
    for (int i = 1; i <= kSideSamples; ++i) {
        const double t = static_cast<double>(i) / kSideSamples;
        const double y = Bezier(0.0, kSideC1y * H, kSideC2y * H, H, t);
        const double dx = Bezier(0.0, kSideC1x * D, kSideC2x * D, D, t);
        out->push_back({lround(topR + dx), lround(y)});
    }
    // 底边（末点已是右下角，这里补左下角）
    out->push_back({lround(topL - D), h});
    // 左弧：底 → 顶（向外为负；不含两端，端点上面已经放过）
    for (int i = kSideSamples - 1; i >= 1; --i) {
        const double t = static_cast<double>(i) / kSideSamples;
        const double y = Bezier(0.0, kSideC1y * H, kSideC2y * H, H, t);
        const double dx = Bezier(0.0, kSideC1x * D, kSideC2x * D, D, t);
        out->push_back({lround(topL - dx), lround(y)});
    }
}

// 标签底边的左右端（客户区 x）。底部色条画在这段里 —— 画到槽位外会盖住
// 邻居的斜边（那是"标签底边"，不是"这一格的底边"）。
inline int BottomLeft(int x, const Metrics& m) { return x + m.g / 2 - m.d; }
inline int BottomRight(int x, int w, const Metrics& m) { return x + w - m.g / 2 + m.d; }

}  // namespace tabshape
