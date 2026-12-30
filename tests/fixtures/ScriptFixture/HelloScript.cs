using GsScripting;

namespace ScriptFixture;

// S2 最小闭环夹具：每次 Update 通过函数表 gs_log_info 写一条引擎日志。
public sealed class HelloScript : Script
{
    public override void Update(float deltaTime)
    {
        Debug.Log("tick");
    }
}
