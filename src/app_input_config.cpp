// App 侧 InputConfig 实现：把输入端的配置读转发到 Config 单例。
//
// 【为什么单独一个 TU】app.cpp 已在行数棘轮边界上（917 记账）。这段是纯粹的
// "接口适配"（InputConfig 的虚方法 → Config 的静态访问），与 App 的业务编排
// 无关，单开一个文件既守住行数，也让"输入端配置边界"这一层可见。
// 依赖方向：app → config（下层），符合单向；输入端只见 InputConfig 抽象（R15）。
//
// 【键位为什么没在这里】data/keymap.json 的读写由 keymap.h/.cpp 直接承担
// （纯数据 IO，不经过 Config），输入端改完内存表就调 SaveKeymap 落盘。
// 以前这里有一整套覆盖表转发（HotkeyOverrides / SetHotkeyOverride / Save），
// 那是 settings.json 作为第二份真相的通道，已随覆盖表一起删除。
#include "input_config.h"

#include "config.h"

class AppInputConfig final : public InputConfig {
public:
    std::wstring KeymapPath() const override { return Config::Get().KeymapPath(); }
    std::wstring MousePath() const override { return Config::Get().MousePath(); }
    bool SeqUniqueAuto() const override { return Config::Get().s().seqUniqueAuto; }
    bool SeqSingleInstant() const override { return Config::Get().s().seqSingleInstant; }
    bool SeqEnabled() const override { return Config::Get().s().seqEnabled; }
    bool SeqShowHints() const override { return Config::Get().s().seqShowHints; }
    int SeqTimeoutMs() const override { return Config::Get().s().seqTimeoutMs; }
    int HoldDelayMs() const override { return Config::Get().s().holdDelayMs; }
};

// 供 App 持有的单例式适配器（无状态，一个进程一份）。
InputConfig& AppInputConfigInstance() {
    static AppInputConfig instance;
    return instance;
}
