# 脚本系统 API 清单（跨界函数表台账）

> 状态：空账开立（2026-12-30，随《脚本系统方案计划书》v1）；**S1 已建结构体骨架**（`apiVersion=1`、`structSize=216`）；**S2 已落地 log 域 3 个函数**（`log_info` / `log_warn` / `log_error` 转发引擎 `GS_LOG_*`）；**S3 已落地 v1 全部 26 个函数**（entity 7 / transform 10 / time 2 / input 4）；**S4 已出包脚本 SDK 并冻结版本联动规则**（`sdk.json`/`registry.json` 记录 `scriptApiVersion` / `scriptSdkVersion`；SDK 版本目录含 `managed/GsScripting.dll`、`managed/ref/GsScripting.dll`、`managed/gsscript.runtimeconfig.json`、`managed/gs_script_api.h` 及 `include/gs/scripting/*`）；**S5 启用 v2 候选池「组件访问协议」**：新增 component 域 6 函数，表内共 32 指针（`structSize=264`），`apiVersion` 仍为 1（尾部追加不破坏既有调用），`GS_SCRIPT_SDK_VERSION "1.1.0"`（函数表变更=SDK minor bump，破坏兼容才 bump major）。
> **真身**：`src/scripting/gs_script_api.h` 中的函数表结构体（S1 建立）。本文件是其台账镜像：每落一个跨界函数必须在此登记一行，改表不登记视为违规。

## 使用规则

1. **只增不改**：禁止修改既有函数的签名、语义与序号（ordinal）；废弃函数保留在表内标记 `deprecated`，序号永不复用。
2. **版本与尺寸**：结构体首两字段固定为 `u32 apiVersion` 与 `u32 structSize`，宿主装载时校验，不匹配拒绝加载并明确报错。
3. **类型纪律**：只允许 POD 值类型与 `GsEntityId`（= 引擎 `Handle` 的 64 位编码，index+generation）；字符串一律 UTF-8 `const char*`；出参用指针。禁止 C++ 对象指针跨界。
4. **命名**：`gs_<域>_<动作>`；同域函数在表内相邻，便于按域扩展。
5. 每次扩展 API 只需：改头文件 + 引擎侧实现 + 本清单加行 + 托管侧包装类补方法，四处之外无散落登记点。

## 函数表在册清单（v1 最小集 26 + S5 component 6 = 32 函数）

### log（3）— 脚本内日志直通引擎日志系统

| 函数 | 签名 | 用途 | 阶段 | 状态 |
|---|---|---|---|---|
| gs_log_info | `void (const char* msg)` | 普通日志 | S2 | 在册 |
| gs_log_warn | `void (const char* msg)` | 警告 | S2 | 在册 |
| gs_log_error | `void (const char* msg)` | 错误 | S2 | 在册 |

### entity（7）— 实体身份与状态（GsEntityId = u64）

| 函数 | 签名 | 用途 | 阶段 | 状态 |
|---|---|---|---|---|
| gs_entity_is_valid | `bool (GsEntityId id)` | 句柄世代校验 | S3 | 在册 |
| gs_entity_get_name | `const char* (GsEntityId id)` | 取名（引擎拥有指针，当帧有效） | S3 | 在册 |
| gs_entity_set_name | `void (GsEntityId id, const char* name)` | 改名 | S3 | 在册 |
| gs_entity_is_active | `bool (GsEntityId id)` | 查 active | S3 | 在册 |
| gs_entity_set_active | `void (GsEntityId id, bool active)` | 设 active | S3 | 在册 |
| gs_entity_find_by_name | `bool (const char* name, GsEntityId* out)` | 场景内按名查找 | S3 | 在册 |
| gs_entity_destroy | `void (GsEntityId id)` | 销毁（入安全点队列，非立即） | S3 | 在册 |

### transform（10）— 位置/旋转/缩放与层级

