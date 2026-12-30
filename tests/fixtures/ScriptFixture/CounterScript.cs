using GsScripting;

namespace ScriptFixture;

// S3 回滚链夹具：每帧自增 [SerializeField] ticks，用于验证 FlushSnapshots 与停播回滚。
public sealed class CounterScript : Script
{
    [SerializeField] private int ticks = 0;

    public int Ticks => ticks;

    public override void Update(float deltaTime)
    {
        ++ticks;
    }
}
