#pragma once

// 3 槽存档的**外壳**读写。
//
// 分层（这一点决定了本文件能认识什么）：
//   framework 在 game 之下，所以这里**不认识任何游戏字段**。它只处理
//       { "version": N, "savedAt": "…", "payload": { … } }
//   这一层外壳；payload 里放队伍还是放关卡进度，与本层无关。
//   反过来写（本层接口收 game::GameState）会让 framework 依赖 game，成环。
//   GameState.h 的注释写的就是这个分工：那边管字段级 JSON 往返，
//   这边管 3 槽、原子写、版本闸门。
//
// 目录选择：assets/saves/slotN.sav。
//   现在没有"安装目录 / 用户目录"的概念，放在 assets 下可以直接打开看、直接手改，
//   这正是选 JSON 的目的。发布成产品时应迁到 %APPDATA%，见 BACKLOG。

#include <string>

#include <nlohmann/json.hpp>

namespace eva {

// 读写结果。用枚举而不是 bool：调用方必须区分"槽是空的"与"槽里的文件坏了"——
// 前者在存档界面显示"（空）"，后者要提示"存档损坏"，一个 bool 分不出来。
enum class SaveResult {
    Ok = 0,
    BadSlot,            // 槽号不在 [1, kSlotCount]
    BadPayload,         // 写入时 payload 不是对象（外壳无处塞 version）
    NotFound,           // 文件不存在（空槽）
    Unreadable,         // 存在但打不开（权限/被占用）
    BadJson,            // JSON 解析失败（语法错误）
    BadEnvelope,        // 解析成功但外壳不全：顶层非对象 / 缺 version / 缺 payload
    UnsupportedVersion, // 版本超出可迁移范围（太旧无迁移路径，或来自更新的引擎）
    WriteFailed,        // 建目录 / 写临时文件 / rename 任一步失败
};

[[nodiscard]] const char* SaveResultName(SaveResult result) noexcept;

class SaveGame {
public:
    static constexpr int kSlotCount = 3;

    // 版本号的**唯一来源**：写入时写它，读入时以它为目标。
    // 改格式 = 这个数 +1 + 在 SaveMigrations 里 append 一个 Migrate_N_to_M。
    static constexpr int kVersion = 1;

    [[nodiscard]] static bool IsValidSlot(int slot) noexcept;

    // 存档目录（统一用 '/'，带结尾斜杠）。测试可用 SetDirectoryForTests 覆盖。
    [[nodiscard]] static std::string Directory();

    // <Directory()>slotN.sav；槽号非法或资源根目录不可用时返回空串。
    [[nodiscard]] static std::string SlotPath(int slot);

    [[nodiscard]] static bool Exists(int slot);

    // 写。**先写 slotN.tmp，再 rename 覆盖**：中途断电最坏是留下一个 tmp，
    // 原存档仍然完整；rename 本身失败时原文件一个字节都不会动。
    //
    // payload 必须是对象——外壳要往里塞 version 与 savedAt，数组/标量无处可塞。
    static SaveResult Write(int slot, const nlohmann::json& payload);

    // 读。成功时 out 是**已迁移到 kVersion** 的 payload。
    // 失败时 out 一个字段都不动：调用方手里的 GameState 保持原状，
    // 不会出现"读档失败但队伍被清空"。
    static SaveResult Read(int slot, nlohmann::json& out);

    // 只读外壳：拿版本与 payload，**不做迁移**。
    // 存档界面要显示"Lv3 · 金币 120"时必须走 Peek 再让 game 层解释 payload，
    // 因为本层不认识 level/gold 这些字段。
    static SaveResult Peek(int slot, int& version, nlohmann::json& payload,
                           std::string* savedAt = nullptr);

    // 删除槽文件。不存在也算成功（幂等）。tmp 不删——它是崩溃残留，
    // 下次 Write 会覆盖，删它反而可能删掉正在写的文件。
    static bool Delete(int slot);

    // 测试专用：把存档目录换到临时目录，避免用例覆盖玩家真实存档。
    // 传空串恢复默认（assets/saves）。
    static void SetDirectoryForTests(std::string directory);
};

} // namespace eva
