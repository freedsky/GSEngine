using GsScripting;

namespace ScriptFixture;

// S3 执行序夹具：DefaultExecutionOrder(-100) < 0 < 100；同级按实体创建序/组件添加序。
[DefaultExecutionOrder(-100)]
public sealed class OrderEarly : Script
{
    public override void Update(float deltaTime) => Debug.Log("order:early");
}

[DefaultExecutionOrder(0)]
public sealed class OrderMidA : Script
{
    [SerializeField] private string label = "a";

    public override void Update(float deltaTime) => Debug.Log("order:" + label);
}

[DefaultExecutionOrder(0)]
public sealed class OrderMidB : Script
{
    [SerializeField] private string label = "b";

    public override void Update(float deltaTime) => Debug.Log("order:" + label);
}

[DefaultExecutionOrder(100)]
public sealed class OrderLate : Script
{
    public override void Update(float deltaTime) => Debug.Log("order:late");
}
