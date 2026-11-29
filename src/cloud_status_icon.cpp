// 状态列图标的实现（设计说明、实测数字与两个坑都写在 cloud_status_icon.h 里）。
// 三块职责：① ShellFolder 绑目录的 IShellFolder2、按名字问 System.StorageProviderUIStatus；
// ② ParseUIStatus 把那份序列化属性存储解成"状态值 + 候选图标串（向量）+ 文字"；
// ③ IconFromRef / IconFromRefs / StatusIconForState 把资源串变成 HICON（进程级缓存）。
// 全部只做一次或每项一次，绘制端只查缓存。
#include "cloud_status_icon.h"

#include <objbase.h>
#include <oleauto.h>
#include <propvarutil.h>
#include <propsys.h>
#include <shlobj.h>
#include <shobjidl.h>

#include <map>
#include <mutex>
#include <set>
#include <string>
#include <vector>

namespace cloudsync {
namespace {

// 【IID 内联】本工程没有 initguid.h，且链接配置里 IID_* 只有 extern 声明没有定义
// （icon_resolve.cpp 处理 IImageList 时踩过同一个坑）。GUID 是系统固定值。
const GUID kIidPropertyDescription = {
    0x6f79d558, 0x3e96, 0x4549, {0xa1, 0xd1, 0x7d, 0x75, 0xd2, 0x28, 0x88, 0x14}};
const GUID kIidEnumTypeList = {
    0xa99400f4, 0x3d84, 0x4557, {0x94, 0xba, 0x12, 0x42, 0xfb, 0x2c, 0xc9, 0xa6}};
const GUID kIidEnumType = {
    0x11e1fbf9, 0x2d56, 0x4a6b, {0x8d, 0xb3, 0x7c, 0xd1, 0x93, 0xa4, 0x71, 0xf2}};
const GUID kIidEnumType2 = {
    0x9b6e051c, 0x5ddd, 0x4321, {0x90, 0x70, 0xfe, 0x2a, 0xcb, 0x55, 0xe7, 0x94}};
// IPersistSerializedPropStorage —— **不是** F9176EE2-...（那个 QI 会回 0x80004002）。
const GUID kIidPersistSps = {
    0xe318ad57, 0x0aa0, 0x450f, {0xac, 0xa5, 0x6f, 0xab, 0x71, 0x03, 0xd9, 0x17}};

// 序列化属性存储的三个入口。mingw 的 propsys.h 里没有这个接口，自己声明；
// 虚表顺序与 SDK 的 propsys.idl 一致（SetFlags / SetPropertyStorage / GetPropertyStorage）。
struct IPersistSps : public IUnknown {
    virtual HRESULT STDMETHODCALLTYPE SetFlags(DWORD flags) = 0;
    virtual HRESULT STDMETHODCALLTYPE SetPropertyStorage(const BYTE* psps, DWORD cb) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetPropertyStorage(BYTE** psps, DWORD* pcb) = 0;
};

// 属性名 → (枚举值 → 图标资源串)。两个线程都会用（探针线程解 blob、UI 线程兜底），
// 所以统一一把锁。表很小：真正用到的属性只有 System.StorageProviderState 一个。
std::map<std::wstring, std::map<unsigned, std::wstring>>& EnumRefTable() {
    static std::map<std::wstring, std::map<unsigned, std::wstring>> table;
    return table;
}
std::set<std::wstring>& EnumRefBuilt() {
    static std::set<std::wstring> built;
    return built;
}
std::mutex& EnumRefLock() {
    static std::mutex lock;
    return lock;
}

// 图标资源串 → HICON。nullptr 也存：坏串只试一次，不每帧重试。
//
// 【为什么失败也要缓存、但必须可清】失败分两种：
//   · 串本身是错的（provider 拼错了）—— 永久失败，重试没意义；
//   · 暂时取不到（DLL 正被覆盖写、网络盘还没挂上）—— 过一会儿就好了。
// 只缓存不清，第二种会**永久空白到进程重启**。所以另开一个"清失败项"的入口，
// 由属性变化通知（cloud_sync_probe 的 NoteAttributesChanged）捎带调一次：
// 正常情况零重试成本，状态变了才有一次重试机会。
std::map<std::wstring, HICON>& IconCache() {
    static std::map<std::wstring, HICON> cache;
    return cache;
}
std::mutex& IconLock() {
    static std::mutex lock;
    return lock;
}

// "C:\Windows\System32\imageres.dll,-1404" → HICON。
//
// 【索引语义，别想当然】ExtractIconEx 的 nIconIndex **原样传**：
//   · 负数 = 资源 ID（imageres.dll,-1404 就是负 ID，取到空心云）；
//   · 正数 = 图标表下标（WPS 的 kwpsdriverescore.dll,1 是**第 2 张**）。
// 上一版把正数取反（-index），于是 provider 用正下标给的自定义图标**永远取不到**，
// 本机实测 WPS「冲突」就这样被吞成空白格。取证（tmp_probe/probe_extractidx.cpp）：
//   kwpsdriverescore.dll  idx=1 → n=2 有图；idx=-1 → n=4 但 big/small 全 NULL
//   （-1 是"返回图标总数"的特殊语义，不是取第 1 张）
//   imageres.dll  idx=-1404 → 有图；idx=1404 → n=0
//
// 【这条函数是唯一"认格式"的地方，所以必须宽容】实际出现过的形态：
//   "%systemroot%\system32\imageres.dll,-1404"（带环境变量）/"imageres.dll,-1404"
//   （裸名，走 system32 补全）/"C:\...\x.dll,1"（正下标）/"C:\a,b\x.dll,1"（路径带
//   逗号，必须 rfind 取最后一个）。不认识就返回 nullptr，调用方不画 —— **绝不猜**。
bool ParseIconIndex(const wchar_t* s, int* out) {
    // 逗号后面那段必须是**整数**。不用 _wtoi：`_wtoi("bar")` 返回 0，于是 `x.dll,bar`
    // 会被当成"取第 0 张图标"画出来 —— 那是猜，而且是猜错的猜。
    if (!s || !*s) return false;
    bool negative = false;
    if (*s == L'-' || *s == L'+') {
        negative = (*s == L'-');
        ++s;
    }
    if (!*s) return false;
    long long v = 0;
    for (; *s; ++s) {
        if (*s < L'0' || *s > L'9') return false;
        v = v * 10 + (*s - L'0');
        if (v > 0x7FFFFFFFll) return false;
    }
    *out = static_cast<int>(negative ? -v : v);
    return true;
}

// IStream → 字节序列。【必须设上限】provider 给的是一条任意流：读不完的流会让探针
// 线程永久卡在这里 —— 表现是"整列状态图标再也不更新"且无任何报错。UIStatus blob
// 实际只有几百字节到几 KB，1 MB 已宽到离谱。
constexpr size_t kMaxBlobBytes = 1u << 20;

bool StreamBytes(IStream* stream, std::vector<BYTE>* out) {
    if (!stream || !out) return false;
    out->clear();                                   // 下面 Seek 回 0，追加语义会重复
    LARGE_INTEGER zero{};
    stream->Seek(zero, STREAM_SEEK_SET, nullptr);   // 不可 seek 的流按当前位置读
    BYTE buf[4096];
    for (;;) {
        const size_t room = kMaxBlobBytes - out->size();
        if (room == 0) break;
        ULONG got = 0;
        if (FAILED(stream->Read(buf, sizeof(buf), &got)) || got == 0) break;
        out->insert(out->end(), buf, buf + (got < room ? got : room));
    }
    return !out->empty();
}

HICON ExtractFromRef(const std::wstring& ref) {
    if (ref.empty()) return nullptr;
    // 环境变量：先问所需长度再展开。固定 512 缓冲在超长串上会**直接失败**
    // （ExpandEnvironmentStringsW 返回 0），表现就是"某个 provider 的图标永远空白"。
    std::wstring path = ref;
    const DWORD need = ExpandEnvironmentStringsW(ref.c_str(), nullptr, 0);
    if (need > 1) {
        std::vector<wchar_t> buf(need);
        if (ExpandEnvironmentStringsW(ref.c_str(), buf.data(), need)) path.assign(buf.data());
    }
    // 去掉可能存在的引号（"dll,idx" 这种写法 provider 也会给）。
    while (!path.empty() && (path.back() == L' ' || path.back() == L'\r')) path.pop_back();
    if (path.size() >= 2 && path.front() == L'"' && path.back() == L'"')
        path = path.substr(1, path.size() - 2);

    // 用 rfind：路径本身可能带逗号（"C:\a,b\x.dll,1"）。官方 GetImageReference 的
    // 约定是 "<dll>,-<resid>"、且注明"可直接交给 PathParseIconLocation"，
    // 而那个 API 只吃 MAX_PATH 缓冲、不处理引号，所以这里自己切更稳。
    const size_t comma = path.rfind(L',');
    if (comma == std::wstring::npos) return nullptr;
    int index = 0;
    if (!ParseIconIndex(path.c_str() + comma + 1, &index)) return nullptr;
    path.resize(comma);
    if (path.empty()) return nullptr;

    HICON icon = nullptr;
    if (ExtractIconExW(path.c_str(), index, &icon, nullptr, 1) && icon) return icon;
    // provider 有时只给裸文件名（"shell32.dll,-259"）：ExtractIconEx 不走系统目录搜索，
    // 补一次 system32 再试。仍然失败就返回 nullptr，调用方不画图标。
    if (path.find(L'\\') == std::wstring::npos) {
        wchar_t sys[MAX_PATH];
        if (GetSystemDirectoryW(sys, MAX_PATH)) {
            const std::wstring full = std::wstring(sys) + L"\\" + path;
            if (ExtractIconExW(full.c_str(), index, &icon, nullptr, 1) && icon) return icon;
        }
    }
    return nullptr;
}

// 向属性系统问"这个属性的枚举值各配哪张图"。一个属性只问一次。
void BuildEnumRefs(const std::wstring& propName) {
    EnumRefBuilt().insert(propName);   // 先置位：失败也不反复重试
    IPropertyDescription* desc = nullptr;
    if (FAILED(PSGetPropertyDescriptionByName(propName.c_str(), kIidPropertyDescription,
                                              (void**)&desc)) ||
        !desc)
        return;
    IPropertyEnumTypeList* list = nullptr;
    if (SUCCEEDED(desc->GetEnumTypeList(kIidEnumTypeList, (void**)&list)) && list) {
        auto& table = EnumRefTable()[propName];
        UINT count = 0;
        list->GetCount(&count);
        for (UINT i = 0; i < count; ++i) {
            IPropertyEnumType* type = nullptr;
            if (FAILED(list->GetAt(i, kIidEnumType, (void**)&type)) || !type) continue;
            PROPVARIANT value;
            PropVariantInit(&value);
            if (SUCCEEDED(type->GetValue(&value)) && value.vt == VT_UI4) {
                IPropertyEnumType2* type2 = nullptr;
                if (SUCCEEDED(type->QueryInterface(kIidEnumType2, (void**)&type2)) && type2) {
                    LPWSTR ref = nullptr;
                    if (SUCCEEDED(type2->GetImageReference(&ref)) && ref) {
                        table[value.ulVal] = ref;
                        CoTaskMemFree(ref);
                    }
                    type2->Release();
                }
            }
            PropVariantClear(&value);
            type->Release();
        }
        list->Release();
    }
    desc->Release();
}

// 查某个属性的某个枚举值配的图。没有就返回空串。
std::wstring EnumRefFor(const std::wstring& propName, unsigned value) {
    std::lock_guard<std::mutex> guard(EnumRefLock());
    if (EnumRefBuilt().find(propName) == EnumRefBuilt().end()) BuildEnumRefs(propName);
    const auto prop = EnumRefTable().find(propName);
    if (prop == EnumRefTable().end()) return std::wstring();
    const auto hit = prop->second.find(value);
    return hit == prop->second.end() ? std::wstring() : hit->second;
}

// 把一份序列化属性存储灌进内存存储。失败返回 nullptr。
//
// 【必须**先 SetFlags 再 SetPropertyStorage**】实测：不调 SetFlags 直接灌，本机
// 稳定崩在 PROPSYS 里（0xC0000005，访问类型 8 = 跳到不可执行内存）。虚表 6 个槽
// 全是 PROPSYS 的真代码，所以不是槽位错，是存储内部状态没初始化。
// FPSPS_READONLY=1：字节归调用方所有，存储只读不写、也不接管所有权 —— 我们的
// 字节来自 IStream / VT_BLOB，本来就不该被它改。
constexpr DWORD kFpspsReadOnly = 0x1;

IPropertyStore* OpenBlob(const BYTE* bytes, ULONG cb) {
    if (!bytes || cb < 4) return nullptr;
    IPropertyStore* mem = nullptr;
    if (FAILED(PSCreateMemoryPropertyStore(IID_IPropertyStore, (void**)&mem)) || !mem)
        return nullptr;
    IPersistSps* persist = nullptr;
    if (FAILED(mem->QueryInterface(kIidPersistSps, (void**)&persist)) || !persist) {
        mem->Release();
        return nullptr;
    }
    persist->SetFlags(kFpspsReadOnly);
    const HRESULT hr = persist->SetPropertyStorage(bytes, cb);
    persist->Release();
    if (FAILED(hr)) {
        mem->Release();
        return nullptr;
    }
    return mem;
}

std::wstring GetString(IPropertyStore* store, const wchar_t* name) {
    PROPERTYKEY key{};
    if (FAILED(PSGetPropertyKeyFromName(name, &key))) return std::wstring();
    PROPVARIANT pv;
    PropVariantInit(&pv);
    std::wstring out;
    if (SUCCEEDED(store->GetValue(key, &pv)) && pv.vt == VT_LPWSTR && pv.pwszVal) out = pv.pwszVal;
    PropVariantClear(&pv);
    return out;
}

// 取一个字符串属性的**全部**项（自定义状态的 Values / IconReferences 都是向量）。
//
// 【为什么不能只取第 0 项】IconReferences 是"这一项挂了哪几个自定义状态"的向量，
// 而且 provider 完全可以把当前状态排在后面；更要紧的是第 0 项引用的 DLL 可能已经
// 卸载、正在被覆盖写、或者串拼错 —— 只认第 0 项的结果是**整格空白**，明明第 1 项
// 能取到图。判"能不能取到图"要真去 ExtractIconEx，那是 IconFromRefs 的事；
// 解析层只负责把候选**一个不落地**交出去。
//
// 三种形态都认（provider 手写属性时这三种都见过）：
//   VT_VECTOR|VT_LPWSTR  → 标准写法
//   VT_VECTOR|VT_VARIANT → 有些 provider 用 variant 向量包一层
//   VT_LPWSTR            → 只有一个值时直接写单串
void AllStrings(IPropertyStore* store, const wchar_t* name, std::vector<std::wstring>* out) {
    if (!store || !out) return;
    PROPERTYKEY key{};
    if (FAILED(PSGetPropertyKeyFromName(name, &key))) return;
    PROPVARIANT pv;
    PropVariantInit(&pv);
    if (SUCCEEDED(store->GetValue(key, &pv))) {
        if (pv.vt == (VT_VECTOR | VT_LPWSTR) && pv.calpwstr.pElems) {
            for (ULONG i = 0; i < pv.calpwstr.cElems; ++i)
                if (pv.calpwstr.pElems[i]) out->emplace_back(pv.calpwstr.pElems[i]);
        } else if (pv.vt == (VT_VECTOR | VT_VARIANT) && pv.capropvar.pElems) {
            for (ULONG i = 0; i < pv.capropvar.cElems; ++i) {
                const PROPVARIANT& e = pv.capropvar.pElems[i];
                if (e.vt == VT_LPWSTR && e.pwszVal) out->emplace_back(e.pwszVal);
            }
        } else if (pv.vt == VT_LPWSTR && pv.pwszVal) {
            out->emplace_back(pv.pwszVal);
        }
    }
    PropVariantClear(&pv);
}

// 一份 UIStatus 字节 → 状态值 + 候选图标串 + 文字。
//
// 【为什么按 System.PropList.StatusIcons 遍历】那份清单是 shell 自己写的
// （"prop:System.StorageProviderState;System.StorageProviderCustomStates"），
// 也就是说"这一列该看哪几个属性"由系统决定。我们不预设属性名 —— 清单里出现
// 什么就解什么，将来 provider 多挂一个属性也自动跟上。
//
// 【状态值不能被别的属性污染，也不能被后来的属性覆盖】原实现是"见到 UI4 就赋给
// providerState"，两个方向都错：
//   · 清单里出现第二个 UI4 时，后一个会把前一个盖掉（合成 blob 实测：1 被 99 覆盖，
//     整列图标从空心云变成"没有图"）；
//   · 反过来，清单里没有 System.StorageProviderState 时，会凭空编一个状态值出来
//     （provider 只给自定义状态的情形实测得到 99）。
// 协议里"同步状态"这个语义**只属于** System.StorageProviderState，所以 providerState
// 只按名字认。别的 UI4 属性仍然有用：拿它的值去查**它自己**的枚举配图表 —— 这才是
// "不预设属性名"的正解（清单里挂什么属性、就按那个属性的枚举表取图）。
const wchar_t* const kStatePropName = L"System.StorageProviderState";

bool ParseUIStatus(const BYTE* bytes, ULONG cb, StatusIcon* out) {
    IPropertyStore* ui = OpenBlob(bytes, cb);
    if (!ui) return false;
    const std::wstring spec = GetString(ui, L"System.PropList.StatusIcons");
    std::vector<std::wstring> customRefs;
    std::wstring enumIcon;
    size_t pos = 0;
    while (pos <= spec.size()) {
        size_t semi = spec.find(L';', pos);
        if (semi == std::wstring::npos) semi = spec.size();
        std::wstring name = spec.substr(pos, semi - pos);
        pos = semi + 1;
        const size_t colon = name.find(L':');   // 去掉 "prop:" 前缀
        if (colon != std::wstring::npos) name = name.substr(colon + 1);
        if (name.empty()) continue;
        PROPERTYKEY key{};
        if (FAILED(PSGetPropertyKeyFromName(name.c_str(), &key))) continue;
        PROPVARIANT pv;
        PropVariantInit(&pv);
        if (FAILED(ui->GetValue(key, &pv))) {
            PropVariantClear(&pv);
            continue;
        }
        if (pv.vt == VT_UI4) {
            // 状态值只认协议属性；配图则按**这个属性自己的**枚举表查。
            if (name == kStatePropName) out->providerState = pv.ulVal;
            if (enumIcon.empty()) enumIcon = EnumRefFor(name, pv.ulVal);
        } else if (pv.vt == (VT_VECTOR | VT_UI1) || pv.vt == VT_BLOB) {
            // 内嵌的自定义状态 blob：provider 自己的图标与文字
            const BYTE* inner = pv.vt == VT_BLOB ? pv.blob.pBlobData : pv.caub.pElems;
            const ULONG innerCb = pv.vt == VT_BLOB ? pv.blob.cbSize : pv.caub.cElems;
            if (IPropertyStore* cs = OpenBlob(inner, innerCb)) {
                // 只解一份 blob（清单里出现两次同一个 blob 时不重复收集）
                if (customRefs.empty())
                    AllStrings(cs, L"System.ItemCustomState.IconReferences", &customRefs);
                if (out->text.empty()) {
                    std::vector<std::wstring> values;
                    AllStrings(cs, L"System.ItemCustomState.Values", &values);
                    for (size_t i = 0; i < values.size(); ++i) {
                        if (i) out->text += L"、";
                        out->text += values[i];
                    }
                }
                cs->Release();
            }
        }
        PropVariantClear(&pv);
    }
    ui->Release();
    // 候选顺序：provider 自定义状态（**全部**）→ 标准枚举配图（兜底）。
    // provider 自定义状态优先，那是 provider 自己对这一项的说法（"冲突/上传失败"）；
    // 标准状态只是它没给图时的退路。两者都没有 = 这一项没有状态图标。
    out->iconRefs = customRefs;
    if (!enumIcon.empty()) out->iconRefs.push_back(enumIcon);
    return true;
}

// 把 GetDetailsEx 给的 VARIANT 取成字节序列。
// 【坑】blob 属性经 GetDetailsEx 出来是 VT_UNKNOWN，QI 出来是 IStream（不是
// IPropertyStore）。少数路径回 SAFEARRAY，两种都认。
bool VariantToBytes(const VARIANT& v, std::vector<BYTE>* out) {
    if (v.vt == VT_UNKNOWN && v.punkVal) {
        IStream* stream = nullptr;
        if (FAILED(v.punkVal->QueryInterface(IID_IStream, (void**)&stream)) || !stream)
            return false;
        // 读取逻辑与上限统一在 StreamBytes：这是**外部给的流**，不设上限就等于把
        // 探针线程的性命交给 provider 的返回值。
        const bool ok = StreamBytes(stream, out);
        stream->Release();
        return ok;
    }
    if (v.vt == (VT_ARRAY | VT_UI1) && v.parray) {
        const ULONG cb = v.parray->rgsabound[0].cElements;
        void* data = nullptr;
        if (FAILED(SafeArrayAccessData(v.parray, &data)) || !data) return false;
        out->assign(static_cast<const BYTE*>(data), static_cast<const BYTE*>(data) + cb);
        SafeArrayUnaccessData(v.parray);
        return !out->empty();
    }
    return false;
}

}  // namespace

ShellFolder::~ShellFolder() { Close(); }

void ShellFolder::Close() {
    if (folder2_) {
        folder2_->Release();
        folder2_ = nullptr;
    }
    if (base_) {
        base_->Release();
        base_ = nullptr;
    }
    dir_.clear();
}

bool ShellFolder::Open(const std::wstring& dir) {
    Close();
    if (dir.empty()) return false;
    PIDLIST_ABSOLUTE dirPidl = nullptr;
    if (FAILED(SHParseDisplayName(dir.c_str(), nullptr, &dirPidl, 0, nullptr)) || !dirPidl)
        return false;
    IShellFolder* desktop = nullptr;
    IShellFolder* base = nullptr;
    if (SUCCEEDED(SHGetDesktopFolder(&desktop)) && desktop) {
        desktop->BindToObject(dirPidl, nullptr, IID_IShellFolder, (void**)&base);
        desktop->Release();
    }
    CoTaskMemFree(dirPidl);
    if (!base) return false;
    IShellFolder2* folder2 = nullptr;
    if (FAILED(base->QueryInterface(IID_IShellFolder2, (void**)&folder2)) || !folder2) {
        base->Release();
        return false;
    }
    base_ = base;
    folder2_ = folder2;
    dir_ = dir;
    return true;
}

bool ShellFolder::Query(const std::wstring& name, StatusIcon* out) const {
    if (!base_ || !folder2_ || !out || name.empty()) return false;
    PROPERTYKEY key{};
    if (FAILED(PSGetPropertyKeyFromName(L"System.StorageProviderUIStatus", &key))) return false;

    // 名字 → pidl。不用 EnumObjects：36 项光 GetDisplayNameOf 就要 130+ ms，
    // 而列表本身已经有名字了，用到哪个解析哪个。
    std::wstring buffer = name;
    PIDLIST_ABSOLUTE pidl = nullptr;
    ULONG eaten = 0;
    if (FAILED(base_->ParseDisplayName(nullptr, nullptr, &buffer[0], &eaten, &pidl, nullptr)) ||
        !pidl)
        return false;

    VARIANT value;
    VariantInit(&value);
    const HRESULT hr = folder2_->GetDetailsEx(reinterpret_cast<PCUITEMID_CHILD>(pidl), &key, &value);
    CoTaskMemFree(pidl);
    if (FAILED(hr)) {
        VariantClear(&value);
        return false;
    }
    std::vector<BYTE> bytes;
    const bool got = VariantToBytes(value, &bytes);
    VariantClear(&value);
    if (!got) return false;
    return ParseUIStatus(bytes.data(), static_cast<ULONG>(bytes.size()), out);
}

HICON IconFromRef(const std::wstring& ref) {
    if (ref.empty()) return nullptr;
    std::lock_guard<std::mutex> guard(IconLock());
    const auto hit = IconCache().find(ref);
    if (hit != IconCache().end()) return hit->second;
    const HICON icon = ExtractFromRef(ref);
    IconCache()[ref] = icon;
    return icon;
}

HICON IconFromRefs(const std::vector<std::wstring>& refs) {
    for (const std::wstring& ref : refs) {
        if (ref.empty()) continue;
        if (HICON icon = IconFromRef(ref)) return icon;
    }
    return nullptr;
}

void ClearFailedIcons() {
    std::lock_guard<std::mutex> guard(IconLock());
    for (auto it = IconCache().begin(); it != IconCache().end();) {
        if (it->second) {
            ++it;
            continue;
        }
        it = IconCache().erase(it);   // 借出的 HICON 归 DLL 所有，这里只丢缓存项
    }
}

HICON StatusIconForState(unsigned providerState) {
    if (providerState == 0) return nullptr;
    const std::wstring ref = EnumRefFor(L"System.StorageProviderState", providerState);
    return IconFromRef(ref);
}

}  // namespace cloudsync
