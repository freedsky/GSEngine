using GsScripting;

namespace ScriptFixture;

// S3 安全点销毁夹具：第 1 帧销毁 Victim（入队），第 2 帧验证失效句柄抛 EntityNotFoundException。
public sealed class DestroyProbe : Script
{
    private int frame;

    public override void Update(float deltaTime)
    {
        ++frame;
        if (frame == 1)
        {
            EntityRef victim = EntityRef.Find("Victim");
            Debug.Log($"DestroyProbe:victimValid={victim.IsValid}");
            victim.Destroy();
            Debug.Log("DestroyProbe:queued");
        }
        else if (frame == 2)
        {
            EntityRef victim = EntityRef.Find("Victim");
            Debug.Log($"DestroyProbe:afterValid={victim.IsValid}");
            try
            {
                _ = victim.Name;
                Debug.Log("DestroyProbe:afterThrow=no");
            }
            catch (EntityNotFoundException)
            {
                Debug.Log("DestroyProbe:afterThrow=yes");
            }
        }
    }
}
