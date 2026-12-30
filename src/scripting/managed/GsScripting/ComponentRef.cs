using System.Globalization;
using System.Text;
using System.Text.Json;

namespace GsScripting;

// S5 组件访问协议：组件句柄包装（只持有 GsComponentId，不持有原生指针）。
// 字段读写走组件 ToJson/FromJson 契约（JSON 值文本）；实体销毁/组件移除后 IsValid=false。
public class ComponentRef
{
    public ComponentRef()
    {
    }

    internal void Initialize(ulong handle)
    {
        Handle = handle;
    }

    public ulong Handle { get; private set; }

    public bool IsValid => Handle != 0 && NativeApi.ComponentIsValid(Handle);

    public string? TypeName => IsValid ? NativeApi.ComponentGetType(Handle) : null;

    public EntityRef Entity => new EntityRef(NativeApi.ComponentGetEntity(Handle));

    // 返回字段值 JSON 文本；无效句柄/字段不存在返回 null。
    public string? GetField(string fieldName)
    {
        return IsValid ? NativeApi.ComponentGetField(Handle, fieldName) : null;
    }

    // 写入字段（JSON 值文本，如 "7" / "[1,0,0,1]" / "\"abc\""）；失败返回 false。
    public bool SetField(string fieldName, string jsonValue)
    {
        return IsValid && NativeApi.ComponentSetField(Handle, fieldName, jsonValue);
    }

    public int GetInt(string fieldName, int fallback = 0)
    {
        string? text = GetField(fieldName);
        if (text == null)
        {
            return fallback;
        }
        try
        {
            using JsonDocument doc = JsonDocument.Parse(text);
            return doc.RootElement.ValueKind == JsonValueKind.Number &&
                   doc.RootElement.TryGetInt32(out int value)
                ? value
                : fallback;
        }
        catch (JsonException)
        {
            return fallback;
        }
    }

    public bool SetInt(string fieldName, int value) =>
        SetField(fieldName, value.ToString(CultureInfo.InvariantCulture));

    public float GetFloat(string fieldName, float fallback = 0f)
    {
        string? text = GetField(fieldName);
        if (text == null)
        {
            return fallback;
        }
        try
        {
            using JsonDocument doc = JsonDocument.Parse(text);
            return doc.RootElement.ValueKind == JsonValueKind.Number &&
                   doc.RootElement.TryGetSingle(out float value)
                ? value
                : fallback;
        }
        catch (JsonException)
        {
            return fallback;
        }
    }

    public bool SetFloat(string fieldName, float value) =>
        SetField(fieldName, value.ToString("R", CultureInfo.InvariantCulture));

    public bool GetBool(string fieldName, bool fallback = false)
    {
        string? text = GetField(fieldName);
        if (text == null)
        {
            return fallback;
        }
        try
        {
            using JsonDocument doc = JsonDocument.Parse(text);
            return doc.RootElement.ValueKind switch
            {
                JsonValueKind.True => true,
                JsonValueKind.False => false,
                _ => fallback,
            };
        }
        catch (JsonException)
        {
            return fallback;
        }
    }

    public bool SetBool(string fieldName, bool value) => SetField(fieldName, value ? "true" : "false");

    public string? GetString(string fieldName, string? fallback = null)
    {
        string? text = GetField(fieldName);
        if (text == null)
        {
            return fallback;
        }
        try
        {
            using JsonDocument doc = JsonDocument.Parse(text);
            return doc.RootElement.ValueKind == JsonValueKind.String
                ? doc.RootElement.GetString()
                : fallback;
        }
        catch (JsonException)
        {
            return fallback;
        }
    }

    public bool SetString(string fieldName, string value) =>
        SetField(fieldName, JsonSerializer.Serialize(value ?? string.Empty));

    public float[]? GetFloatArray(string fieldName, int expectedLength)
    {
        string? text = GetField(fieldName);
        if (text == null)
        {
            return null;
        }
        try
        {
            using JsonDocument doc = JsonDocument.Parse(text);
            if (doc.RootElement.ValueKind != JsonValueKind.Array ||
                doc.RootElement.GetArrayLength() != expectedLength)
            {
                return null;
            }
            var result = new float[expectedLength];
            int index = 0;
            foreach (JsonElement element in doc.RootElement.EnumerateArray())
            {
                if (element.ValueKind != JsonValueKind.Number)
                {
                    return null;
                }
                result[index++] = element.GetSingle();
            }
            return result;
        }
        catch (JsonException)
        {
            return null;
        }
    }

