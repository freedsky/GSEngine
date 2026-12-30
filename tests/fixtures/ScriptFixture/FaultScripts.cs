using GsScripting;

namespace ScriptFixture;

// S3 异常隔离夹具：Update 抛异常只死自己（后续帧不再调），其他脚本照常执行。
public sealed class ThrowScript : Script
{
    public override void Update(float deltaTime)
    {
        Debug.Log("ThrowScript:Update");
        throw new InvalidOperationException("boom");
    }
}

public sealed class GoodScript : Script
{
    public override void Update(float deltaTime) => Debug.Log("GoodScript:Update");
}
