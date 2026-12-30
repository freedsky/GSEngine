using System.Linq.Expressions;
using System.Reflection;
using System.Runtime.CompilerServices;
using System.Runtime.InteropServices;
using System.Runtime.Loader;
using System.Text;
using System.Text.Json;

namespace GsScripting;

// 可回收的脚本程序集装载上下文：GsScripting 与 BCL 走默认上下文（保证 Script 基类类型同一性），
// 只有脚本程序集本身装进 collectible ALC，卸载后重建即可热重载。
internal sealed class ScriptAssemblyLoadContext : AssemblyLoadContext
{
    public ScriptAssemblyLoadContext() : base("GsScripts", isCollectible: true)
    {
    }

    protected override Assembly? Load(AssemblyName assemblyName)
    {
        // GsScripting 必须绑定到默认上下文里已装载的那一份，保证 Script 基类类型同一性；
        // 其余依赖（BCL）返回 null 走默认解析。
        if (assemblyName.Name == "GsScripting")
        {
            return typeof(Script).Assembly;
        }
        return null;
    }
}

internal sealed class ScriptInstance
{
    public Script Script = null!;
    public ulong EntityId;
    public bool Faulted;
    public IntPtr Handle;
    public int ExecOrder;
    public int EntityOrder;
    public int ComponentOrder;
    public long Sequence;
    public bool Started;
    public bool RuntimeActive = true;
    public bool LastEnabled = true;
}

internal enum FieldKind
{
    Int,
    Float,
    Bool,
    String,
    Enum,
    IntArray,
    FloatArray,
    BoolArray,
    ScriptRef,
    Unsupported,
}

internal sealed class FieldCodec
{
    public string Name = string.Empty;
    public FieldKind Kind;
    public Type FieldType = typeof(object);
    public Func<Script, object?> Get = _ => null;
    public Action<Script, object?> Set = (_, _) => { };
}

// 托管运行时入口（[UnmanagedCallersOnly]，由 hostfxr 的 load_assembly_and_get_function_pointer 解析）。
public static class RuntimeBootstrap
{
    private static readonly List<ScriptInstance> s_Active = new();
    private static readonly Dictionary<string, Type> s_Types = new();
    private static readonly List<string> s_TypeNames = new();
    private static readonly List<IntPtr> s_TypeNamePtrs = new();
    private static readonly Dictionary<Type, List<FieldCodec>> s_Codecs = new();
    private static readonly Dictionary<Type, string> s_SchemaCache = new();
    private static readonly HashSet<string> s_MissingWarned = new();
    private static IntPtr s_LastSchema = IntPtr.Zero;
    private static ScriptAssemblyLoadContext? s_Alc;
    private static WeakReference? s_AlcRef;
    private static IntPtr s_LastExport = IntPtr.Zero;
    private static bool s_OrderDirty;
    private static bool s_EnabledDirty;
    private static long s_NextSequence;

    internal static void MarkEnabledDirty()
    {
        s_EnabledDirty = true;
    }

    [UnmanagedCallersOnly]
    public static int GsRuntime_Init(IntPtr apiTable, IntPtr reserved)
    {
        try
        {
            return NativeApi.Init(apiTable) ? 0 : -1;
        }
        catch
        {
            return -2;
        }
    }

    [UnmanagedCallersOnly]
    public static int GsRuntime_Shutdown()
    {
        try
        {
            UnloadAssemblyCore();
            CollectGarbage();
            return 0;
        }
        catch
        {
            return -1;
        }
    }

