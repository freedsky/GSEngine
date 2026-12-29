#include "render/Shader.h"

#include "render/backend/gl/GLInternal.h"

#include "core/Log.h"

#include <glad/glad.h>
#include <glm/gtc/type_ptr.hpp>

#include <algorithm>
#include <functional>
#include <cctype>
#include <cstddef>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace gs {
namespace {

std::vector<std::string_view> SplitLines(std::string_view text) {
    std::vector<std::string_view> lines;
    std::size_t start = 0;

    // 不保留末尾换行产生的空行：源码/日志几乎都以 '\n' 结尾，
    // 保留它会多打一行没有内容的"第 N 行"。
    while (start < text.size()) {
        const std::size_t end = text.find('\n', start);
        if (end == std::string_view::npos) {
            lines.push_back(text.substr(start));
            break;
        }
        lines.push_back(text.substr(start, end - start));
        start = end + 1;
    }

    if (lines.empty()) {
        lines.push_back(std::string_view{});
    }
    return lines;
}

std::string_view TrimRight(std::string_view text) {
    while (!text.empty() &&
           (text.back() == '\r' || text.back() == ' ' || text.back() == '\t')) {
        text.remove_suffix(1);
    }
    return text;
}

// 从 GLSL 日志里找第一处行号标记，兼容常见格式：
//   NVIDIA 新驱动: 0(4) : error C1503: ...
//   NVIDIA 旧驱动: 0:12(3): error C1008: ...
//   AMD / Intel:   ERROR: 0:12: ...
int ParseErrorLine(std::string_view log) {
    for (std::size_t i = 0; i + 2 < log.size(); ++i) {
        if (log[i] != '0') {
            continue;
        }
        // 行号标记的两种分隔符：'0:12' 或 '0(4)'
        if (log[i + 1] != ':' && log[i + 1] != '(') {
            continue;
        }
        if (std::isdigit(static_cast<unsigned char>(log[i + 2])) == 0) {
            continue;
        }

        int line = 0;
        std::size_t j = i + 2;
        while (j < log.size() &&
               std::isdigit(static_cast<unsigned char>(log[j])) != 0) {
            line = line * 10 + (log[j] - '0');
            ++j;
        }
        return line;
    }
    return -1;
}

void LogInfoLog(std::string_view log) {
    for (const std::string_view line : SplitLines(log)) {
        const std::string_view trimmed = TrimRight(line);
        if (!trimmed.empty()) {
            GS_LOG_ERROR("  {}", trimmed);
        }
    }
}

void LogSourceContext(std::string_view code, int errorLine, int radius) {
    const std::vector<std::string_view> lines = SplitLines(code);
    const int first = std::max(1, errorLine - radius);
    const int last = std::min(static_cast<int>(lines.size()), errorLine + radius);

    GS_LOG_ERROR("--- 源码 {}-{} 行 ---", first, last);
    for (int number = first; number <= last; ++number) {
        GS_LOG_ERROR("{:>4} | {}", number, TrimRight(lines[static_cast<std::size_t>(number - 1)]));
    }
}

GLuint CompileStage(GLenum type, const ShaderSource& source, const char* stageName) {
    const std::string& code =
        (type == GL_VERTEX_SHADER) ? source.vertex : source.fragment;

    const GLuint shader = glCreateShader(type);
    const char* sourcePtr = code.c_str();
    glShaderSource(shader, 1, &sourcePtr, nullptr);
    glCompileShader(shader);

    GLint compiled = GL_FALSE;
    glGetShaderiv(shader, GL_COMPILE_STATUS, &compiled);
    if (compiled == GL_TRUE) {
        return shader;
    }

    GLint logLength = 0;
    glGetShaderiv(shader, GL_INFO_LOG_LENGTH, &logLength);

    std::string log;
    if (logLength > 0) {
        log.resize(static_cast<std::size_t>(logLength));
        GLsizei written = 0;
        glGetShaderInfoLog(shader, logLength, &written, log.data());
        log.resize(static_cast<std::size_t>(written));
    }

    GS_LOG_ERROR("Shader '{}' 编译失败 ({})", source.name, stageName);
    LogInfoLog(log);

    const int errorLine = ParseErrorLine(log);
    if (errorLine > 0) {
        LogSourceContext(code, errorLine, 2);
    }

    glDeleteShader(shader);
    return 0;
}

void LogProgramError(const ShaderSource& source, GLuint program) {
    GLint logLength = 0;
    glGetProgramiv(program, GL_INFO_LOG_LENGTH, &logLength);

    std::string log;
    if (logLength > 0) {
        log.resize(static_cast<std::size_t>(logLength));
        GLsizei written = 0;
        glGetProgramInfoLog(program, logLength, &written, log.data());
        log.resize(static_cast<std::size_t>(written));
    }

    GS_LOG_ERROR("Shader '{}' 链接失败", source.name);
    LogInfoLog(log);
}

class GLShader final : public IShader {
public:
    explicit GLShader(const ShaderSource& source);
    ~GLShader() override;

