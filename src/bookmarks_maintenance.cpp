// 书签树维护：排序、跨层去重、撤销栈、扁平化统计。
//
// 【为什么与 bookmarks.cpp 分开】那里是"增删改查"的日常路径，这里是对**整棵树**
// 做一次遍历/重排的派生操作，失败口径与撤销口径都不同。混在一起时读者要翻到
// 文件末尾才发现还有另一套语义 —— AGENTS.md §3 要求"一个文件只做一件事"。
#include "bookmarks.h"

#include "bookmarks_internal.h"   // bmkstore::detail::BookmarkLess
#include "commands.h"   // PushUndo 标 actor：CommandBus::fromMachine
#include "str.h"   // str::IEquals（去重键大小写不敏感）

#include <algorithm>   // std::sort

namespace {

void FlattenIn(const BookmarkList& list, std::vector<std::pair<std::wstring, std::wstring>>& out) {
    for (const auto& n : list) {
        if (!n.isFolder && !n.path.empty()) out.emplace_back(n.name, n.path);
        FlattenIn(n.children, out);
    }
}

// 只数不分配：与 FlattenIn 同口径（只数有 path 的叶子，不数分类）。
size_t CountLeavesIn(const BookmarkList& list) {
    size_t n = 0;
    for (const auto& e : list) {
        if (!e.isFolder && !e.path.empty()) ++n;
        n += CountLeavesIn(e.children);
    }
    return n;
}

// 只数不分配：分类数（isFolder 的节点），含嵌套分类。
size_t CountFoldersIn(const BookmarkList& list) {
    size_t n = 0;
    for (const auto& e : list) {
        if (e.isFolder) ++n;
        n += CountFoldersIn(e.children);
    }
    return n;
}

// 只数不分配：节点总数（叶子 + 分类）。
size_t CountNodesIn(const BookmarkList& list) {
    size_t n = 0;
    for (const auto& e : list) {
        ++n;
        n += CountNodesIn(e.children);
    }
    return n;
}

}  // namespace

namespace {

void SortLevel(BookmarkList& list, bool foldersFirst, bool ascending, bool recursive) {
    std::sort(list.begin(), list.end(), [&](const BookmarkNode& a, const BookmarkNode& b) {
        return bmkstore::detail::BookmarkLess(a, b, foldersFirst, ascending);
    });
    if (!recursive) return;
    for (auto& n : list) SortLevel(n.children, foldersFirst, ascending, true);
}

// 跨层级去重（先序保留第一个）。返回删除条数。
size_t DedupLevel(BookmarkList& list, std::vector<std::wstring>& seen) {
    size_t removed = 0;
    for (auto it = list.begin(); it != list.end();) {
        if (!it->isFolder && !it->path.empty()) {
            bool dup = false;
            for (const auto& s : seen)
                if (str::IEquals(s, it->path)) {
                    dup = true;
                    break;
                }
            if (dup) {
                it = list.erase(it);
                ++removed;
                continue;
            }
            seen.push_back(it->path);
        }
        ++it;
    }
    for (auto& n : list) removed += DedupLevel(n.children, seen);
    return removed;
}

bool HasDuplicatePaths(const BookmarkList& list, std::vector<std::wstring>& seen) {
    for (const auto& n : list) {
        if (!n.isFolder && !n.path.empty()) {
            for (const auto& s : seen)
                if (str::IEquals(s, n.path)) return true;
            seen.push_back(n.path);
        }
        if (HasDuplicatePaths(n.children, seen)) return true;
    }
    return false;
}

}  // namespace

void BookmarkStore::SortRecursive(bool foldersFirst, bool ascending, bool recursive) {
    PushUndo();   // 排序改变用户手工顺序，必须可撤销
    SortLevel(roots_, foldersFirst, ascending, recursive);
    Touch();
}

size_t BookmarkStore::RemoveDuplicatePaths() {
    // 去重键：路径大小写不敏感（Windows 语义），且**跨层级**去重 ——
    // 同一个目录既在顶层又在分类里，本质仍是重复（XYplorer 的 "Remove duplicates"
    // 也是这个口径）。保留先序遍历里第一个出现的。
    //
    // 先探一遍再动手：没有重复时不该留下一条空的撤销记录（用户点"清理重复"
    // 却看到"撤销删除"亮了，会以为删掉了东西）。
    std::vector<std::wstring> probe;
    if (!HasDuplicatePaths(roots_, probe)) return 0;

    PushUndo();   // 必须在修改之前拍快照
    std::vector<std::wstring> seen;
    const size_t removed = DedupLevel(roots_, seen);
    if (removed) Touch();
    return removed;
}

void BookmarkStore::PushUndo() {
    if (undo_.size() >= 20) undo_.erase(undo_.begin());
    undo_.push_back({roots_, CommandBus::Get().fromMachine()});
}

bool BookmarkStore::TopUndoFromMachine() const {
    return !undo_.empty() && undo_.back().byMachine;
}

bool BookmarkStore::Undo() {
    if (undo_.empty()) return false;
    roots_ = std::move(undo_.back().roots);
    undo_.pop_back();
    Touch();
    return true;
}

std::vector<std::pair<std::wstring, std::wstring>> BookmarkStore::Flatten() const {
    std::vector<std::pair<std::wstring, std::wstring>> out;
    FlattenIn(roots_, out);
    return out;
}

size_t BookmarkStore::CountLeaves() const { return CountLeavesIn(roots_); }

size_t BookmarkStore::CountFolders() const { return CountFoldersIn(roots_); }

size_t BookmarkStore::CountNodes() const { return CountNodesIn(roots_); }
