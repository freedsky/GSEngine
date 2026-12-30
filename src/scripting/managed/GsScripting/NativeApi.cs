using System.Runtime.InteropServices;
using System.Text;

namespace GsScripting;

// 引擎函数表（gs_script_api.h）的托管侧持有者。
// 指针由宿主在初始化时注入，不用 [DllImport]（避免 DLL 名解析脆弱）；
// 表布局：u32 apiVersion + u32 structSize + 26 个函数指针（与台账顺序一致）。
internal static class NativeApi
{
    public const uint ExpectedApiVersion = 1u;
    private const int ExpectedFieldCount = 32;

    [UnmanagedFunctionPointer(CallingConvention.Cdecl)]
    private delegate void LogFn(IntPtr msgUtf8);

    [UnmanagedFunctionPointer(CallingConvention.Cdecl)]
    [return: MarshalAs(UnmanagedType.I1)]
    private delegate bool BoolIdFn(ulong id);

    [UnmanagedFunctionPointer(CallingConvention.Cdecl)]
    private delegate IntPtr GetNameFn(ulong id);

    [UnmanagedFunctionPointer(CallingConvention.Cdecl)]
    private delegate void SetNameFn(ulong id, IntPtr nameUtf8);

    [UnmanagedFunctionPointer(CallingConvention.Cdecl)]
    private delegate void SetActiveFn(ulong id, [MarshalAs(UnmanagedType.I1)] bool active);

    [UnmanagedFunctionPointer(CallingConvention.Cdecl)]
    [return: MarshalAs(UnmanagedType.I1)]
    private delegate bool FindByNameFn(IntPtr nameUtf8, out ulong id);

    [UnmanagedFunctionPointer(CallingConvention.Cdecl)]
    private delegate void IdFn(ulong id);

    [UnmanagedFunctionPointer(CallingConvention.Cdecl)]
    private unsafe delegate void GetVec3Fn(ulong id, float* outValues);

    [UnmanagedFunctionPointer(CallingConvention.Cdecl)]
    private unsafe delegate void SetVec3Fn(ulong id, float* inValues);

    [UnmanagedFunctionPointer(CallingConvention.Cdecl)]
    private unsafe delegate void GetVec4Fn(ulong id, float* outValues);

    [UnmanagedFunctionPointer(CallingConvention.Cdecl)]
    private unsafe delegate void SetVec4Fn(ulong id, float* inValues);

    [UnmanagedFunctionPointer(CallingConvention.Cdecl)]
    [return: MarshalAs(UnmanagedType.I1)]
    private delegate bool GetParentFn(ulong id, out ulong parentId);

    [UnmanagedFunctionPointer(CallingConvention.Cdecl)]
    private delegate void SetParentFn(ulong id, ulong parentId);

    [UnmanagedFunctionPointer(CallingConvention.Cdecl)]
    private delegate float FloatFn();

    [UnmanagedFunctionPointer(CallingConvention.Cdecl)]
    private delegate double DoubleFn();

    [UnmanagedFunctionPointer(CallingConvention.Cdecl)]
    [return: MarshalAs(UnmanagedType.I1)]
    private delegate bool KeyFn(int key);

    [UnmanagedFunctionPointer(CallingConvention.Cdecl)]
    [return: MarshalAs(UnmanagedType.I1)]
    private delegate bool ComponentGetFn(ulong entityId, IntPtr typeNameUtf8, out ulong componentId);

    [UnmanagedFunctionPointer(CallingConvention.Cdecl)]
    [return: MarshalAs(UnmanagedType.I1)]
    private delegate bool ComponentIsValidFn(ulong componentId);

    [UnmanagedFunctionPointer(CallingConvention.Cdecl)]
    private delegate IntPtr ComponentGetTypeFn(ulong componentId);

    [UnmanagedFunctionPointer(CallingConvention.Cdecl)]
    private delegate ulong ComponentGetEntityFn(ulong componentId);

    [UnmanagedFunctionPointer(CallingConvention.Cdecl)]
    private delegate IntPtr ComponentGetFieldFn(ulong componentId, IntPtr fieldNameUtf8);

    [UnmanagedFunctionPointer(CallingConvention.Cdecl)]
    [return: MarshalAs(UnmanagedType.I1)]
    private delegate bool ComponentSetFieldFn(ulong componentId, IntPtr fieldNameUtf8, IntPtr jsonUtf8);

    private static LogFn? s_logInfo;
    private static LogFn? s_logWarn;
    private static LogFn? s_logError;

    private static BoolIdFn? s_entityIsValid;
    private static GetNameFn? s_entityGetName;
    private static SetNameFn? s_entitySetName;
    private static BoolIdFn? s_entityIsActive;
    private static SetActiveFn? s_entitySetActive;
    private static FindByNameFn? s_entityFindByName;
    private static IdFn? s_entityDestroy;

