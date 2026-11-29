// 输入端的配置边界（R15：input 不得直接依赖 platform/config）。
//
// 【为什么是接口而不是直接读 Config::Get()】序列开关、鼠标路径、键位文件路径
// 这些配置以前由 InputRouter / overlay 直接向 Config 单例读 —— 让输入端依赖了
// 业务配置层。现在每个读点改成细粒度 getter，本文件不 include config.h，
// App 层实现接口并转发到 Config。于是 input 层只依赖 contract 级抽象，方向单向。
//
// 【键位为什么不在这个接口里】键位表（data/keymap.json）是**纯数据文件**，
// 读写都由 keymap.h/.cpp 承担（LoadKeymap / SaveKeymap），不经过 Config。
// 以前用户改动存进 settings.json 的 hotkeys 段 —— 那是第二份真相，手改
// keymap.json 会被它压着不生效。现在改键直接改写 keymap.json 里那条的 key 字段。
#pragma once
#include <string>
#include <utility>
#include <vector>

struct InputConfig {
    virtual ~InputConfig() = default;

    // ---- 读：与原 Config::Get().s().X / Config::Get().Path() 逐项对应 ----
    virtual std::wstring KeymapPath() const = 0;
    virtual std::wstring MousePath() const = 0;
    virtual bool SeqUniqueAuto() const = 0;
    virtual bool SeqSingleInstant() const = 0;
    virtual bool SeqEnabled() const = 0;
    virtual bool SeqShowHints() const = 0;
    virtual int SeqTimeoutMs() const = 0;
    virtual int HoldDelayMs() const = 0;
};