| 函数 | 签名 | 用途 | 阶段 | 状态 |
|---|---|---|---|---|
| gs_transform_get_local_pos | `void (GsEntityId id, float out[3])` | 读本地位置 | S3 | 在册 |
| gs_transform_set_local_pos | `void (GsEntityId id, const float in[3])` | 写本地位置 | S3 | 在册 |
| gs_transform_get_local_rot | `void (GsEntityId id, float out[4])` | 读本地旋转（四元数 xyzw） | S3 | 在册 |
| gs_transform_set_local_rot | `void (GsEntityId id, const float in[4])` | 写本地旋转 | S3 | 在册 |
| gs_transform_get_local_scale | `void (GsEntityId id, float out[3])` | 读本地缩放 | S3 | 在册 |
| gs_transform_set_local_scale | `void (GsEntityId id, const float in[3])` | 写本地缩放 | S3 | 在册 |
| gs_transform_get_world_pos | `void (GsEntityId id, float out[3])` | 读世界位置 | S3 | 在册 |
| gs_transform_set_world_pos | `void (GsEntityId id, const float in[3])` | 写世界位置 | S3 | 在册 |
| gs_transform_get_parent | `bool (GsEntityId id, GsEntityId* out)` | 读父节点 | S3 | 在册 |
| gs_transform_set_parent | `void (GsEntityId id, GsEntityId newParent)` | 设父节点（无效句柄=挂根） | S3 | 在册 |

### time（2）

| 函数 | 签名 | 用途 | 阶段 | 状态 |
|---|---|---|---|---|
| gs_time_delta | `float (void)` | 本帧时长 | S3 | 在册 |
| gs_time_since_start | `double (void)` | 运行以来秒数 | S3 | 在册 |

### input（4）— 键鼠即时状态（键码表与引擎现有输入模块对齐后冻结）

| 函数 | 签名 | 用途 | 阶段 | 状态 |
|---|---|---|---|---|
| gs_input_key_down | `bool (int32_t key)` | 按住中 | S3 | 在册 |
| gs_input_key_pressed | `bool (int32_t key)` | 本帧按下 | S3 | 在册 |
| gs_input_key_released | `bool (int32_t key)` | 本帧抬起 | S3 | 在册 |
| gs_input_mouse_button_pressed | `bool (int32_t button)` | 鼠标键本帧按下 | S3 | 在册 |

### component（6，S5 组件访问协议）

| 函数 | 签名 | 用途 | 阶段 | 状态 |
|---|---|---|---|---|
| gs_component_get | `bool (GsEntityId entity, const char* typeName, GsComponentId* out)` | 按类型取组件句柄（同一实体+类型返回稳定句柄；不存在返回 false） | S5 | 在册 |
| gs_component_is_valid | `bool (GsComponentId id)` | 句柄有效性（实体销毁/组件移除后自动失效） | S5 | 在册 |
| gs_component_get_type | `const char* (GsComponentId id)` | 组件类型名（当次缓冲，无效返回 nullptr） | S5 | 在册 |
| gs_component_get_entity | `GsEntityId (GsComponentId id)` | 组件所属实体（无效返回 0） | S5 | 在册 |
| gs_component_get_field | `const char* (GsComponentId id, const char* fieldName)` | 读字段值 JSON 文本（`"type"` 返回类型名；缺字段/无效返回 nullptr） | S5 | 在册 |
| gs_component_set_field | `bool (GsComponentId id, const char* fieldName, const char* jsonValue)` | 写字段（JSON 值文本；未知字段/非法 JSON/FromJson 拒绝返回 false） | S5 | 在册 |

**组件访问协议语义（S5）**：

- **句柄**：`GsComponentId` 只对当前场景有效，内部只存 `(EntityId, TypeName)`，每次调用按场景现查组件，不持有裸指针；实体销毁/组件移除后 `is_valid=false`，读操作返回空/0、写操作返回 false；场景切换/停播/热重载清空句柄表。
- **字段读写**：走组件既有 `ToJson`/`FromJson` 全量参数对象契约，任何实现序列化的组件自动可读写，无需逐字段注册；`get_field` 返回字段值 JSON 文本（数组/对象为 JSON 文本，字符串带引号），`set_field` 只接受组件当前已序列化的字段（拼错字段名拒绝），`"type"` 不可写。
- **生命周期**：返回的 `const char*` 指向当次调用缓冲（当帧有效，下一次 `component_*` 调用覆盖；托管侧立即复制）。
- **托管包装**：`EntityRef.GetComponent(string)` / `TryGetComponent` / `HasComponent` / `GetComponent<T>(string)`；`ComponentRef` 通用字段读写（`GetInt/SetInt/GetFloat/SetFloat/GetBool/SetBool/GetString/SetString/GetVec2/SetVec2/GetVec4/SetVec4/GetColor4/SetColor4` + `GetField/SetField`）；强类型 `SpriteRendererRef`（颜色/尺寸/UV/层/贴图路径）、`Rigidbody2DRef`（bodyType/gravityScale/阻尼/fixedRotation/lockLinear/bullet/mass）、`UIGraphicRef`（color）。
- **已知限制**：`SpriteRenderer.texture` 只改路径不即时重绑资源指针；`Rigidbody2D` 参数修改对已创建物理体的同步以物理系统每帧读取为准（需重载/重进场景时完全生效）；`ScriptComponent` 走通用协议可读写 `fields`，但改 `script` 类名不会即时换实例。

