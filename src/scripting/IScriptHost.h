#pragma once

#include <string>
#include <vector>

#include "framework/Entity.h"

namespace gs {

// 脚本实例句柄：宿主发还给引擎侧的不透明整数，0 表示无效。
using ScriptInstanceHandle = u64;

// [SerializeField] 字段元数据（S4.4 Inspector 脚本卡片按类型选 drawer）。
struct ScriptFieldInfo {
    std::string name;
    std::string type; // int / float / bool / string / enum / int[] / float[] / bool[] / script
    std::vector<std::string> enumNames;
    std::vector<int> enumValues;
};

// 生命周期相位（与 Unity 工作流对齐；触发时机由 ScriptSystem 统一驱动）。
enum class ScriptLifecycle : u8 {
    Awake = 0,
    OnEnable,
    Start,
    Update,
    LateUpdate,
    OnDisable,
    OnDestroy,
};

// ---- IScriptHost ------------------------------------------------------------
// 引擎可见的唯一脚本宿主抽象。实现与具体运行时的全部交互封装在 backend/ 下；
// 本接口不出现任何运行时实现词汇，引擎其它模块只认这个接口。
class IScriptHost {
public:
    virtual ~IScriptHost() = default;

    // 初始化运行时。失败返回 false（由实现记 ERROR，引擎继续无脚本运行）。
    [[nodiscard]] virtual bool Initialize() = 0;

    // 释放全部实例与运行时资源。
    virtual void Shutdown() = 0;

    // 扫描可用脚本类名（每次装载/重载后调用）。
    [[nodiscard]] virtual std::vector<std::string> ScanTypes() = 0;

    // 脚本类执行序（DefaultExecutionOrder，未标注为 0）。
    [[nodiscard]] virtual int GetExecutionOrder(const std::string& scriptName) = 0;

    // 脚本类 [SerializeField] 字段元数据（按字段名排序；未知类返回空）。
    [[nodiscard]] virtual std::vector<ScriptFieldInfo> GetFieldSchema(
        const std::string& scriptName) = 0;

    // 创建实例：scriptName 为脚本类名，jsonBlock 为字段 JSON 对象文本，entity 为所属实体；
    // executionOrder / entityOrder / componentOrder 为三级排序键（宿主据此排序，不在帧内排序）。
    // 返回 0 表示失败。
    [[nodiscard]] virtual ScriptInstanceHandle CreateInstance(const std::string& scriptName,
                                                              const std::string& jsonBlock,
                                                              EntityId entity, int executionOrder,
                                                              int entityOrder,
                                                              int componentOrder) = 0;

    // 调用生命周期回调。异常由宿主捕获并记录，不得向外抛出。
    virtual void InvokeLifecycle(ScriptInstanceHandle handle, ScriptLifecycle phase,
                                 float deltaSeconds) = 0;

    // 每帧主批入口（宿主内部按执行序循环全部活跃实例：Start 懒调 + Update，单次跨界）。
    virtual void Tick(float deltaSeconds) = 0;

    // 每帧 LateUpdate 批（与 Tick 同一执行序，单次跨界）。
    virtual void LateUpdate(float deltaSeconds) = 0;

    // 安全点结算：脚本 Enabled 切换的 OnDisable/OnEnable（单次跨界）。
    virtual void Settle() = 0;

    // 实体级启用状态切换（false 时宿主跳过该实例，不销毁实例）。
    virtual void SetInstanceActive(ScriptInstanceHandle handle, bool active) = 0;

    // 反射导出实例字段 JSON 对象文本。
    [[nodiscard]] virtual std::string ExportJson(ScriptInstanceHandle handle) = 0;

    // 运行时回填字段（Play 中 Inspector 修改脚本字段 → 实时写入运行实例）；失败返回 false。
    virtual bool SetFields(ScriptInstanceHandle handle, const std::string& jsonFields) = 0;

    // 销毁实例（释放托管侧句柄）。
    virtual void DestroyInstance(ScriptInstanceHandle handle) = 0;

    // ---- 脚本程序集装载（S2 显式路径；S4 由项目脚本构建产物驱动）----
    [[nodiscard]] virtual bool LoadScriptAssembly(const std::string& assemblyPath) = 0;
    [[nodiscard]] virtual bool UnloadScriptAssembly() = 0;

    // ---- 调试/自测观测 ----
    [[nodiscard]] virtual usize InstanceCount() const = 0;
    [[nodiscard]] virtual bool IsScriptAssemblyAlive() = 0;
};

} // namespace gs
