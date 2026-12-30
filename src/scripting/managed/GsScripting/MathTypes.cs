namespace GsScripting;

// 脚本层数学类型（与引擎 glm 解耦的轻量值类型）。
public struct Vector3
{
    public float X;
    public float Y;
    public float Z;

    public Vector3(float x, float y, float z)
    {
        X = x;
        Y = y;
        Z = z;
    }

    public override string ToString() => $"({X}, {Y}, {Z})";
}

// 四元数：字段顺序与函数表 transform_*_rot 一致（xyzw）。
public struct Quaternion
{
    public float X;
    public float Y;
    public float Z;
    public float W;

    public Quaternion(float x, float y, float z, float w)
    {
        X = x;
        Y = y;
        Z = z;
        W = w;
    }

    public static Quaternion Identity => new Quaternion(0f, 0f, 0f, 1f);

    public override string ToString() => $"({X}, {Y}, {Z}, {W})";
}
