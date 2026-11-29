// 快捷键管理器：JSON 文件的导出 / 导入（文件对话框 + 磁盘读写）。
//
// 【为什么与剪贴板分文件】clip.cpp 那份是"数据的搬运"（撤销回放 + 序列化核心），
// 本文件只做"OS 文件对话框 + 磁盘读写"这一层。两条路共用 clip.cpp 的
// BuildExportJsonText / ApplyImportText，格式与校验只有一份真相 ——
// 分开写迟早出现"导出到文件存出来的格式，导入剪贴板认不得"。
//
// 【为什么用 IFileDialog】项目里书签导入导出已经走这条（bookmark_io.cpp），
// 同一套视觉与路径语义。而且它只要 shell32/ole32，不给构建脚本添新库 ——
// build_fast.py 是评估面文件，动一下就得人工重签。
#include "hotkey_manager.h"

#include <iterator>  // std::size
#include <shobjidl.h>

#include "text_file.h"

namespace {

const COMDLG_FILTERSPEC kFilters[] = {
    {L"JSON 键位文件 (*.json)", L"*.json"},
    {L"全部文件 (*.*)", L"*.*"},
};

// 只取路径字符串：对话框本身由 Show() 自己跑消息循环（系统模态，
// 不走本工程的 modal::Run 纪律 —— 那条规定管的是自绘窗口的自写消息泵）。
bool PickFile(HWND owner, bool save, const wchar_t* title, std::wstring* out) {
    IFileDialog* dlg = nullptr;
    const HRESULT hr = save
        ? CoCreateInstance(CLSID_FileSaveDialog, nullptr, CLSCTX_ALL,
                           IID_IFileSaveDialog, reinterpret_cast<void**>(&dlg))
        : CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_ALL,
                           IID_IFileOpenDialog, reinterpret_cast<void**>(&dlg));
    if (FAILED(hr) || !dlg) return false;
    dlg->SetTitle(title);
    dlg->SetFileTypes(static_cast<UINT>(std::size(kFilters)), kFilters);
    dlg->SetDefaultExtension(L"json");
    if (save) dlg->SetFileName(L"keymap-export.json");

    bool ok = false;
    if (SUCCEEDED(dlg->Show(owner))) {
        IShellItem* item = nullptr;
        if (SUCCEEDED(dlg->GetResult(&item)) && item) {
            PWSTR path = nullptr;
            if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &path)) && path) {
                out->assign(path);
                CoTaskMemFree(path);
                ok = !out->empty();
            }
            item->Release();
        }
    }
    dlg->Release();
    return ok;   // false = 用户取消 / 对话框不可用，都不是"写盘失败"
}

}  // namespace

void HotkeyManager::ExportToFile() {
    int n = 0;
    const std::wstring text = BuildExportJsonText(&n);
    if (n == 0) {
        SetStatus(L"没有自定义键位可导出", true);
        return;
    }
    std::wstring path;
    if (!PickFile(hwnd_, true, L"导出键位到文件", &path)) return;
    if (!tf::WriteText(path, text)) {
        SetStatus(L"导出失败：无法写入文件（" + path + L"）", true);
        return;
    }
    SetStatus(L"已导出 " + std::to_wstring(n) + L" 条自定义键位到 " + tf::FileName(path));
}

void HotkeyManager::ImportFromFile() {
    std::wstring path;
    if (!PickFile(hwnd_, false, L"从文件导入键位", &path)) return;
    std::wstring text;
    if (!tf::ReadText(path, &text)) {
        SetStatus(L"导入失败：无法读取文件（" + path + L"）", true);
        return;
    }
    ApplyImportText(text);
}
