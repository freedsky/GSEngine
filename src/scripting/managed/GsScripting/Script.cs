namespace GsScripting;

// 脚本基类：与 Unity MonoBehaviour 工作流对齐（生命周期相位由宿主统一驱动）。
// 说明：计划书写"构造设 internal 防止 new"，但 C# 派生类必须能访问基类构造，
// 跨程序集继承下 internal 不可行；这里用 protected（抽象类本身不可 new，具体脚本类由工厂创建）。
public abstract class Script
{
    internal bool EnabledValue = true;

    protected Script()
    {
    }

    // 所属实体句柄（GsEntityId 的 64 位编码：高 32 位 index，低 32 位 generation）。
    public ulong EntityId { get; internal set; }

    // 脚本启用状态（false 时跳过 Update/LateUpdate；OnDisable/OnEnable 在安全点结算）。
    public bool Enabled
    {
        get => EnabledValue;
        set
        {
            if (EnabledValue == value)
            {
                return;
            }
            EnabledValue = value;
            RuntimeBootstrap.MarkEnabledDirty();
        }
    }

    // 便捷访问：所属实体与 Transform（等价于 new EntityRef(EntityId) / new Transform(EntityId)）。
    public EntityRef Entity => new EntityRef(EntityId);

    public Transform Transform => new Transform(EntityId);

    public virtual void Awake()
    {
    }

    public virtual void OnEnable()
    {
    }

    public virtual void Start()
    {
    }

    public virtual void Update(float deltaTime)
    {
    }

    public virtual void LateUpdate(float deltaTime)
    {
    }

    public virtual void OnDisable()
    {
    }

    public virtual void OnDestroy()
    {
    }
}