    private static GetVec3Fn? s_transformGetLocalPos;
    private static SetVec3Fn? s_transformSetLocalPos;
    private static GetVec4Fn? s_transformGetLocalRot;
    private static SetVec4Fn? s_transformSetLocalRot;
    private static GetVec3Fn? s_transformGetLocalScale;
    private static SetVec3Fn? s_transformSetLocalScale;
    private static GetVec3Fn? s_transformGetWorldPos;
    private static SetVec3Fn? s_transformSetWorldPos;
    private static GetParentFn? s_transformGetParent;
    private static SetParentFn? s_transformSetParent;

    private static FloatFn? s_timeDelta;
    private static DoubleFn? s_timeSinceStart;

    private static KeyFn? s_inputKeyDown;
    private static KeyFn? s_inputKeyPressed;
    private static KeyFn? s_inputKeyReleased;
    private static KeyFn? s_inputMouseButtonPressed;

    private static ComponentGetFn? s_componentGet;
    private static ComponentIsValidFn? s_componentIsValid;
    private static ComponentGetTypeFn? s_componentGetType;
    private static ComponentGetEntityFn? s_componentGetEntity;
    private static ComponentGetFieldFn? s_componentGetField;
    private static ComponentSetFieldFn? s_componentSetField;

    public static bool Initialized => s_logInfo != null;

    public static bool Init(IntPtr tablePtr)
    {
        if (tablePtr == IntPtr.Zero)
        {
            return false;
        }
        uint version = unchecked((uint)Marshal.ReadInt32(tablePtr, 0));
        uint structSize = unchecked((uint)Marshal.ReadInt32(tablePtr, 4));
        long expectedSize = 2 * sizeof(uint) + (long)ExpectedFieldCount * IntPtr.Size;
        if (version != ExpectedApiVersion || structSize != (uint)expectedSize)
        {
            return false;
        }

        int offset = 8;
        s_logInfo = ReadDelegate<LogFn>(tablePtr, ref offset);
        s_logWarn = ReadDelegate<LogFn>(tablePtr, ref offset);
        s_logError = ReadDelegate<LogFn>(tablePtr, ref offset);

        s_entityIsValid = ReadDelegate<BoolIdFn>(tablePtr, ref offset);
        s_entityGetName = ReadDelegate<GetNameFn>(tablePtr, ref offset);
        s_entitySetName = ReadDelegate<SetNameFn>(tablePtr, ref offset);
        s_entityIsActive = ReadDelegate<BoolIdFn>(tablePtr, ref offset);
        s_entitySetActive = ReadDelegate<SetActiveFn>(tablePtr, ref offset);
        s_entityFindByName = ReadDelegate<FindByNameFn>(tablePtr, ref offset);
        s_entityDestroy = ReadDelegate<IdFn>(tablePtr, ref offset);

        s_transformGetLocalPos = ReadDelegate<GetVec3Fn>(tablePtr, ref offset);
        s_transformSetLocalPos = ReadDelegate<SetVec3Fn>(tablePtr, ref offset);
        s_transformGetLocalRot = ReadDelegate<GetVec4Fn>(tablePtr, ref offset);
        s_transformSetLocalRot = ReadDelegate<SetVec4Fn>(tablePtr, ref offset);
        s_transformGetLocalScale = ReadDelegate<GetVec3Fn>(tablePtr, ref offset);
        s_transformSetLocalScale = ReadDelegate<SetVec3Fn>(tablePtr, ref offset);
        s_transformGetWorldPos = ReadDelegate<GetVec3Fn>(tablePtr, ref offset);
        s_transformSetWorldPos = ReadDelegate<SetVec3Fn>(tablePtr, ref offset);
        s_transformGetParent = ReadDelegate<GetParentFn>(tablePtr, ref offset);
        s_transformSetParent = ReadDelegate<SetParentFn>(tablePtr, ref offset);

        s_timeDelta = ReadDelegate<FloatFn>(tablePtr, ref offset);
        s_timeSinceStart = ReadDelegate<DoubleFn>(tablePtr, ref offset);

        s_inputKeyDown = ReadDelegate<KeyFn>(tablePtr, ref offset);
        s_inputKeyPressed = ReadDelegate<KeyFn>(tablePtr, ref offset);
        s_inputKeyReleased = ReadDelegate<KeyFn>(tablePtr, ref offset);
        s_inputMouseButtonPressed = ReadDelegate<KeyFn>(tablePtr, ref offset);

        s_componentGet = ReadDelegate<ComponentGetFn>(tablePtr, ref offset);
        s_componentIsValid = ReadDelegate<ComponentIsValidFn>(tablePtr, ref offset);
        s_componentGetType = ReadDelegate<ComponentGetTypeFn>(tablePtr, ref offset);
        s_componentGetEntity = ReadDelegate<ComponentGetEntityFn>(tablePtr, ref offset);
        s_componentGetField = ReadDelegate<ComponentGetFieldFn>(tablePtr, ref offset);
        s_componentSetField = ReadDelegate<ComponentSetFieldFn>(tablePtr, ref offset);

        return s_logInfo != null && s_logWarn != null && s_logError != null &&
               s_entityIsValid != null && s_entityGetName != null && s_entitySetName != null &&
               s_entityIsActive != null && s_entitySetActive != null &&
               s_entityFindByName != null && s_entityDestroy != null &&
               s_transformGetLocalPos != null && s_transformSetLocalPos != null &&
               s_transformGetLocalRot != null && s_transformSetLocalRot != null &&
               s_transformGetLocalScale != null && s_transformSetLocalScale != null &&
               s_transformGetWorldPos != null && s_transformSetWorldPos != null &&
               s_transformGetParent != null && s_transformSetParent != null &&
               s_timeDelta != null && s_timeSinceStart != null &&
               s_inputKeyDown != null && s_inputKeyPressed != null &&
               s_inputKeyReleased != null && s_inputMouseButtonPressed != null &&
               s_componentGet != null && s_componentIsValid != null &&
               s_componentGetType != null && s_componentGetEntity != null &&
               s_componentGetField != null && s_componentSetField != null;
    }

