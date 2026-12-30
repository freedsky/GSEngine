namespace GsScripting;

// 时间查询：DeltaTime 为上一帧步长，SinceStart 为本次运行（场景激活）以来秒数。
public static class Time
{
    public static float DeltaTime => NativeApi.TimeDelta();

    public static double SinceStart => NativeApi.TimeSinceStart();
}
