# -*- coding: utf-8 -*-
"""逐条核对 docs/CUSTOM-FILE-LIST-2026-11-29.md §4 声称的 26 项修复，
以及 §5.1 第二轮核对（A1–A10 + 能力缺口）在源码里的落地证据。
判据是**符号/调用点真的存在**，不是文档写了什么。

用法: python check_cfl_doc.py
输出：每项 [OK]/[MISS] + 证据（文件:行 + 片段）
"""
import io
import os
import re
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SRC = os.path.join(ROOT, 'src')


def read(name):
    p = os.path.join(SRC, name)
    if not os.path.exists(p):
        return ''
    with io.open(p, 'r', encoding='utf-8', errors='replace') as f:
        return f.read()


FILES = {}
for fn in os.listdir(SRC):
    if fn.endswith(('.cpp', '.h')):
        FILES[fn] = read(fn)


def code_lines(txt):
    """只留**非注释**的代码行。

    判据必须打在代码层，不能被注释里的同名符号蒙混过关 ——
    否则"把实现改坏、注释还留着"时判据照样绿，判据就是空的。
    """
    out = []
    in_block = False
    for i, line in enumerate(txt.splitlines(), 1):
        s = line.strip()
        if in_block:
            if '*/' in s:
                in_block = False
            continue
        if s.startswith('/*'):
            if '*/' not in s:
                in_block = True
            continue
        if s.startswith('//'):
            continue
        out.append((i, line))
    return out


CODE = {fn: code_lines(txt) for fn, txt in FILES.items()}


def lines_of_func(fn, signature):
    """只取指定函数体内的代码行（花括号深度匹配，支持含 switch/if 嵌套的函数）。"""
    lines = CODE.get(fn, [])
    start = next((i for i, l in lines if signature in l), None)
    if start is None:
        return []
    depth = 0
    end = None
    for i, l in lines:
        if i < start:
            continue
        depth += l.count('{') - l.count('}')
        if depth <= 0 and i > start:
            end = i
            break
    if end is None:
        return []
    return [(i, l) for i, l in lines if start <= i <= end]

