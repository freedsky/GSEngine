namespace GsScripting;

// 脚本类执行序：数值越小越先执行；未标注按 0 处理。
// 同级再按 实体创建序 → 组件添加序 → 实例创建序 稳定排序。
[AttributeUsage(AttributeTargets.Class, Inherited = true)]
public sealed class DefaultExecutionOrderAttribute : Attribute
{
    public DefaultExecutionOrderAttribute(int order)
    {
        Order = order;
    }

    public int Order { get; }
}

// 参与反射序列化的字段标记（public/private/protected 均可）。
// v1 支持：int / float / bool / string / enum / int[] / float[] / bool[]；
// Script 引用字段序列化为 null 并警告一次；其余类型跳过并警告一次。
[AttributeUsage(AttributeTargets.Field)]
public sealed class SerializeFieldAttribute : Attribute
{
}