    public bool SetFloatArray(string fieldName, params float[] values)
    {
        var builder = new StringBuilder();
        builder.Append('[');
        for (int i = 0; i < values.Length; ++i)
        {
            if (i > 0)
            {
                builder.Append(',');
            }
            builder.Append(values[i].ToString("R", CultureInfo.InvariantCulture));
        }
        builder.Append(']');
        return SetField(fieldName, builder.ToString());
    }

    public (float X, float Y) GetVec2(string fieldName, (float X, float Y) fallback = default)
    {
        float[]? values = GetFloatArray(fieldName, 2);
        return values == null ? fallback : (values[0], values[1]);
    }

    public bool SetVec2(string fieldName, float x, float y) => SetFloatArray(fieldName, x, y);

    public (float X, float Y, float Z, float W) GetVec4(
        string fieldName, (float X, float Y, float Z, float W) fallback = default)
    {
        float[]? values = GetFloatArray(fieldName, 4);
        return values == null ? fallback : (values[0], values[1], values[2], values[3]);
    }

    public bool SetVec4(string fieldName, float x, float y, float z, float w) =>
        SetFloatArray(fieldName, x, y, z, w);

    public (float R, float G, float B, float A) GetColor4(string fieldName = "color")
    {
        return GetVec4(fieldName, (1f, 1f, 1f, 1f));
    }

    public bool SetColor4(float r, float g, float b, float a, string fieldName = "color") =>
        SetFloatArray(fieldName, r, g, b, a);
}

// SpriteRenderer 强类型包装：颜色/尺寸/UV/层/贴图路径。
public sealed class SpriteRendererRef : ComponentRef
{
    public int Layer
    {
        get => GetInt("layer");
        set => SetInt("layer", value);
    }

    public string TexturePath
    {
        get => GetString("texture") ?? string.Empty;
        set => SetString("texture", value);
    }

    public (float R, float G, float B, float A) GetColor() => GetColor4("color");

    public bool SetColor(float r, float g, float b, float a) => SetColor4(r, g, b, a, "color");

    public (float X, float Y) GetSize() => GetVec2("size");

    public bool SetSize(float x, float y) => SetVec2("size", x, y);

    public (float X, float Y, float W, float H) GetUv() => GetVec4("uv");

    public bool SetUv(float x, float y, float w, float h) => SetVec4("uv", x, y, w, h);
}

// Rigidbody2D 强类型包装（bodyType: "static"/"dynamic"/"kinematic"）。
public sealed class Rigidbody2DRef : ComponentRef
{
    public string BodyType
    {
        get => GetString("bodyType") ?? "dynamic";
        set => SetString("bodyType", value);
    }

    public float GravityScale
    {
        get => GetFloat("gravityScale", 1f);
        set => SetFloat("gravityScale", value);
    }

    public float LinearDamping
    {
        get => GetFloat("linearDamping");
        set => SetFloat("linearDamping", value);
    }

    public float AngularDamping
    {
        get => GetFloat("angularDamping");
        set => SetFloat("angularDamping", value);
    }

    public bool FixedRotation
    {
        get => GetBool("fixedRotation");
        set => SetBool("fixedRotation", value);
    }

    public bool LockLinearX
    {
        get => GetBool("lockLinearX");
        set => SetBool("lockLinearX", value);
    }

    public bool LockLinearY
    {
        get => GetBool("lockLinearY");
        set => SetBool("lockLinearY", value);
    }

    public bool Bullet
    {
        get => GetBool("bullet");
        set => SetBool("bullet", value);
    }

    public float Mass
    {
        get => GetFloat("mass");
        set => SetFloat("mass", value);
    }
}

// UI 可视组件强类型包装（UIImage/UIText/UIButton 等，通用 color 字段）。
public sealed class UIGraphicRef : ComponentRef
{
    public (float R, float G, float B, float A) GetColor() => GetColor4("color");

    public bool SetColor(float r, float g, float b, float a) => SetColor4(r, g, b, a, "color");
}