# (编号, 文档声称, [(需要匹配的符号, 所在文件候选)])
CHECKS = [
    (1, '负向滚轮反向/步长丢失 → wheelAccum_ 累计 + 有符号 rows',
     [('wheelAccum_', ['custom_file_list.cpp', 'custom_file_list_mouse.cpp']),
      ('const int rows = notches * 3', ['custom_file_list_mouse.cpp'])]),
    (2, '宿主按光标位置转交滚轮',
     [('HandleCustomWheel', ['app.cpp', 'app.h', 'app_custom_file_list.cpp']),
      ('HandleWheelAt', ['custom_file_list.cpp', 'custom_file_list.h'])]),
    (3, '点击/双击/右键/表头/滚动条统一先 SetFocus',
     [('SetFocus(hwnd_)', ['custom_file_list_mouse.cpp'])]),
    (4, '鼠标右键无菜单 → ContextMenuFn → ShowContextMenu',
     [('WM_RBUTTONUP', ['custom_file_list_wndproc.cpp']),
      ('SetContextMenuFn', ['custom_file_list.h', 'app_custom_file_list.cpp']),
      ('shellops::ShowContextMenu', ['app_custom_file_list.cpp'])]),
    (5, '特殊路径空白 → LoadItems 返回可枚举性 + contentOk_',
     [('bool CustomFileListView::LoadItems()',
      ['custom_file_list_actions.cpp', 'custom_file_list_load.cpp']),
      ('contentOk_', ['custom_file_list.h', 'custom_file_list.cpp'])]),
    (6, '关闭开关仍枚举 → SetVisible(false) KillTimer',
     [('KillTimer', ['custom_file_list.cpp', 'custom_file_list_wndproc.cpp'])]),
    (7, '取消最后一项后 shell 仍选中 → SelectPaths 空列表清空',
     [('paths.empty()', ['shell_view_selection.cpp']),
      ('SVSI_DESELECTOTHERS', ['shell_view_selection.cpp'])]),
    (8, '深色选中行不可读 → 选中分支前景走 EnsureContrast',
     [('ui::EnsureContrast(theme_.selSolidFg, bg, 4.5)', ['custom_file_list_paint.cpp']),
      ('ui::EnsureContrast(theme_.text, bg, 4.5)', ['custom_file_list_paint.cpp'])]),
    (9, '双栏点非活动栏不切换 → OnLButtonDown 先 activateFn_',
     [('activateFn_', ['custom_file_list_mouse.cpp'])]),
    (10, 'Ctrl+Shift 被当成纯 Shift → SelectAt 先判 shift',
     [('if (shift && anchor >= 0)', ['custom_file_list_actions.cpp'])]),
    (11, '空白单击不清空选中',
     [('marqueeBase_', ['custom_file_list_mouse.cpp'])]),
    (12, '无框选 → marquee_ / UpdateMarqueeSelection',
     [('UpdateMarqueeSelection', ['custom_file_list.h', 'custom_file_list_mouse.cpp']),
      ('WM_CAPTURECHANGED', ['custom_file_list_wndproc.cpp'])]),
    (13, '排序非自然序 → StrCmpLogicalW',
     [('StrCmpLogicalW', ['custom_file_list_actions.cpp'])]),
    (14, '枚举失败无日志 → LogDbg',
     [('LogDbg', ['custom_file_list_actions.cpp'])]),
    (15, '空目录/失败无提示 → 占位文字',
     [('此文件夹为空', ['custom_file_list_paint.cpp'])]),
    (16, 'Resize 双份失效 → lastW_/lastH_',
     [('lastW_', ['custom_file_list.h', 'custom_file_list.cpp'])]),
    (17, 'Z 序可能丢失 → GW_HWNDPREV 检测',
     [('GW_HWNDPREV', ['custom_file_list.cpp'])]),
    (18, 'Create 失败仍挂对象 → reset',
     [('Create 失败', ['app_custom_file_list.cpp'])]),
    (19, '开自绘层后拖放失效 → 自实现 IDropTarget + 复用 ApplyPathOps',
     [('RegisterDragDrop', ['custom_file_list_drop.cpp']),
      ('shellops::ApplyPathOps', ['custom_file_list_drop.cpp'])]),
    (20, '拖不出 → SHDoDragDrop + shell 标准数据对象',
     [('SHDoDragDrop', ['custom_file_list_drag.cpp']),
      ('BHID_DataObject', ['custom_file_list_drag.cpp'])]),
    (21, '隐藏/系统项口径与 shell 同源 → GetHiddenFlags',
     [('shellops::GetHiddenFlags',
      ['custom_file_list_actions.cpp', 'custom_file_list_load.cpp'])]),
    (22, '显示名与 shell 同源 → SHGFI_DISPLAYNAME',
     [('SHGFI_DISPLAYNAME', ['custom_file_list_actions.cpp', 'file_type_cache.cpp'])]),
    (23, '目录外部改动 → 监听线程 + 尾部防抖重枚举',
     [('FindFirstChangeNotificationW', ['custom_file_list_watch.cpp']),
      ('kMsgCustomListDirChanged',
       ['custom_file_list_wndproc.cpp', 'custom_file_list_host.h'])]),
    (24, 'shell 侧改选中 → 拉取式同步 + PIDL 哈希指纹',
     [('SelectionHash', ['app_custom_file_list.cpp']),
      ('SyncSelectionFromShell', ['custom_file_list_sync.cpp'])]),
    # 判据演进：早期是 OpenItem 里先 `const std::wstring path = items_[idx].path` 再调
    # SetPath；后来把"取路径 → 导航/打开"整段抽成 OpenPath，调用点直接传
    # `items_[idx].path`。安全性不变且更硬：OpenPath 的形参是**按值**的
    # `std::wstring path`，拷贝发生在进入函数体之前，函数体里再也拿不到 items_ 的引用
    # （SetPath 的 items_.clear() 不可能让 path 悬空）。所以判据拆成两条：
    #   ① OpenItem 体内确实把 items_[idx].path 交给 OpenPath；
    #   ② OpenPath 的形参确实按值 —— 少了②，①只是"传了个引用进函数"，照样能悬空。
    (25, '双击文件夹连带打开文件 → 重入前按值取 path',
     [('OpenPath(items_[static_cast<size_t>(idx)].path',
       ['custom_file_list_actions.cpp'], 'void CustomFileListView::OpenItem(int idx)'),
      ('void CustomFileListView::OpenPath(std::wstring path',
       ['custom_file_list_actions.cpp'])]),
    (26, 'WM_DESTROY 兜底撤销拖放目标（HWND 复用陷阱）',
     [('CustomFileListDetachDrop(h)', ['custom_file_list_wndproc.cpp'])]),

    # ---- §5.1 第二轮核对：本轮修复（27+）----
    # 常量随头文件拆分搬到了 custom_file_list_host.h（视图类与宿主集成解耦，
    # custom_file_list.h 顶到 500 行棘轮）。判据关心的是"消息号落在应用私有区
    # WM_APP+0x60 < 0xBFFF"，落在哪个头文件只是定位点，跟着实现走。
    (27, 'A1 自定义消息号回到应用私有区（WM_APP+0x60 < 0xBFFF）',
     [('kMsgCustomListDirChanged = WM_APP + 0x60', ['custom_file_list_host.h'])]),
    (28, 'A9 WM_DESTROY 里清空 hwnd_（外销毁路径）',
     [('self->hwnd_ = nullptr', ['custom_file_list_wndproc.cpp'])]),
    (29, 'A10 双击文件 ShellExecute 失败写日志',
     [('打开失败 path=%s', ['custom_file_list_actions.cpp'])]),
    (30, 'A2 shell 未给标记项时保留本地焦点/锚点（move 后用 selectedPaths_ 判定）',
     [('selectedPaths_.count(focusPath_)', ['custom_file_list_sync.cpp'])]),
    (31, 'A3 筛选全集与视图分离（allItems_ 存全集、下拉从全集取值）',
     [('allItems_ = items_', ['custom_file_list_actions.cpp', 'custom_file_list_load.cpp']),
      ('for (const auto& it : allItems_)', ['custom_file_list_filter.cpp'])]),
    (32, 'A4 扩展名筛选走原始名 rawName 而非显示名',
     [('it.rawName = fd.cFileName',
      ['custom_file_list_actions.cpp', 'custom_file_list_load.cpp']),
      ('ExtOf(it.rawName)', ['custom_file_list_filter.cpp'])]),
    (33, 'A5 拖入补 CF_HDROP 回退',
     [('CF_HDROP', ['drop_paths.cpp']),
      ('PathsFromHDrop', ['drop_paths.cpp'])]),
    (34, 'A6 同卷判断改用卷挂载点（支持 UNC）',
     [('GetVolumePathNameW', ['custom_file_list_drop.cpp'])]),
    (35, 'A7 键入即定位（WM_CHAR + OnChar 累积前缀）',
     [('case WM_CHAR', ['custom_file_list_wndproc.cpp']),
      ('void CustomFileListView::OnChar', ['custom_file_list_input.cpp'])]),
    (36, 'A7 键盘范围多选（OnKeyDown 读修饰键传 SelectAt）',
     [('GetKeyState(VK_SHIFT)', ['custom_file_list_input.cpp'],
       'LRESULT CustomFileListView::OnKeyDown(WPARAM key, LPARAM lParam)'),
      ('SelectAt(idx, ctrl, shift)', ['custom_file_list_input.cpp'],
       'LRESULT CustomFileListView::OnKeyDown(WPARAM key, LPARAM lParam)')]),
    (37, 'A7 中键开标签（WM_MBUTTONUP → NavNewTabFn）',
     [('case WM_MBUTTONUP', ['custom_file_list_wndproc.cpp']),
      ('SetNavNewTabFn', ['app_custom_file_list.cpp', 'custom_file_list.h'])]),
    (38, 'A8 右键菜单后焦点回自绘层',
     [('SetFocus(cv)', ['app_custom_file_list.cpp'])]),
    (39, '筛选后全空提示区分空目录',
     [('没有匹配的项目', ['custom_file_list_paint.cpp'])]),
    (40, '系统项口径改 System+Hidden 组合',
     [('FILE_ATTRIBUTE_SYSTEM | FILE_ATTRIBUTE_HIDDEN',
      ['custom_file_list_actions.cpp', 'custom_file_list_load.cpp'])]),
    (41, '.lnk 指向文件夹在应用内导航',
     [('ResolveLinkTarget', ['custom_file_list_actions.cpp'])]),
    # 判据跟着实现搬家：过滤逻辑抽成了 IsDropIntoSelf（可单测/可探针），
    # 循环里只留一次调用。42b 是它的负向判据 —— 归一末尾分隔符的 `sDir`
    # 若被删回 `src + L"\\"` 的朴素写法，盘根（C:\）拖进自身后代就漏判。
    (42, '拖入循环路径（目录拖进自身后代）提前过滤',
     [('IsDropIntoSelf(s, dst)', ['custom_file_list_drop.cpp']),
      ('const std::wstring sDir', ['custom_file_list_drop.cpp'])]),
    (43, '拖放靠近边缘自动滚动',
     [('AutoScrollOnDrag', ['custom_file_list.cpp', 'custom_file_list_input.cpp'])]),
]

