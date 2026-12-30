using GsScripting;

namespace ScriptFixture;

// S3 托管包装类夹具：EntityRef / Transform / Time / Input / EntityNotFoundException。
public sealed class ApiProbe : Script
{
    [SerializeField] private string targetName = "Target";

    public override void Awake()
    {
        EntityRef target = EntityRef.Find(targetName);
        Debug.Log($"ApiProbe:found={target.IsValid}");
        if (target.IsValid)
        {
            Debug.Log($"ApiProbe:name={target.Name}");
            target.Name = "RenamedTarget";
            target.Transform.LocalPosition = new Vector3(1f, 2f, 3f);
            Vector3 world = target.Transform.WorldPosition;
            Debug.Log($"ApiProbe:world={world.X},{world.Y},{world.Z}");
            Debug.Log($"ApiProbe:findRenamed={EntityRef.Find("RenamedTarget").IsValid}");
        }
        Debug.Log($"ApiProbe:delta={Time.DeltaTime > 0f}:elapsed={Time.SinceStart >= 0.0}");
        Debug.Log($"ApiProbe:key={Input.GetKey(KeyCode.A)}:{Input.GetKeyDown(KeyCode.A)}:{Input.GetKeyUp(KeyCode.A)}");
        Debug.Log($"ApiProbe:mouse={Input.GetMouseButtonDown(0)}");
        EntityRef missing = EntityRef.Find("NoSuchEntity");
        Debug.Log($"ApiProbe:missingValid={missing.IsValid}");
        try
        {
            _ = missing.Name;
            Debug.Log("ApiProbe:throw=no");
        }
        catch (EntityNotFoundException)
        {
            Debug.Log("ApiProbe:throw=yes");
        }
    }
}
