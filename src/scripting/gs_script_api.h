#pragma once

// ---- 脚本系统跨界函数表（唯一真身）-------------------------------------------
// 台账镜像：docs/脚本系统API清单.md。规则：
//   1. 只增不改：禁止修改既有函数签名/语义/序号；废弃保留并标记，序号永不复用。
//   2. 首两字段固定为 apiVersion / structSize，宿主装载时校验，不匹配拒载。
//   3. 只允许 POD 与 GsEntityId（u64）；字符串 UTF-8 const char*，当帧有效；禁止对象指针。
//   4. 命名 gs_<域>_<动作>；同域相邻。

#include <cstdint>

#define GS_SCRIPT_API_VERSION 1u
// 脚本 SDK 语义版本（S4.1 联动规则）：函数表任何变更（增函数/废弃/语义修正）= 本版本 minor bump；
// apiVersion 仅在破坏兼容时 bump major（structSize/序号规则由装载校验兜底）。
#define GS_SCRIPT_SDK_VERSION "1.1.0"

#if defined(_WIN32)
#define GS_SCRIPT_API_EXPORT __declspec(dllexport)
#else
#define GS_SCRIPT_API_EXPORT
#endif

// 引擎实体身份：Handle 的 64 位编码（高 32 位 index，低 32 位 generation）。
typedef uint64_t GsEntityId;

// 组件句柄（S5）：仅引擎侧可解释，句柄在实体销毁/组件移除后自动失效（is_valid=false）。
typedef uint64_t GsComponentId;

typedef struct GsScriptApi {
    uint32_t apiVersion;
    uint32_t structSize;

    // ---- log（3）----
    void (*log_info)(const char* msg);
    void (*log_warn)(const char* msg);
    void (*log_error)(const char* msg);

    // ---- entity（7）----
    bool (*entity_is_valid)(GsEntityId id);
    const char* (*entity_get_name)(GsEntityId id);
    void (*entity_set_name)(GsEntityId id, const char* name);
    bool (*entity_is_active)(GsEntityId id);
    void (*entity_set_active)(GsEntityId id, bool active);
    bool (*entity_find_by_name)(const char* name, GsEntityId* out);
    void (*entity_destroy)(GsEntityId id);

    // ---- transform（10）----
    void (*transform_get_local_pos)(GsEntityId id, float out[3]);
    void (*transform_set_local_pos)(GsEntityId id, const float in[3]);
    void (*transform_get_local_rot)(GsEntityId id, float out[4]);
    void (*transform_set_local_rot)(GsEntityId id, const float in[4]);
    void (*transform_get_local_scale)(GsEntityId id, float out[3]);
    void (*transform_set_local_scale)(GsEntityId id, const float in[3]);
    void (*transform_get_world_pos)(GsEntityId id, float out[3]);
    void (*transform_set_world_pos)(GsEntityId id, const float in[3]);
    bool (*transform_get_parent)(GsEntityId id, GsEntityId* out);
    void (*transform_set_parent)(GsEntityId id, GsEntityId newParent);

    // ---- time（2）----
    float (*time_delta)(void);
    double (*time_since_start)(void);

    // ---- input（4）----
    bool (*input_key_down)(int32_t key);
    bool (*input_key_pressed)(int32_t key);
    bool (*input_key_released)(int32_t key);
    bool (*input_mouse_button_pressed)(int32_t button);

    // ---- component（6，S5 组件访问协议）----
    // 句柄只对当前场景有效；字段读写走组件 ToJson/FromJson 契约（JSON 值文本）。
    // 返回的字符串为当次调用缓冲（当帧有效，下一次 component_* 调用覆盖）。
    bool (*component_get)(GsEntityId entity, const char* typeName, GsComponentId* out);
    bool (*component_is_valid)(GsComponentId id);
    const char* (*component_get_type)(GsComponentId id);
    GsEntityId (*component_get_entity)(GsComponentId id);
    const char* (*component_get_field)(GsComponentId id, const char* fieldName);
    bool (*component_set_field)(GsComponentId id, const char* fieldName, const char* jsonValue);
} GsScriptApi;

// 引擎导出符号：取全局函数表（进程内唯一、地址稳定）。
#ifdef __cplusplus
extern "C" {
#endif
GS_SCRIPT_API_EXPORT const GsScriptApi* GsScriptApiGetTable(void);
#ifdef __cplusplus
}
#endif