    [UnmanagedCallersOnly]
    public static int GsRuntime_LoadAssembly(IntPtr assemblyPathUtf8)
    {
        try
        {
            string? path = Marshal.PtrToStringUTF8(assemblyPathUtf8);
            if (string.IsNullOrEmpty(path))
            {
                return -1;
            }
            if (!File.Exists(path))
            {
                return -2;
            }

            UnloadAssemblyCore();
            CollectGarbage();

            var alc = new ScriptAssemblyLoadContext();
            Assembly assembly = alc.LoadFromAssemblyPath(Path.GetFullPath(path));
            Type?[] types;
            try
            {
                types = assembly.GetTypes();
            }
            catch (ReflectionTypeLoadException ex)
            {
                NativeApi.LogError("脚本: 反射类型装载异常: " +
                                   string.Join("; ", ex.LoaderExceptions.Where(e => e != null)
                                       .Select(e => e!.Message)));
                types = ex.Types;
            }

            int loadedTypeCount = 0;
            foreach (Type? type in types)
            {
                if (type == null)
                {
                    continue;
                }
                ++loadedTypeCount;
                if (type.IsAbstract || !typeof(Script).IsAssignableFrom(type))
                {
                    continue;
                }
                if (s_Types.ContainsKey(type.Name))
                {
                    NativeApi.LogWarn($"脚本: 程序集中存在重名脚本类 '{type.Name}'，后者被忽略");
                    continue;
                }
                s_Types[type.Name] = type;
                s_TypeNames.Add(type.Name);
                s_TypeNamePtrs.Add(Marshal.StringToCoTaskMemUTF8(type.Name));
            }

            s_Alc = alc;
            s_AlcRef = new WeakReference(alc);
            s_OrderDirty = true;
            if (s_TypeNames.Count == 0)
            {
                NativeApi.LogWarn($"脚本: 程序集 {Path.GetFileName(path)} 中未找到 Script 派生类（类型 {loadedTypeCount} 个）");
            }
            return s_TypeNames.Count;
        }
        catch (Exception ex)
        {
            NativeApi.LogError("脚本程序集装载失败: " + ex);
            return -3;
        }
    }

    [UnmanagedCallersOnly]
    public static int GsRuntime_UnloadAssembly()
    {
        try
        {
            UnloadAssemblyCore();
            CollectGarbage();
            return 0;
        }
        catch (Exception ex)
        {
            NativeApi.LogError("脚本程序集卸载失败: " + ex);
            return -1;
        }
    }

    [UnmanagedCallersOnly]
    public static int GsRuntime_GetTypeCount() => s_TypeNames.Count;

    [UnmanagedCallersOnly]
    public static IntPtr GsRuntime_GetTypeName(int index)
    {
        if (index < 0 || index >= s_TypeNamePtrs.Count)
        {
            return IntPtr.Zero;
        }
        return s_TypeNamePtrs[index];
    }

    [UnmanagedCallersOnly]
    public static int GsRuntime_GetExecutionOrder(IntPtr nameUtf8)
    {
        try
        {
            string? name = Marshal.PtrToStringUTF8(nameUtf8);
            if (string.IsNullOrEmpty(name) || !s_Types.TryGetValue(name, out Type? type))
            {
                return 0;
            }
            DefaultExecutionOrderAttribute? attr =
                type.GetCustomAttribute<DefaultExecutionOrderAttribute>(true);
            return attr?.Order ?? 0;
        }
        catch
        {
            return 0;
        }
    }

    // [SerializeField] 字段元数据（Inspector 脚本卡片）：JSON 数组，按字段名排序。
    [UnmanagedCallersOnly]
    public static IntPtr GsRuntime_GetFieldSchema(IntPtr nameUtf8)
    {
        try
        {
            string? name = Marshal.PtrToStringUTF8(nameUtf8);
            if (string.IsNullOrEmpty(name) || !s_Types.TryGetValue(name, out Type? type))
            {
                return IntPtr.Zero;
            }
            if (!s_SchemaCache.TryGetValue(type, out string? json))
            {
                json = BuildSchemaJson(type);
                s_SchemaCache[type] = json;
            }
            if (s_LastSchema != IntPtr.Zero)
            {
                Marshal.FreeCoTaskMem(s_LastSchema);
            }
            s_LastSchema = Marshal.StringToCoTaskMemUTF8(json);
            return s_LastSchema;
        }
        catch (Exception ex)
        {
            NativeApi.LogError("脚本字段元数据导出失败: " + ex);
            return IntPtr.Zero;
        }
    }

    private static string BuildSchemaJson(Type type)
    {
        using var stream = new MemoryStream();
        using (var writer = new Utf8JsonWriter(stream))
        {
            writer.WriteStartArray();
            foreach (FieldCodec codec in GetCodecs(type))
            {
                writer.WriteStartObject();
                writer.WriteString("name", codec.Name);
                writer.WriteString("type", codec.Kind switch
                {
                    FieldKind.Int => "int",
                    FieldKind.Float => "float",
                    FieldKind.Bool => "bool",
                    FieldKind.String => "string",
                    FieldKind.Enum => "enum",
                    FieldKind.IntArray => "int[]",
                    FieldKind.FloatArray => "float[]",
                    FieldKind.BoolArray => "bool[]",
                    FieldKind.ScriptRef => "script",
                    _ => "unsupported",
                });
                if (codec.Kind == FieldKind.Enum)
                {
                    writer.WriteStartArray("enumNames");
                    foreach (string enumName in Enum.GetNames(codec.FieldType))
                    {
                        writer.WriteStringValue(enumName);
                    }
                    writer.WriteEndArray();
                    writer.WriteStartArray("enumValues");
                    foreach (object value in Enum.GetValues(codec.FieldType))
                    {
                        writer.WriteNumberValue(Convert.ToInt32(value));
                    }
                    writer.WriteEndArray();
                }
                writer.WriteEndObject();
            }
            writer.WriteEndArray();
        }
        return Encoding.UTF8.GetString(stream.ToArray());
    }