# 文档 §4 第 5/15 项的**矛盾**：既说"枚举失败就隐藏自绘层"，又说"绘制无法读取占位"
# —— 若 LoadItems 失败时窗口是隐藏的，占位文字永远画不出来。两者只能留一个。
CONTRADICTION = ('枚举失败时 contentOk_=false ⇒ 窗口 SW_HIDE ⇒ '
                 '"无法读取"占位文字画不出来')

fail = 0
for num, desc, syms in CHECKS:
    ev = []
    ok = True
    for entry in syms:
        sym, cands = entry[0], entry[1]
        func = entry[2] if len(entry) > 2 else None
        hit = None
        for c in cands:
            pool = lines_of_func(c, func) if func else CODE.get(c, [])
            for i, line in pool:
                if sym in line:
                    hit = '%s:%d  %s' % (c, i, line.strip()[:88])
                    break
            if hit:
                break
        if not hit:
            ok = False
            ev.append('MISSING(代码行): ' + sym)
        else:
            ev.append(hit)
    if not ok:
        fail += 1
    print('[%s] %2d. %s' % ('OK  ' if ok else 'MISS', num, desc))
    for e in ev:
        print('        ' + e)

# 第 25 项的负向判据：正判据（按值取 path）存在还不够 —— 若 OpenItem 里
# 仍留着 `const Item& it`，重入后那个引用照样悬空。判据必须能真的失败。
_body = FILES.get('custom_file_list_actions.cpp', '')
_m = re.search(r'void CustomFileListView::OpenItem\(int idx\) \{.*?\n\}', _body, re.S)
# 必须排除注释行：修复说明的注释里就写着旧写法 `const Item& it`，
# 不排除的话判据会被自己的注释绊倒（与第 8 项同一个坑）。
_body_code = '\n'.join(
    line for line in (_m.group(0).splitlines() if _m else [])
    if not line.strip().startswith('//')
)
_dangling = 'const Item& it' in _body_code
print('[%s] 25b. OpenItem 内无悬空引用' % ('MISS' if _dangling else 'OK  '))
if _dangling:
    fail += 1
    print('        MISSING: OpenItem 函数体里仍有 const Item& it')
else:
    print('        OK: OpenItem 内无 items_ 元素引用')

# 第 30 项的负向判据：`selectedPaths_ = std::move(next)` 之后 next 已空，
# 若仍写 `next.count(focusPath_)` 该条件恒 false，焦点必被清（E2E T2 实测：
# marked=、next=1、focusBefore=alpha.txt 却 focus= 空）。判据必须能真的失败。
_sync_body = FILES.get('custom_file_list_sync.cpp', '')
_stale_next = 'next.count(focusPath_)' in _sync_body
print('[%s] 30b. 焦点保留未误用 move 后的 next' % ('MISS' if _stale_next else 'OK  '))
if _stale_next:
    fail += 1
    print('        MISSING: 仍有 next.count(focusPath_)（move 后恒空，焦点必丢）')
else:
    print('        OK: 用 selectedPaths_ 判定焦点保留')

print()
print('=== 文档内部矛盾 ===')
print(CONTRADICTION)
print()
print('缺失项：%d / %d' % (fail, len(CHECKS)))
sys.exit(1 if fail else 0)