    private static T? ReadDelegate<T>(IntPtr tablePtr, ref int offset) where T : Delegate
    {
        IntPtr fn = Marshal.ReadIntPtr(tablePtr, offset);
        offset += IntPtr.Size;
        return fn == IntPtr.Zero ? null : Marshal.GetDelegateForFunctionPointer<T>(fn);
    }

    private static IntPtr AllocUtf8(string text)
    {
        return Marshal.StringToCoTaskMemUTF8(text);
    }

    private static void Invoke(LogFn? fn, string message)
    {
        if (fn == null)
        {
            return;
        }
        IntPtr ptr = AllocUtf8(message);
        try
        {
            fn(ptr);
        }
        finally
        {
            Marshal.FreeCoTaskMem(ptr);
        }
    }

    public static void LogInfo(string message) => Invoke(s_logInfo, message);

    public static void LogWarn(string message) => Invoke(s_logWarn, message);

    public static void LogError(string message) => Invoke(s_logError, message);

    // ---- entity ----
    public static bool EntityIsValid(ulong id) => s_entityIsValid != null && s_entityIsValid(id);

    public static string? EntityGetName(ulong id)
    {
        if (s_entityGetName == null)
        {
            return null;
        }
        IntPtr ptr = s_entityGetName(id);
        return ptr == IntPtr.Zero ? null : Marshal.PtrToStringUTF8(ptr);
    }

    public static void EntitySetName(ulong id, string name)
    {
        if (s_entitySetName == null)
        {
            return;
        }
        IntPtr ptr = AllocUtf8(name);
        try
        {
            s_entitySetName(id, ptr);
        }
        finally
        {
            Marshal.FreeCoTaskMem(ptr);
        }
    }

    public static bool EntityIsActive(ulong id) => s_entityIsActive != null && s_entityIsActive(id);

    public static void EntitySetActive(ulong id, bool active) => s_entitySetActive?.Invoke(id, active);

    public static bool EntityFindByName(string name, out ulong id)
    {
        id = 0;
        if (s_entityFindByName == null)
        {
            return false;
        }
        IntPtr ptr = AllocUtf8(name);
        try
        {
            return s_entityFindByName(ptr, out id);
        }
        finally
        {
            Marshal.FreeCoTaskMem(ptr);
        }
    }

    public static void EntityDestroy(ulong id) => s_entityDestroy?.Invoke(id);

    // ---- transform ----
    public static Vector3 TransformGetLocalPos(ulong id) => ReadVec3(s_transformGetLocalPos, id);

    public static void TransformSetLocalPos(ulong id, Vector3 value) =>
        WriteVec3(s_transformSetLocalPos, id, value);

    public static Quaternion TransformGetLocalRot(ulong id)
    {
        if (s_transformGetLocalRot == null)
        {
            return Quaternion.Identity;
        }
        unsafe
        {
            float* buffer = stackalloc float[4];
            s_transformGetLocalRot(id, buffer);
            return new Quaternion(buffer[0], buffer[1], buffer[2], buffer[3]);
        }
    }