### S3 落地语义注记

- **句柄校验**：所有 entity/transform 函数先校验 `GsEntityId`（场景查找 + 世代匹配）；失效/空句柄：`entity_is_valid` 返回 false、`entity_get_name` 返回 `nullptr`、读变换输出清零、`get_parent` 返回 false、写操作静默忽略、`entity_destroy` 不入队。
- **安全点**：`entity_set_active` / `entity_destroy` 仅入 `ScriptSystem` 挂起队列，当帧末 `FlushPending` 统一结算（销毁在 `Scene::Update` 第 3 步兑现）；脚本 `Enabled` 切换由宿主 `Settle()` 在安全点处理。
- **键码**：`input` 4 函数接受 `int32_t`，范围校验对齐 `gs::Key` 0..69 与鼠标键 0..2，越界返回 false；托管 `KeyCode` 枚举冻结同值。
- **异常**：脚本相位抛异常由托管侧捕获并输出完整托管堆栈到引擎 ERROR 日志（含脚本类名与 `phase=<n>`），该实例冻结不再被 Tick，其余脚本与引擎继续运行。
- **字段序列化**：`[SerializeField]` 支持 int/float/bool/string/enum(整数)/int[]/float[]/bool[]；Script 引用字段导出 `null` 并跳过警告一次；缺键用默认值且类型级 WARN 汇总一次。

### S4 内部宿主桥（不属于函数表：v1 26 + S5 6 = 32 函数）

- `GsRuntime_GetFieldSchema`（`[UnmanagedCallersOnly]`，宿主内部导出）：返回脚本类 `[SerializeField]` 字段元数据 JSON（`name` / `type` / 枚举 `enumNames`+`enumValues`），供 Inspector 脚本卡片按类型选 drawer（数值滑条 / bool 勾选 / 字符串 / 枚举下拉 / 数组只读）。该导出不改变 `gs_script_api.h` 函数表（32 函数）与 `apiVersion`；托管包装类仍是游戏脚本唯一依赖面。
- `ScriptFieldInfo` 经 `IScriptHost::GetFieldSchema` 跨边界（`IScriptHost.h`），宿主缺省/未知类返回空。
- `GsRuntime_SetFields`（`[UnmanagedCallersOnly]`，宿主内部导出）：Play 中 Inspector 修改脚本字段时把字段 JSON 实时回填到运行实例（`IScriptHost::SetFields`）；无效句柄/非法 JSON/非对象返回 false。不改变函数表（32 函数）与 `apiVersion`。

## v2 候选池（在册不入表，按需启用，启用时移入上表）

| 域 | 候选 | 备注 |
|---|---|---|
| component | 组件获取与字段读写协议 | **已启用（S5）：已移入上表 component 域 6 函数**；通用字段协议覆盖 SpriteRenderer / Rigidbody2D / UIImage 等所有实现 ToJson/FromJson 的组件 |
| scene | 场景加载/切换、异步加载进度 | 测试流程刚需时可提前 |
| camera | 主相机查询、屏幕→世界射线 | 需先冻结引擎相机语义 |
| renderer | MeshRenderer 开关、材质参数、Sprite 换图 | 组件属性访问协议已落地（S5），可直接基于 component 域读写字段；专属函数待点名启用 |
| physics | 射线检测、碰撞开关、刚体速度 | 组件字段读写已可覆盖刚体静态参数（S5）；射线/速度等专属函数与物理计划书联动 |
| audio | 播放 2D 音效、音量 | — |
| prefab | 按模板实例化实体 | Unity Instantiate 等价物 |
| ui | UGUI 族组件访问 | 组件字段读写已可覆盖 UGraphic.color 等（S5）；UGUI 专属操作待 UI P3 收敛结果 |
| resource | 资源引用字段（脚本持有资产引用） | 需资源 GUID 体系 |
