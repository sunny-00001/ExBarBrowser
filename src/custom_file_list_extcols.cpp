// 扩展列：候选面 / 标签 / 取值。接口与理由见 custom_file_list_extcols.h。
#include "custom_file_list_extcols.h"

#include <propidl.h>
#include <propkey.h>

#include <algorithm>

#include "common.h"
#include "log.h"
#include "shell_columns.h"

namespace customlist {
namespace {

// 内建 5 列已经覆盖的属性：候选面必须剔掉，否则用户能加出两个"修改日期"，
// 两个列还会互相独立排序 —— 界面上无法分辨哪个是哪个。
bool BuiltinCoveredId(const std::wstring& id) {
    static const std::vector<std::wstring> kCovered = [] {
        std::vector<std::wstring> v;
        v.push_back(shellcolumns::ColumnIdToString(PKEY_ItemNameDisplay));
        v.push_back(shellcolumns::ColumnIdToString(PKEY_DateModified));
        v.push_back(shellcolumns::ColumnIdToString(PKEY_ItemTypeText));
        v.push_back(shellcolumns::ColumnIdToString(PKEY_Size));
        return v;
    }();
    return std::find(kCovered.begin(), kCovered.end(), id) != kCovered.end();
}

// FILETIME → "yyyy-MM-dd HH:mm"。
// **故意用 ISO 而不是本地化短日期**：扩展列按文本比较排序（见头文件说明），
// 只有 ISO 的文本序才等于时间序；"2026/1/5" 与 "2026/12/1" 按文本比是反的。
std::wstring FormatIso(const SYSTEMTIME& st) {
    wchar_t buf[32];
    swprintf(buf, 32, L"%04d-%02d-%02d %02d:%02d", static_cast<int>(st.wYear),
             static_cast<int>(st.wMonth), static_cast<int>(st.wDay),
             static_cast<int>(st.wHour), static_cast<int>(st.wMinute));
    return buf;
}

std::wstring FormatFileTime(const FILETIME& ft) {
    SYSTEMTIME utc{};
    if (!FileTimeToSystemTime(&ft, &utc)) return std::wstring();
    // 时区走 SystemTimeToTzSpecificLocalTime —— FileTimeToSystemTime 只拆字段不转时区。
    SYSTEMTIME local{};
    if (!SystemTimeToTzSpecificLocalTime(nullptr, &utc, &local)) local = utc;
    return FormatIso(local);
}

std::wstring FormatPropVariant(const PROPVARIANT& pv) {
    switch (pv.vt) {
        case VT_EMPTY:
        case VT_NULL:
            return std::wstring();
        case VT_LPWSTR:
            return pv.pwszVal ? std::wstring(pv.pwszVal) : std::wstring();
        case VT_BSTR:
            return pv.bstrVal ? std::wstring(pv.bstrVal, SysStringLen(pv.bstrVal)) : std::wstring();
        case VT_FILETIME:
            return FormatFileTime(pv.filetime);
        case VT_DATE: {
            // 属性存储一般不回 VT_DATE，但 shell 属性系统里确实有日期类属性用它，
            // 少一支就是"某些日期列全空"。
            SYSTEMTIME st{};
            if (!VariantTimeToSystemTime(pv.date, &st)) return std::wstring();
            return FormatIso(st);
        }
        case VT_UI8:
            return std::to_wstring(pv.uhVal.QuadPart);
        case VT_I8:
            return std::to_wstring(pv.hVal.QuadPart);
        case VT_UI4:
            return std::to_wstring(pv.ulVal);
        case VT_I4:
            return std::to_wstring(pv.lVal);
        case VT_BOOL:
            return pv.boolVal == VARIANT_FALSE ? L"否" : L"是";
        default:
            break;
    }
    // 多值属性（标记/作者最常见）：拼成一个单元格，用分号隔开。
    if (pv.vt == (VT_VECTOR | VT_LPWSTR) && pv.calpwstr.pElems) {
        std::wstring s;
        for (ULONG i = 0; i < pv.calpwstr.cElems; ++i) {
            if (pv.calpwstr.pElems[i] == nullptr) continue;
            if (!s.empty()) s += L"; ";
            s += pv.calpwstr.pElems[i];
        }
        return s;
    }
    return std::wstring();
}

// `IShellFolder2::GetDetailsEx` 给的是 VARIANT，属性存储给的是 PROPVARIANT。
// 两者对**简单类型**布局一致（vt + 保留位 + 联合体），所以逐项搬一下再复用
// FormatPropVariant —— 不写第二份"日期怎么格式化、布尔怎么翻译"。
// **不清空 pv**：里面的 BSTR / 数组内存归 VARIANT 所有，清就是把别人的内存释放掉。
std::wstring FormatVariant(const VARIANT& v) {
    // 【VT_DATE 是实测踩出来的】`GetDetailsEx` 对**文件夹**的"创建日期"返回
    // VT_DATE（OLE 自动化日期，double），不是 VT_FILETIME；属性存储那条路才给
    // FILETIME。少这一支的表现是"文件有日期、文件夹全空"。
    // 换算用 VariantTimeToSystemTime 而**不是** VariantTimeToFileTime：DATE 本身
    // 就是本地墙钟，再走一遍 SystemTimeToTzSpecificLocalTime 会把时区偏移叠两次。
    if (v.vt == VT_DATE) {
        SYSTEMTIME st{};
        if (!VariantTimeToSystemTime(v.date, &st)) return std::wstring();
        return FormatIso(st);
    }
    // 多值属性（作者/标记）在这里是 SAFEARRAY(BSTR)，与属性存储那条路的
    // VT_VECTOR|VT_LPWSTR 不是同一种表示，得单独拆。
    if (v.vt == (VT_ARRAY | VT_BSTR) && v.parray) {
        LONG lo = 0, hi = -1;
        if (FAILED(SafeArrayGetLBound(v.parray, 1, &lo)) ||
            FAILED(SafeArrayGetUBound(v.parray, 1, &hi)))
            return std::wstring();
        std::wstring s;
        for (LONG i = lo; i <= hi; ++i) {
            BSTR b = nullptr;
            if (FAILED(SafeArrayGetElement(v.parray, &i, &b)) || !b) continue;
            if (!s.empty()) s += L"; ";
            s += b;
            SysFreeString(b);
        }
        return s;
    }
    PROPVARIANT pv;
    PropVariantInit(&pv);
    pv.vt = v.vt;
    switch (v.vt) {
        case VT_BSTR: pv.bstrVal = v.bstrVal; break;
        case VT_FILETIME: {
            // VARIANT 的联合体里**没有** filetime 成员（那是 PROPVARIANT 才有）。
            // FILETIME 就是 8 字节，从 8 字节成员按位拆开即可。
            ULARGE_INTEGER u;
            u.QuadPart = v.ullVal;
            pv.filetime.dwLowDateTime = u.LowPart;
            pv.filetime.dwHighDateTime = u.HighPart;
            break;
        }
        case VT_UI8: pv.uhVal.QuadPart = v.ullVal; break;
        case VT_I8: pv.hVal.QuadPart = v.llVal; break;
        case VT_UI4: pv.ulVal = v.ulVal; break;
        case VT_I4: pv.lVal = v.lVal; break;
        case VT_BOOL: pv.boolVal = v.boolVal; break;
        default: break;
    }
    return FormatPropVariant(pv);
}

}  // namespace

// 候选面：**一张表两件事** —— 能加哪些列、它们归哪一类。
// 不直接复用 shellcolumns::KnownProperties()：那张表是给命令参数（view.props.list /
// view.sort.bykey）用的稳定面，往里加媒体/文档属性会改命令元数据；而候选面只服务
// 于本面板。两张表共享同一批 PKEY 宏，id 串都由 ColumnIdToString 现算，不手抄 GUID。
namespace {
struct ExtPropRow {
    PROPERTYKEY key;
    const wchar_t* title;
    const wchar_t* group;
};
const ExtPropRow kExtProps[] = {
    // 时间
    {PKEY_DateCreated, L"创建日期", L"时间"},
    {PKEY_DateAccessed, L"访问日期", L"时间"},
    {PKEY_Photo_DateTaken, L"拍摄日期", L"时间"},
    {PKEY_Media_Year, L"年份", L"时间"},
    // 文档
    {PKEY_Author, L"作者", L"文档"},
    {PKEY_Title, L"标题", L"文档"},
    {PKEY_Company, L"公司", L"文档"},
    {PKEY_Comment, L"注释", L"文档"},
    {PKEY_Keywords, L"标记", L"文档"},
    // 文件
    {PKEY_FileDescription, L"文件说明", L"文件"},
    {PKEY_OriginalFileName, L"原始文件名", L"文件"},
    {PKEY_ContentType, L"内容类型", L"文件"},
    {PKEY_FileName, L"文件名", L"文件"},
    {PKEY_FileCount, L"文件数", L"文件"},
    {PKEY_TotalFileSize, L"总大小", L"文件"},
    // 媒体
    {PKEY_Media_Duration, L"时长", L"媒体"},
    {PKEY_Music_AlbumTitle, L"专辑", L"媒体"},
    {PKEY_Music_Artist, L"艺术家", L"媒体"},
    {PKEY_Music_Genre, L"流派", L"媒体"},
};
}  // namespace

const std::vector<ColumnCandidate>& Candidates() {    // 函数内静态：第一次调用才构造 id 串（与 shellcolumns::KnownProperties 同款理由）。
    static const std::vector<ColumnCandidate> table = [] {
        std::vector<ColumnCandidate> out;
        for (const auto& e : kExtProps) {
            const std::wstring id = shellcolumns::ColumnIdToString(e.key);
            if (BuiltinCoveredId(id)) continue;
            out.push_back({id, e.title, e.group});
        }
        return out;
    }();
    return table;
}

std::wstring LabelForId(const std::wstring& id) {
    for (const auto& e : kExtProps)
        if (shellcolumns::ColumnIdToString(e.key) == id) return e.title;
    for (const auto& kp : shellcolumns::KnownProperties())
        if (kp.id == id) return kp.title;
    return id;   // 未知 id 原样显示：{GUID}:pid 好过空标题
}

void ReadValues(const std::wstring& path, const std::vector<std::wstring>& ids,
                std::vector<std::wstring>* out) {
    out->assign(ids.size(), std::wstring());
    if (path.empty() || ids.empty()) return;

    // 【为什么不是 SHGetPropertyStoreFromParsingName】实测过，它给不出这几列：
    // 创建日期 / 文件说明 / 公司 全部返回空，而**打开是成功的**（hr=S_OK）。
    // 原因不是权限或路径，是那个 store 的语义 —— 它只含"属性 handler 绑定"的
    // 属性，而详细信息视图里那几列是 **shell 文件夹自己算的**（文件系统时间、
    // PE 版本资源、扩展名→类型映射），handler 里根本没有。
    // 所以改用 `IShellFolder2::GetDetailsEx`：资源管理器详细信息视图取列的
    // **同一个 API**，它把"文件系统元数据 + handler 属性 + shell 计算值"合起来。
    PIDLIST_ABSOLUTE pidl = nullptr;
    if (FAILED(SHParseDisplayName(path.c_str(), nullptr, &pidl, 0, nullptr)) || !pidl) {
        static int logged = 0;
        if (logged++ < 5) LogDbg(L"[customlist] 扩展列解析路径失败 %s", path.c_str());
        return;
    }
    ComPtr<IShellFolder> parent;
    PCUITEMID_CHILD child = nullptr;
    ComPtr<IShellFolder2> folder2;
    if (SUCCEEDED(SHBindToParent(pidl, IID_IShellFolder,
                                 reinterpret_cast<void**>(&parent), &child)) &&
        parent)
        parent->QueryInterface(IID_IShellFolder2, reinterpret_cast<void**>(&folder2));
    // 兜底：拿不到 IShellFolder2 时退回属性存储。这条路上"时间/大小"类列会空，
    // 但 handler 属性（作者/标题/标记）还能取到 —— 比整列全空好。
    ComPtr<IPropertyStore> fallback;
    if (!folder2)
        SHGetPropertyStoreFromParsingName(path.c_str(), nullptr, GPS_DEFAULT,
                                          IID_IPropertyStore,
                                          reinterpret_cast<void**>(&fallback));

    for (size_t i = 0; i < ids.size(); ++i) {
        PROPERTYKEY key{};
        const bool parsed = shellcolumns::ColumnIdFromString(ids[i], &key);
        if (folder2 && child) {
            VARIANT v;
            VariantInit(&v);
            const HRESULT hr = parsed ? folder2->GetDetailsEx(child, &key, &v) : E_INVALIDARG;
            (*out)[i] = SUCCEEDED(hr) ? FormatVariant(v) : std::wstring();
            VariantClear(&v);
            continue;
        }
        PROPVARIANT pv;
        PropVariantInit(&pv);
        const HRESULT hr2 = (fallback && parsed) ? fallback->GetValue(key, &pv) : E_INVALIDARG;
        (*out)[i] = SUCCEEDED(hr2) ? FormatPropVariant(pv) : std::wstring();
        PropVariantClear(&pv);
    }
    CoTaskMemFree(pidl);
}

}  // namespace customlist