    // Play 中 Inspector 修改脚本字段：把字段 JSON 实时回填到运行中实例。
    [UnmanagedCallersOnly]
    public static int GsRuntime_SetFields(IntPtr handlePtr, IntPtr jsonUtf8)
    {
        try
        {
            if (handlePtr == IntPtr.Zero)
            {
                return 0;
            }
            if (GCHandle.FromIntPtr(handlePtr).Target is not ScriptInstance instance || instance.Faulted)
            {
                return 0;
            }
            string? json = Marshal.PtrToStringUTF8(jsonUtf8);
            if (string.IsNullOrWhiteSpace(json))
            {
                return 0;
            }
            using JsonDocument document = JsonDocument.Parse(json);
            if (document.RootElement.ValueKind != JsonValueKind.Object)
            {
                return 0;
            }
            ApplyFields(instance, instance.Script.GetType(), json);
            return 1;
        }
        catch (Exception ex)
        {
            NativeApi.LogError("脚本字段运行时写入失败: " + ex);
            return 0;
        }
    }

    [UnmanagedCallersOnly]
    public static IntPtr GsRuntime_CreateInstance(IntPtr nameUtf8, IntPtr jsonUtf8, ulong entityId,
        int execOrder, int entityOrder, int componentOrder)
    {
        try
        {
            string? name = Marshal.PtrToStringUTF8(nameUtf8);
            if (string.IsNullOrEmpty(name) || !s_Types.TryGetValue(name, out Type? type))
            {
                return IntPtr.Zero;
            }
            if (Activator.CreateInstance(type) is not Script script)
            {
                return IntPtr.Zero;
            }
            script.EntityId = entityId;
            var instance = new ScriptInstance
            {
                Script = script,
                EntityId = entityId,
                ExecOrder = execOrder,
                EntityOrder = entityOrder,
                ComponentOrder = componentOrder,
                Sequence = s_NextSequence++,
                LastEnabled = script.Enabled,
            };
            string json = Marshal.PtrToStringUTF8(jsonUtf8) ?? string.Empty;
            ApplyFields(instance, type, json);
            GCHandle handle = GCHandle.Alloc(instance, GCHandleType.Normal);
            instance.Handle = GCHandle.ToIntPtr(handle);
            s_Active.Add(instance);
            s_OrderDirty = true;
            return instance.Handle;
        }
        catch (Exception ex)
        {
            NativeApi.LogError("脚本实例创建失败: " + ex);
            return IntPtr.Zero;
        }
    }

    [UnmanagedCallersOnly]
    public static int GsRuntime_InvokeLifecycle(IntPtr gcHandle, int phase, float deltaSeconds)
    {
        try
        {
            ScriptInstance? instance = Resolve(gcHandle);
            if (instance == null)
            {
                return -1;
            }
            if (instance.Faulted)
            {
                return 0;
            }
            InvokePhase(instance, phase, deltaSeconds);
            return 0;
        }
        catch
        {
            return -2;
        }
    }

    // 每帧主批唯一入口：按执行序循环活跃实例（Start 懒调 + Update；循环内零反射）。
    [UnmanagedCallersOnly]
    public static int GsRuntime_Tick(float deltaSeconds)
    {
        try
        {
            EnsureOrdered();
            for (int i = 0; i < s_Active.Count; ++i)
            {
                ScriptInstance instance = s_Active[i];
                if (instance.Faulted || !instance.Script.Enabled || !instance.RuntimeActive)
                {
                    continue;
                }
                if (!instance.Started)
                {
                    InvokePhase(instance, 2, 0f);
                    instance.Started = true;
                    if (instance.Faulted)
                    {
                        continue;
                    }
                }
                InvokePhase(instance, 3, deltaSeconds);
            }
            return 0;
        }
        catch
        {
            return -1;
        }
    }

