namespace GsScripting;

// 脚本内日志入口：直通引擎日志系统（gs_log_* 函数表）。
public static class Debug
{
    public static void Log(object? message) => NativeApi.LogInfo(message?.ToString() ?? string.Empty);

    public static void LogWarning(object? message) =>
        NativeApi.LogWarn(message?.ToString() ?? string.Empty);

    public static void LogError(object? message) =>
        NativeApi.LogError(message?.ToString() ?? string.Empty);
}
