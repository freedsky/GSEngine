namespace GsScripting;

// 失效/已销毁实体句柄访问时抛出（托管侧可捕获，不会崩溃）。
public sealed class EntityNotFoundException : Exception
{
    public EntityNotFoundException(ulong entityId)
        : base($"实体句柄无效或已销毁（id=0x{entityId:X16}）")
    {
        EntityId = entityId;
    }

    public ulong EntityId { get; }
}

// 实体引用包装：只持有 GsEntityId（u64），不持有任何原生指针。
public readonly struct EntityRef : IEquatable<EntityRef>
{
    public EntityRef(ulong id)
    {
        Id = id;
    }

    public ulong Id { get; }

    public bool IsValid => Id != 0 && NativeApi.EntityIsValid(Id);

    public string Name
    {
        get
        {
            EnsureValid();
            return NativeApi.EntityGetName(Id) ?? string.Empty;
        }
        set
        {
            EnsureValid();
            NativeApi.EntitySetName(Id, value ?? string.Empty);
        }
    }

    // 读立即生效；写走安全点队列（结算时更新 active 并补发 OnDisable/OnEnable）。
    public bool Active
    {
        get
        {
            EnsureValid();
            return NativeApi.EntityIsActive(Id);
        }
        set
        {
            EnsureValid();
            NativeApi.EntitySetActive(Id, value);
        }
    }

    public Transform Transform
    {
        get
        {
            EnsureValid();
            return new Transform(Id);
        }
    }

    // 销毁请求走安全点队列（本帧末结算）。
    public void Destroy()
    {
        if (IsValid)
        {
            NativeApi.EntityDestroy(Id);
        }
    }

    // ---- S5 组件访问协议 ----
    public bool TryGetComponent(string typeName, out ComponentRef component)
    {
        component = new ComponentRef();
        if (!IsValid || !NativeApi.ComponentGet(Id, typeName, out ulong handle))
        {
            return false;
        }
        component.Initialize(handle);
        return true;
    }

    public ComponentRef? GetComponent(string typeName)
    {
        return TryGetComponent(typeName, out ComponentRef component) ? component : null;
    }

    public bool HasComponent(string typeName)
    {
        return IsValid && NativeApi.ComponentGet(Id, typeName, out _);
    }

    // 强类型包装（如 GetComponent<SpriteRendererRef>("SpriteRenderer")）；缺失返回 null。
    public T? GetComponent<T>(string typeName) where T : ComponentRef, new()
    {
        if (!TryGetComponent(typeName, out ComponentRef raw))
        {
            return null;
        }
        var typed = new T();
        typed.Initialize(raw.Handle);
        return typed;
    }

    public static EntityRef Find(string name)
    {
        return NativeApi.EntityFindByName(name, out ulong id) ? new EntityRef(id) : default;
    }

    public static bool TryFind(string name, out EntityRef entity)
    {
        if (NativeApi.EntityFindByName(name, out ulong id))
        {
            entity = new EntityRef(id);
            return true;
        }
        entity = default;
        return false;
    }

    internal void EnsureValid()
    {
        if (!IsValid)
        {
            throw new EntityNotFoundException(Id);
        }
    }

    public bool Equals(EntityRef other) => Id == other.Id;

    public override bool Equals(object? obj) => obj is EntityRef other && Equals(other);

    public override int GetHashCode() => Id.GetHashCode();

    public static bool operator ==(EntityRef left, EntityRef right) => left.Equals(right);

    public static bool operator !=(EntityRef left, EntityRef right) => !left.Equals(right);

    public override string ToString() => $"EntityRef(0x{Id:X16})";
}