    [UnmanagedCallersOnly]
    public static int GsRuntime_LateUpdate(float deltaSeconds)
    {
        try
        {
            EnsureOrdered();
            for (int i = 0; i < s_Active.Count; ++i)
            {
                ScriptInstance instance = s_Active[i];
                if (instance.Faulted || !instance.Script.Enabled || !instance.RuntimeActive ||
                    !instance.Started)
                {
                    continue;
                }
                InvokePhase(instance, 4, deltaSeconds);
            }
            return 0;
        }
        catch
        {
            return -1;
        }
    }

    // 安全点：结算脚本 Enabled 切换（OnDisable / OnEnable）。
    [UnmanagedCallersOnly]
    public static int GsRuntime_Settle()
    {
        try
        {
            if (!s_EnabledDirty)
            {
                return 0;
            }
            s_EnabledDirty = false;
            EnsureOrdered();
            for (int i = 0; i < s_Active.Count; ++i)
            {
                ScriptInstance instance = s_Active[i];
                bool enabled = instance.Script.Enabled;
                if (enabled == instance.LastEnabled)
                {
                    continue;
                }
                instance.LastEnabled = enabled;
                if (!instance.RuntimeActive || instance.Faulted)
                {
                    continue;
                }
                InvokePhase(instance, enabled ? 1 : 5, 0f);
            }
            return 0;
        }
        catch
        {
            return -1;
        }
    }

    [UnmanagedCallersOnly]
    public static int GsRuntime_SetInstanceActive(IntPtr gcHandle, int active)
    {
        try
        {
            ScriptInstance? instance = Resolve(gcHandle);
            if (instance == null)
            {
                return -1;
            }
            instance.RuntimeActive = active != 0;
            return 0;
        }
        catch
        {
            return -2;
        }
    }

    [UnmanagedCallersOnly]
    public static IntPtr GsRuntime_ExportJson(IntPtr gcHandle)
    {
        try
        {
            ScriptInstance? instance = Resolve(gcHandle);
            if (instance == null)
            {
                return IntPtr.Zero;
            }
            if (s_LastExport != IntPtr.Zero)
            {
                Marshal.FreeCoTaskMem(s_LastExport);
                s_LastExport = IntPtr.Zero;
            }
            s_LastExport = Marshal.StringToCoTaskMemUTF8(ExportFields(instance));
            return s_LastExport;
        }
        catch (Exception ex)
        {
            NativeApi.LogError("脚本字段导出失败: " + ex);
            return IntPtr.Zero;
        }
    }

    [UnmanagedCallersOnly]
    public static int GsRuntime_DestroyInstance(IntPtr gcHandle)
    {
        try
        {
            if (gcHandle == IntPtr.Zero)
            {
                return -1;
            }
            GCHandle handle = GCHandle.FromIntPtr(gcHandle);
            if (handle.IsAllocated)
            {
                if (handle.Target is ScriptInstance instance)
                {
                    s_Active.Remove(instance);
                }
                handle.Free();
            }
            return 0;
        }
        catch
        {
            return -1;
        }
    }

    [UnmanagedCallersOnly]
    public static int GsRuntime_GetInstanceCount() => s_Active.Count;

    [UnmanagedCallersOnly]
    public static int GsRuntime_IsAssemblyAlive()
    {
        CollectGarbage();
        return (s_AlcRef != null && s_AlcRef.IsAlive) ? 1 : 0;
    }

    private static ScriptInstance? Resolve(IntPtr gcHandle)
    {
        if (gcHandle == IntPtr.Zero)
        {
            return null;
        }
        GCHandle handle = GCHandle.FromIntPtr(gcHandle);
        return handle.IsAllocated ? handle.Target as ScriptInstance : null;
    }

    private static void EnsureOrdered()
    {
        if (!s_OrderDirty)
        {
            return;
        }
        s_OrderDirty = false;
        s_Active.Sort((left, right) =>
        {
            int compare = left.ExecOrder.CompareTo(right.ExecOrder);
            if (compare != 0)
            {
                return compare;
            }
            compare = left.EntityOrder.CompareTo(right.EntityOrder);
            if (compare != 0)
            {
                return compare;
            }
            compare = left.ComponentOrder.CompareTo(right.ComponentOrder);
            if (compare != 0)
            {
                return compare;
            }
            return left.Sequence.CompareTo(right.Sequence);
        });
    }

