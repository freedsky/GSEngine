#pragma once

// 存档版本链。
//
// 职责边界：这里只认**版本号**与 payload 的**形状差异**，不认字段语义。
// 每次加字段或改字段名 = SaveGame::kVersion 加一 + 写一个 Migrate_N_to_M，
// 读写流程一行都不用动。
//
// 三条规则：
//   1. 每个迁移函数只负责一个跨度（N → N+1），不跨版本。跨版本写在一起，
//      中间版本就永远没人测过。
//   2. 迁移必须**幂等**：同一份旧存档跑两次得到同样的结果。
//      不幂等的话，玩家连着读两次档会看到数值一次比一次怪。
//   3. 链断了就拒绝（返回 false + 原因），不"猜一个近似版本"。
//      猜错的症状是读档后某项数值莫名其妙——比读不出来难查得多。
//
// 当前只有 v1（首版），迁移表是空的。第一次真的要改格式时再 append，
// 现在凭空造一个 v0 出来"验证链路"等于给不存在的历史写代码。

#include <string>

#include <nlohmann/json.hpp>

namespace eva {

// 把 payload 从 from 迁到 to。
//
// 成功返回 true。失败返回 false 并把原因写进 error（不抛异常，工程约定）。
// from == to 时什么也不做、直接返回 true——这条让调用方不必先判版本。
[[nodiscard]] bool MigrateSave(nlohmann::json& payload, int from, int to,
                               std::string* error);

} // namespace eva
