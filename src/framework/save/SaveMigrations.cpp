#include "framework/save/SaveMigrations.h"

#include <array>
#include <format>
#include <utility>

namespace eva {
namespace {

// 一条迁移 = 恰好一个版本跨度。fn 直接改 payload，返回 false 表示这份存档迁不动。
//
// 现在表是空的：v1 是首版，既没有更旧的格式，也没有 v2。
// 第一次真的要加字段时，写：
//     bool Migrate_1_to_2(nlohmann::json& p) {
//         p["openedChests"] = nlohmann::json::array();
//         return true;
//     }
// 然后往表里加 {1, 2, &Migrate_1_to_2}。读写流程一行都不用改——这就是这一层存在的理由。
struct Migration {
    int from;
    int to;
    bool (*fn)(nlohmann::json&);
};

// std::array<Migration, 0> 而不是 Migration[0]：零长数组不是标准 C++，
// 只是部分编译器的扩展（MSVC 会当成警告放过去，GCC 直接报错）。
constexpr std::array<Migration, 0> kMigrations{};

} // namespace

bool MigrateSave(nlohmann::json& payload, int from, int to, std::string* error) {
    auto fail = [error](std::string message) {
        if (error != nullptr) {
            *error = std::move(message);
        }
        return false;
    };

    if (from == to) {
        return true;
    }
    if (from < 1) {
        return fail(std::format("来源版本 v{} 非法（最小 v1）", from));
    }
    if (from > to) {
        // 更新版本的引擎写出的存档。降级迁移不在支持范围内：
        // 那需要知道"未来的字段怎么丢"，而未来字段还不存在。
        return fail(std::format("存档版本 v{} 高于本引擎的 v{}（请更新游戏）", from, to));
    }

    int current = from;
    while (current < to) {
        const Migration* hit = nullptr;
        for (const Migration& migration : kMigrations) {
            if (migration.from == current) {
                hit = &migration;
                break;
            }
        }
        if (hit == nullptr) {
            return fail(std::format("缺少 v{} → v{} 的迁移路径", current, current + 1));
        }

        // 跨度必须恰好 1。允许一条迁移跨多级，会让中间版本永远没有测试覆盖，
        // 而中间版本恰恰是"两年前的存档"必经的那一格。
        if (hit->to != current + 1) {
            return fail(std::format("迁移 v{} → v{} 跨了多级（规则：每步只加一）", hit->from,
                                    hit->to));
        }

        if (!hit->fn(payload)) {
            return fail(std::format("v{} → v{} 迁移函数返回失败", hit->from, hit->to));
        }
        current = hit->to;
    }
    return true;
}

} // namespace eva