    private static void InvokePhase(ScriptInstance instance, int phase, float deltaSeconds)
    {
        try
        {
            switch (phase)
            {
                case 0:
                    instance.Script.Awake();
                    break;
                case 1:
                    instance.Script.OnEnable();
                    break;
                case 2:
                    instance.Script.Start();
                    break;
                case 3:
                    instance.Script.Update(deltaSeconds);
                    break;
                case 4:
                    instance.Script.LateUpdate(deltaSeconds);
                    break;
                case 5:
                    instance.Script.OnDisable();
                    break;
                case 6:
                    instance.Script.OnDestroy();
                    break;
                default:
                    break;
            }
        }
        catch (Exception ex)
        {
            instance.Faulted = true;
            NativeApi.LogError($"脚本异常 [{instance.Script.GetType().Name}] phase={phase}: {ex}");
        }
    }

    // ---- [SerializeField] 反射序列化（每类缓存访问器委托，实例级零反射）----

    private static List<FieldCodec> GetCodecs(Type type)
    {
        if (s_Codecs.TryGetValue(type, out List<FieldCodec>? cached))
        {
            return cached;
        }
        var codecs = new List<FieldCodec>();
        var skipped = new List<string>();
        FieldInfo[] fields = type.GetFields(BindingFlags.Instance | BindingFlags.Public |
                                            BindingFlags.NonPublic);
        foreach (FieldInfo field in fields)
        {
            if (field.GetCustomAttribute<SerializeFieldAttribute>() == null || field.IsInitOnly ||
                field.IsLiteral)
            {
                continue;
            }
            FieldKind kind = ClassifyField(field.FieldType);
            if (kind == FieldKind.Unsupported)
            {
                skipped.Add(field.Name + "(类型不支持)");
                continue;
            }
            var codec = new FieldCodec
            {
                Name = field.Name,
                Kind = kind,
                FieldType = field.FieldType,
            };
            if (kind == FieldKind.ScriptRef)
            {
                // 嵌套 Script 引用：v1 导出为 null，导入忽略，并警告一次。
                skipped.Add(field.Name + "(Script 引用)");
            }
            else
            {
                codec.Get = BuildGetter(type, field);
                codec.Set = BuildSetter(type, field);
            }
            codecs.Add(codec);
        }
        codecs.Sort((a, b) => string.CompareOrdinal(a.Name, b.Name));
        if (skipped.Count > 0 && s_MissingWarned.Add("skip:" + type.FullName))
        {
            NativeApi.LogWarn($"脚本 [{type.Name}] 字段无法序列化已跳过: {string.Join(", ", skipped)}");
        }
        s_Codecs[type] = codecs;
        return codecs;
    }

    private static FieldKind ClassifyField(Type fieldType)
    {
        if (fieldType == typeof(int))
        {
            return FieldKind.Int;
        }
        if (fieldType == typeof(float))
        {
            return FieldKind.Float;
        }
        if (fieldType == typeof(bool))
        {
            return FieldKind.Bool;
        }
        if (fieldType == typeof(string))
        {
            return FieldKind.String;
        }
        if (fieldType.IsEnum)
        {
            return FieldKind.Enum;
        }
        if (fieldType == typeof(int[]))
        {
            return FieldKind.IntArray;
        }
        if (fieldType == typeof(float[]))
        {
            return FieldKind.FloatArray;
        }
        if (fieldType == typeof(bool[]))
        {
            return FieldKind.BoolArray;
        }
        if (typeof(Script).IsAssignableFrom(fieldType))
        {
            return FieldKind.ScriptRef;
        }
        return FieldKind.Unsupported;
    }

    private static Func<Script, object?> BuildGetter(Type type, FieldInfo field)
    {
        ParameterExpression instance = Expression.Parameter(typeof(Script), "instance");
        MemberExpression fieldAccess =
            Expression.Field(Expression.Convert(instance, type), field);
        UnaryExpression boxed = Expression.Convert(fieldAccess, typeof(object));
        return Expression.Lambda<Func<Script, object?>>(boxed, instance).Compile();
    }

