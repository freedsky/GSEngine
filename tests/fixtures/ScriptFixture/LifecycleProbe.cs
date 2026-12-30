using GsScripting;

namespace ScriptFixture;

// S3 生命周期探针：每个相位写一条引擎日志，自测按日志顺序断言。
public sealed class LifecycleProbe : Script
{
    public override void Awake() => Debug.Log("LifecycleProbe:Awake");

    public override void OnEnable() => Debug.Log("LifecycleProbe:OnEnable");

    public override void Start() => Debug.Log("LifecycleProbe:Start");

    public override void Update(float deltaTime) => Debug.Log("LifecycleProbe:Update");

    public override void LateUpdate(float deltaTime) => Debug.Log("LifecycleProbe:LateUpdate");

    public override void OnDisable() => Debug.Log("LifecycleProbe:OnDisable");

    public override void OnDestroy() => Debug.Log("LifecycleProbe:OnDestroy");
}