    GLShader(const GLShader&) = delete;
    GLShader& operator=(const GLShader&) = delete;

    void Bind() const override { glUseProgram(m_Program); }
    void Unbind() const override { glUseProgram(0); }

    [[nodiscard]] bool IsValid() const noexcept override { return m_Program != 0; }

    void SetInt(std::string_view name, int value) override {
        const int location = Location(name);
        if (location >= 0) {
            glUniform1i(location, value);
        }
    }

    void SetFloat(std::string_view name, float value) override {
        const int location = Location(name);
        if (location >= 0) {
            glUniform1f(location, value);
        }
    }

    void SetVec2(std::string_view name, const glm::vec2& value) override {
        const int location = Location(name);
        if (location >= 0) {
            glUniform2fv(location, 1, glm::value_ptr(value));
        }
    }

    void SetVec3(std::string_view name, const glm::vec3& value) override {
        const int location = Location(name);
        if (location >= 0) {
            glUniform3fv(location, 1, glm::value_ptr(value));
        }
    }

    void SetVec4(std::string_view name, const glm::vec4& value) override {
        const int location = Location(name);
        if (location >= 0) {
            glUniform4fv(location, 1, glm::value_ptr(value));
        }
    }

    void SetMat4(std::string_view name, const glm::mat4& value) override {
        const int location = Location(name);
        if (location >= 0) {
            glUniformMatrix4fv(location, 1, GL_FALSE, glm::value_ptr(value));
        }
    }

    void SetUniformBlock(std::string_view blockName, u32 binding) override {
        if (m_Program == 0) {
            return;
        }
        const std::string key{blockName};
        const GLuint index = glGetUniformBlockIndex(m_Program, key.c_str());
        if (index == GL_INVALID_INDEX) {
            if (m_WarnedBlocks.insert(key).second) {
                GS_LOG_WARN("Shader '{}' 中不存在 uniform block: {}", m_Name, key);
            }
            return;
        }
        glUniformBlockBinding(m_Program, index, binding);
    }

private:
    int Location(std::string_view name) {
        if (m_Program == 0) {
            return -1;
        }

        // 透明查找：命中路径零字符串分配（每帧每个 uniform 调用都会走这里）。
        if (const auto it = m_Locations.find(name); it != m_Locations.end()) {
            return it->second;
        }

        const std::string key{name};
        const int location = glGetUniformLocation(m_Program, key.c_str());
        m_Locations.emplace(key, location);

        if (location < 0) {
            // 只警告一次：缓存里已经记下 -1，后续查询不会重复刷屏。
            GS_LOG_WARN("Shader '{}' 中不存在 uniform: {}", m_Name, key);
        }
        return location;
    }

    struct StringHash {
        using is_transparent = void;
        std::size_t operator()(std::string_view text) const noexcept {
            return std::hash<std::string_view>{}(text);
        }
        std::size_t operator()(const std::string& text) const noexcept {
            return std::hash<std::string_view>{}(text);
        }
    };

    GLuint m_Program = 0;
    std::string m_Name;
    std::unordered_map<std::string, int, StringHash, std::equal_to<>> m_Locations;
    std::unordered_set<std::string> m_WarnedBlocks;
};

GLShader::GLShader(const ShaderSource& source) : m_Name(source.name) {
    const GLuint vertex = CompileStage(GL_VERTEX_SHADER, source, "vertex");
    if (vertex == 0) {
        return;
    }

    const GLuint fragment = CompileStage(GL_FRAGMENT_SHADER, source, "fragment");
    if (fragment == 0) {
        glDeleteShader(vertex);
        return;
    }

    const GLuint program = glCreateProgram();
    glAttachShader(program, vertex);
    glAttachShader(program, fragment);
    glLinkProgram(program);

    GLint linked = GL_FALSE;
    glGetProgramiv(program, GL_LINK_STATUS, &linked);

    glDetachShader(program, vertex);
    glDetachShader(program, fragment);
    glDeleteShader(vertex);
    glDeleteShader(fragment);

    if (linked != GL_TRUE) {
        LogProgramError(source, program);
        glDeleteProgram(program);
        return;
    }

    m_Program = program;
}

GLShader::~GLShader() {
    if (m_Program != 0) {
        glDeleteProgram(m_Program);
        m_Program = 0;
    }
}

} // namespace

namespace gl {

std::unique_ptr<IShader> CreateShader(const ShaderSource& source) {
    auto shader = std::make_unique<GLShader>(source);
    if (!shader->IsValid()) {
        return nullptr;
    }
    return shader;
}

} // namespace gl

} // namespace gs
