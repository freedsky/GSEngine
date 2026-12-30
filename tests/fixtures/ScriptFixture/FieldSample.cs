using GsScripting;

#pragma warning disable CS0414 // 夹具字段由反射序列化读取，C# 编译器看不到使用点
namespace ScriptFixture;

public enum SampleMode
{
    Low = 0,
    Mid = 1,
    High = 2,
}

// S3 [SerializeField] 反射序列化夹具：基础类型 + 枚举 + 定长数值数组 + Script 引用（null+WARN）。
public sealed class FieldSample : Script
{
    [SerializeField] private int count = 1;
    [SerializeField] private float speed = 2.5f;
    [SerializeField] private bool flag = true;
    [SerializeField] private string title = "hello";
    [SerializeField] private SampleMode mode = SampleMode.Mid;
    [SerializeField] private int[] nums = { 1, 2, 3 };
    [SerializeField] private float[] weights = { 0.5f, 1.5f };
    [SerializeField] private bool[] flags = { true, false };
    [SerializeField] private HelloScript? nested = null;
    public int notSerialized = 777;
}
#pragma warning restore CS0414