    private static Action<Script, object?> BuildSetter(Type type, FieldInfo field)
    {
        ParameterExpression instance = Expression.Parameter(typeof(Script), "instance");
        ParameterExpression value = Expression.Parameter(typeof(object), "value");
        MemberExpression fieldAccess =
            Expression.Field(Expression.Convert(instance, type), field);
        UnaryExpression unboxed = Expression.Convert(value, field.FieldType);
        BinaryExpression assign = Expression.Assign(fieldAccess, unboxed);
        return Expression.Lambda<Action<Script, object?>>(assign, instance, value).Compile();
    }

    private static void ApplyFields(ScriptInstance instance, Type type, string json)
    {
        if (string.IsNullOrWhiteSpace(json))
        {
            return;
        }
        JsonDocument document;
        try
        {
            document = JsonDocument.Parse(json);
        }
        catch (Exception ex)
        {
            NativeApi.LogWarn($"脚本 [{type.Name}] 字段 JSON 解析失败，使用默认值: {ex.Message}");
            return;
        }
        using (document)
        {
            JsonElement root = document.RootElement;
            if (root.ValueKind != JsonValueKind.Object)
            {
                return;
            }
            var missing = new List<string>();
            foreach (FieldCodec codec in GetCodecs(type))
            {
                if (codec.Kind == FieldKind.ScriptRef)
                {
                    continue;
                }
                if (!root.TryGetProperty(codec.Name, out JsonElement element))
                {
                    missing.Add(codec.Name);
                    continue;
                }
                if (!TryImportValue(codec, element, out object? value))
                {
                    missing.Add(codec.Name);
                    continue;
                }
                try
                {
                    codec.Set(instance.Script, value);
                }
                catch (Exception ex)
                {
                    NativeApi.LogWarn($"脚本 [{type.Name}] 字段 '{codec.Name}' 回填失败: {ex.Message}");
                }
            }
            if (missing.Count > 0 && s_MissingWarned.Add("missing:" + type.FullName))
            {
                NativeApi.LogWarn(
                    $"脚本 [{type.Name}] 字段缺失/类型不符，使用默认值: {string.Join(", ", missing)}");
            }
        }
    }

    private static bool TryImportValue(FieldCodec codec, JsonElement element, out object? value)
    {
        value = null;
        switch (codec.Kind)
        {
            case FieldKind.Int:
                if (element.ValueKind == JsonValueKind.Number && element.TryGetInt32(out int intValue))
                {
                    value = intValue;
                    return true;
                }
                return false;
            case FieldKind.Float:
                if (element.ValueKind == JsonValueKind.Number && element.TryGetSingle(out float floatValue))
                {
                    value = floatValue;
                    return true;
                }
                return false;
            case FieldKind.Bool:
                if (element.ValueKind == JsonValueKind.True || element.ValueKind == JsonValueKind.False)
                {
                    value = element.GetBoolean();
                    return true;
                }
                return false;
            case FieldKind.String:
                if (element.ValueKind == JsonValueKind.String)
                {
                    value = element.GetString() ?? string.Empty;
                    return true;
                }
                if (element.ValueKind == JsonValueKind.Null)
                {
                    value = string.Empty;
                    return true;
                }
                return false;
            case FieldKind.Enum:
                if (element.ValueKind == JsonValueKind.Number && element.TryGetInt32(out int enumValue))
                {
                    value = Enum.ToObject(codec.FieldType, enumValue);
                    return true;
                }
                return false;
            case FieldKind.IntArray:
            {
                if (element.ValueKind != JsonValueKind.Array)
                {
                    return false;
                }
                var list = new List<int>();
                foreach (JsonElement item in element.EnumerateArray())
                {
                    if (item.ValueKind != JsonValueKind.Number || !item.TryGetInt32(out int v))
                    {
                        return false;
                    }
                    list.Add(v);
                }
                value = list.ToArray();
                return true;
            }
            case FieldKind.FloatArray:
            {
                if (element.ValueKind != JsonValueKind.Array)
                {
                    return false;
                }
                var list = new List<float>();
                foreach (JsonElement item in element.EnumerateArray())
                {
                    if (item.ValueKind != JsonValueKind.Number || !item.TryGetSingle(out float v))
                    {
                        return false;
                    }
                    list.Add(v);
                }
                value = list.ToArray();
                return true;
            }
            case FieldKind.BoolArray:
            {
                if (element.ValueKind != JsonValueKind.Array)
                {
                    return false;
                }
                var list = new List<bool>();
                foreach (JsonElement item in element.EnumerateArray())
                {
                    if (item.ValueKind != JsonValueKind.True && item.ValueKind != JsonValueKind.False)
                    {
                        return false;
                    }
                    list.Add(item.GetBoolean());
                }
                value = list.ToArray();
                return true;
            }
            default:
                return false;
        }
    }