    public static void TransformSetLocalRot(ulong id, Quaternion value)
    {
        if (s_transformSetLocalRot == null)
        {
            return;
        }
        unsafe
        {
            float* buffer = stackalloc float[4];
            buffer[0] = value.X;
            buffer[1] = value.Y;
            buffer[2] = value.Z;
            buffer[3] = value.W;
            s_transformSetLocalRot(id, buffer);
        }
    }

    public static Vector3 TransformGetLocalScale(ulong id) => ReadVec3(s_transformGetLocalScale, id);

    public static void TransformSetLocalScale(ulong id, Vector3 value) =>
        WriteVec3(s_transformSetLocalScale, id, value);

    public static Vector3 TransformGetWorldPos(ulong id) => ReadVec3(s_transformGetWorldPos, id);

    public static void TransformSetWorldPos(ulong id, Vector3 value) =>
        WriteVec3(s_transformSetWorldPos, id, value);

    public static bool TransformGetParent(ulong id, out ulong parentId)
    {
        parentId = 0;
        return s_transformGetParent != null && s_transformGetParent(id, out parentId);
    }

    public static void TransformSetParent(ulong id, ulong parentId) =>
        s_transformSetParent?.Invoke(id, parentId);

    private static unsafe Vector3 ReadVec3(GetVec3Fn? fn, ulong id)
    {
        if (fn == null)
        {
            return default;
        }
        float* buffer = stackalloc float[3];
        fn(id, buffer);
        return new Vector3(buffer[0], buffer[1], buffer[2]);
    }

    private static unsafe void WriteVec3(SetVec3Fn? fn, ulong id, Vector3 value)
    {
        if (fn == null)
        {
            return;
        }
        float* buffer = stackalloc float[3];
        buffer[0] = value.X;
        buffer[1] = value.Y;
        buffer[2] = value.Z;
        fn(id, buffer);
    }

    // ---- time ----
    public static float TimeDelta() => s_timeDelta != null ? s_timeDelta() : 0f;

    public static double TimeSinceStart() => s_timeSinceStart != null ? s_timeSinceStart() : 0d;

    // ---- input ----
    public static bool InputKeyDown(int key) => s_inputKeyDown != null && s_inputKeyDown(key);

    public static bool InputKeyPressed(int key) => s_inputKeyPressed != null && s_inputKeyPressed(key);

    public static bool InputKeyReleased(int key) =>
        s_inputKeyReleased != null && s_inputKeyReleased(key);

    public static bool InputMouseButtonPressed(int button) =>
        s_inputMouseButtonPressed != null && s_inputMouseButtonPressed(button);

    // ---- component（S5）----
    public static bool ComponentGet(ulong entityId, string typeName, out ulong componentId)
    {
        componentId = 0;
        if (s_componentGet == null || entityId == 0 || string.IsNullOrEmpty(typeName))
        {
            return false;
        }
        IntPtr ptr = AllocUtf8(typeName);
        try
        {
            return s_componentGet(entityId, ptr, out componentId);
        }
        finally
        {
            Marshal.FreeCoTaskMem(ptr);
        }
    }

    public static bool ComponentIsValid(ulong componentId) =>
        s_componentIsValid != null && componentId != 0 && s_componentIsValid(componentId);

    public static string? ComponentGetType(ulong componentId)
    {
        if (s_componentGetType == null)
        {
            return null;
        }
        IntPtr ptr = s_componentGetType(componentId);
        return ptr == IntPtr.Zero ? null : Marshal.PtrToStringUTF8(ptr);
    }

    public static ulong ComponentGetEntity(ulong componentId) =>
        s_componentGetEntity != null ? s_componentGetEntity(componentId) : 0;

    public static string? ComponentGetField(ulong componentId, string fieldName)
    {
        if (s_componentGetField == null || string.IsNullOrEmpty(fieldName))
        {
            return null;
        }
        IntPtr fieldPtr = AllocUtf8(fieldName);
        try
        {
            IntPtr ptr = s_componentGetField(componentId, fieldPtr);
            return ptr == IntPtr.Zero ? null : Marshal.PtrToStringUTF8(ptr);
        }
        finally
        {
            Marshal.FreeCoTaskMem(fieldPtr);
        }
    }

    public static bool ComponentSetField(ulong componentId, string fieldName, string jsonValue)
    {
        if (s_componentSetField == null || string.IsNullOrEmpty(fieldName))
        {
            return false;
        }
        IntPtr fieldPtr = AllocUtf8(fieldName);
        IntPtr valuePtr = AllocUtf8(jsonValue);
        try
        {
            return s_componentSetField(componentId, fieldPtr, valuePtr);
        }
        finally
        {
            Marshal.FreeCoTaskMem(fieldPtr);
            Marshal.FreeCoTaskMem(valuePtr);
        }
    }
}
