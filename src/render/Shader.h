#pragma once

#include <memory>
#include <string>
#include <string_view>

#include <glm/glm.hpp>

namespace eva {

// 着色器源码。存字符串而不是路径：
//   render 层不读文件（那是 assets/platform 的事），
//   调用方负责把 .vert/.frag 读进来再交给 CreateShader。
struct ShaderSource {
    std::string name = "shader";   // 仅用于日志，例如 "basic"
    std::string vertex;            // GLSL 顶点着色器源码
    std::string fragment;          // GLSL 片段着色器源码
};

// 着色器程序接口。上层只依赖它，不认识 GLuint。
class IShader {
public:
    virtual ~IShader() = default;

    // 删除拷贝；接口没有可复制的语义。
    // 注意：删除拷贝构造会抑制隐式默认构造，所以下面必须显式声明。
    IShader(const IShader&) = delete;
    IShader& operator=(const IShader&) = delete;

    // 绑定/解绑当前程序。不改对象状态，因此是 const。
    virtual void Bind() const = 0;
    virtual void Unbind() const = 0;

    // 编译或链接失败时为 false；此时对象仍可安全析构，但不应 Bind。
    [[nodiscard]] virtual bool IsValid() const noexcept = 0;

    // ---- uniform 设置 ----
    // name 用 string_view：调用方通常传字面量，不需要构造 std::string。
    // 实现内部会把 name 转成 key 查缓存（短名字走 SSO，不分配堆内存）。
    // 名字不存在时静默忽略？不——实现会记一次警告，避免拼写错误无声无息。
    virtual void SetInt(std::string_view name, int value) = 0;
    virtual void SetFloat(std::string_view name, float value) = 0;
    virtual void SetVec2(std::string_view name, const glm::vec2& value) = 0;
    virtual void SetVec3(std::string_view name, const glm::vec3& value) = 0;
    virtual void SetVec4(std::string_view name, const glm::vec4& value) = 0;
    virtual void SetMat4(std::string_view name, const glm::mat4& value) = 0;

protected:
    IShader() = default;
};

// 编译并链接一个着色器程序。
// 失败返回 nullptr；具体错误（带行号的源码摘录）由实现写入日志。
[[nodiscard]] std::unique_ptr<IShader> CreateShader(const ShaderSource& source);

} // namespace eva