    private static string ExportFields(ScriptInstance instance)
    {
        Type type = instance.Script.GetType();
        List<FieldCodec> codecs = GetCodecs(type);
        using var stream = new MemoryStream();
        using (var writer = new Utf8JsonWriter(stream))
        {
            writer.WriteStartObject();
            foreach (FieldCodec codec in codecs)
            {
                object? value = codec.Get(instance.Script);
                writer.WritePropertyName(codec.Name);
                switch (codec.Kind)
                {
                    case FieldKind.Int:
                        writer.WriteNumberValue((int)(value ?? 0));
                        break;
                    case FieldKind.Float:
                        writer.WriteNumberValue((float)(value ?? 0f));
                        break;
                    case FieldKind.Bool:
                        writer.WriteBooleanValue((bool)(value ?? false));
                        break;
                    case FieldKind.String:
                        if (value is string text)
                        {
                            writer.WriteStringValue(text);
                        }
                        else
                        {
                            writer.WriteNullValue();
                        }
                        break;
                    case FieldKind.Enum:
                        writer.WriteNumberValue(value != null ? Convert.ToInt32(value) : 0);
                        break;
                    case FieldKind.IntArray:
                        WriteIntArray(writer, value as int[]);
                        break;
                    case FieldKind.FloatArray:
                        WriteFloatArray(writer, value as float[]);
                        break;
                    case FieldKind.BoolArray:
                        WriteBoolArray(writer, value as bool[]);
                        break;
                    default:
                        writer.WriteNullValue();
                        break;
                }
            }
            writer.WriteEndObject();
        }
        return Encoding.UTF8.GetString(stream.ToArray());
    }

    private static void WriteIntArray(Utf8JsonWriter writer, int[]? values)
    {
        if (values == null)
        {
            writer.WriteNullValue();
            return;
        }
        writer.WriteStartArray();
        foreach (int v in values)
        {
            writer.WriteNumberValue(v);
        }
        writer.WriteEndArray();
    }

    private static void WriteFloatArray(Utf8JsonWriter writer, float[]? values)
    {
        if (values == null)
        {
            writer.WriteNullValue();
            return;
        }
        writer.WriteStartArray();
        foreach (float v in values)
        {
            writer.WriteNumberValue(v);
        }
        writer.WriteEndArray();
    }

    private static void WriteBoolArray(Utf8JsonWriter writer, bool[]? values)
    {
        if (values == null)
        {
            writer.WriteNullValue();
            return;
        }
        writer.WriteStartArray();
        foreach (bool v in values)
        {
            writer.WriteBooleanValue(v);
        }
        writer.WriteEndArray();
    }

    private static void UnloadAssemblyCore()
    {
        for (int i = s_Active.Count - 1; i >= 0; --i)
        {
            ScriptInstance instance = s_Active[i];
            if (instance.Handle != IntPtr.Zero)
            {
                GCHandle handle = GCHandle.FromIntPtr(instance.Handle);
                if (handle.IsAllocated)
                {
                    handle.Free();
                }
                instance.Handle = IntPtr.Zero;
            }
        }
        s_Active.Clear();
        s_Types.Clear();
        s_TypeNames.Clear();
        s_Codecs.Clear();
        s_SchemaCache.Clear();
        s_MissingWarned.Clear();
        if (s_LastSchema != IntPtr.Zero)
        {
            Marshal.FreeCoTaskMem(s_LastSchema);
            s_LastSchema = IntPtr.Zero;
        }
        s_OrderDirty = false;
        s_EnabledDirty = false;
        foreach (IntPtr ptr in s_TypeNamePtrs)
        {
            Marshal.FreeCoTaskMem(ptr);
        }
        s_TypeNamePtrs.Clear();
        if (s_LastExport != IntPtr.Zero)
        {
            Marshal.FreeCoTaskMem(s_LastExport);
            s_LastExport = IntPtr.Zero;
        }
        ScriptAssemblyLoadContext? alc = s_Alc;
        s_Alc = null;
        alc?.Unload();
    }

    [MethodImpl(MethodImplOptions.NoInlining)]
    private static void CollectGarbage()
    {
        for (int i = 0; i < 3; ++i)
        {
            GC.Collect();
            GC.WaitForPendingFinalizers();
        }
    }
}
