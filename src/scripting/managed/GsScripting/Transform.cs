namespace GsScripting;

// Transform 包装：局部/世界位置、四元数旋转（xyzw）、缩放与父子关系。
// 每次读写都校验实体有效性，失效句柄抛 EntityNotFoundException。
public sealed class Transform
{
    public Transform(ulong entityId)
    {
        EntityId = entityId;
    }

    public ulong EntityId { get; }

    public Vector3 LocalPosition
    {
        get
        {
            EnsureValid();
            return NativeApi.TransformGetLocalPos(EntityId);
        }
        set
        {
            EnsureValid();
            NativeApi.TransformSetLocalPos(EntityId, value);
        }
    }

    public Quaternion LocalRotation
    {
        get
        {
            EnsureValid();
            return NativeApi.TransformGetLocalRot(EntityId);
        }
        set
        {
            EnsureValid();
            NativeApi.TransformSetLocalRot(EntityId, value);
        }
    }

    public Vector3 LocalScale
    {
        get
        {
            EnsureValid();
            return NativeApi.TransformGetLocalScale(EntityId);
        }
        set
        {
            EnsureValid();
            NativeApi.TransformSetLocalScale(EntityId, value);
        }
    }

    public Vector3 WorldPosition
    {
        get
        {
            EnsureValid();
            return NativeApi.TransformGetWorldPos(EntityId);
        }
        set
        {
            EnsureValid();
            NativeApi.TransformSetWorldPos(EntityId, value);
        }
    }

    // null = 根节点。
    public EntityRef? Parent
    {
        get
        {
            EnsureValid();
            return NativeApi.TransformGetParent(EntityId, out ulong parentId)
                       ? new EntityRef(parentId)
                       : (EntityRef?)null;
        }
        set
        {
            EnsureValid();
            if (value.HasValue)
            {
                value.Value.EnsureValid();
                NativeApi.TransformSetParent(EntityId, value.Value.Id);
            }
            else
            {
                NativeApi.TransformSetParent(EntityId, 0);
            }
        }
    }

    private void EnsureValid()
    {
        if (EntityId == 0 || !NativeApi.EntityIsValid(EntityId))
        {
            throw new EntityNotFoundException(EntityId);
        }
    }
}
