namespace GsScripting;

// 键码表：数值与引擎 core/Event.h 的 gs::Key 一一对应（冻结；新增只能追加）。
public enum KeyCode
{
    Unknown = 0,

    A = 1, B = 2, C = 3, D = 4, E = 5, F = 6, G = 7, H = 8, I = 9, J = 10, K = 11, L = 12, M = 13,
    N = 14, O = 15, P = 16, Q = 17, R = 18, S = 19, T = 20, U = 21, V = 22, W = 23, X = 24, Y = 25, Z = 26,

    Num0 = 27, Num1 = 28, Num2 = 29, Num3 = 30, Num4 = 31, Num5 = 32, Num6 = 33, Num7 = 34, Num8 = 35, Num9 = 36,

    F1 = 37, F2 = 38, F3 = 39, F4 = 40, F5 = 41, F6 = 42,
    F7 = 43, F8 = 44, F9 = 45, F10 = 46, F11 = 47, F12 = 48,

    Up = 49, Down = 50, Left = 51, Right = 52,
    Space = 53, Enter = 54, Escape = 55, Tab = 56,
    Backspace = 57, Delete = 58, Insert = 59,
    Home = 60, End = 61, PageUp = 62, PageDown = 63,

    LeftShift = 64, LeftControl = 65, LeftAlt = 66,
    RightShift = 67, RightControl = 68, RightAlt = 69,
}

// 输入查询：与引擎输入模块同源（GetKey=按住，GetKeyDown=本帧按下，GetKeyUp=本帧抬起）。
public static class Input
{
    public static bool GetKey(KeyCode key) => NativeApi.InputKeyDown((int)key);

    public static bool GetKeyDown(KeyCode key) => NativeApi.InputKeyPressed((int)key);

    public static bool GetKeyUp(KeyCode key) => NativeApi.InputKeyReleased((int)key);

    // button：0=左键 1=中键 2=右键 3=X1 4=X2。
    public static bool GetMouseButtonDown(int button) => NativeApi.InputMouseButtonPressed(button);
}
