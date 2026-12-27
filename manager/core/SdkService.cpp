#include "manager/core/SdkService.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string_view>
#include <system_error>

#include <nlohmann/json.hpp>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>
#endif

#include "core/Log.h"
#include "manager/core/PathUtil.h"
#include "platform/FileSystem.h"

namespace gs::manager {
namespace {

// ---------------------------------------------------------------------------
// SHA-256（FIPS 180-4）：只用于校验快照文件与 sdk.json 是否一致。
// ---------------------------------------------------------------------------
class Sha256 {
public:
    void Update(const std::uint8_t* data, std::size_t length) {
        for (std::size_t i = 0; i < length; ++i) {
            m_Block[m_BlockLength++] = data[i];
            if (m_BlockLength == 64) {
                Transform(m_Block.data());
                m_TotalBits += 512;
                m_BlockLength = 0;
            }
        }
    }

    std::array<std::uint8_t, 32> Finish() {
        m_TotalBits += static_cast<std::uint64_t>(m_BlockLength) * 8;
        m_Block[m_BlockLength++] = 0x80;
        if (m_BlockLength > 56) {
            while (m_BlockLength < 64) {
                m_Block[m_BlockLength++] = 0;
            }
            Transform(m_Block.data());
            m_BlockLength = 0;
        }
        while (m_BlockLength < 56) {
            m_Block[m_BlockLength++] = 0;
        }
        for (int i = 7; i >= 0; --i) {
            m_Block[m_BlockLength++] = static_cast<std::uint8_t>(m_TotalBits >> (i * 8));
        }
        Transform(m_Block.data());

        std::array<std::uint8_t, 32> digest{};
        for (std::size_t i = 0; i < 8; ++i) {
            digest[i * 4 + 0] = static_cast<std::uint8_t>(m_State[i] >> 24);
            digest[i * 4 + 1] = static_cast<std::uint8_t>(m_State[i] >> 16);
            digest[i * 4 + 2] = static_cast<std::uint8_t>(m_State[i] >> 8);
            digest[i * 4 + 3] = static_cast<std::uint8_t>(m_State[i]);
        }
        return digest;
    }

private:
    static constexpr std::array<std::uint32_t, 64> kRoundConstants = {
        0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u, 0x3956c25bu, 0x59f111f1u, 0x923f82a4u,
        0xab1c5ed5u, 0xd807aa98u, 0x12835b01u, 0x243185beu, 0x550c7dc3u, 0x72be5d74u, 0x80deb1feu,
        0x9bdc06a7u, 0xc19bf174u, 0xe49b69c1u, 0xefbe4786u, 0x0fc19dc6u, 0x240ca1ccu, 0x2de92c6fu,
        0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau, 0x983e5152u, 0xa831c66du, 0xb00327c8u, 0xbf597fc7u,
        0xc6e00bf3u, 0xd5a79147u, 0x06ca6351u, 0x14292967u, 0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu,
        0x53380d13u, 0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u, 0xa2bfe8a1u, 0xa81a664bu,
        0xc24b8b70u, 0xc76c51a3u, 0xd192e819u, 0xd6990624u, 0xf40e3585u, 0x106aa070u, 0x19a4c116u,
        0x1e376c08u, 0x2748774cu, 0x34b0bcb5u, 0x391c0cb3u, 0x4ed8aa4au, 0x5b9cca4fu, 0x682e6ff3u,
        0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u, 0x90befffau, 0xa4506cebu, 0xbef9a3f7u,
        0xc67178f2u};

    static std::uint32_t Rotr(std::uint32_t x, int n) { return (x >> n) | (x << (32 - n)); }

    void Transform(const std::uint8_t* block) {
        std::uint32_t w[64] = {};
        for (int i = 0; i < 16; ++i) {
            w[i] = (static_cast<std::uint32_t>(block[i * 4]) << 24) |
                   (static_cast<std::uint32_t>(block[i * 4 + 1]) << 16) |
                   (static_cast<std::uint32_t>(block[i * 4 + 2]) << 8) |
                   static_cast<std::uint32_t>(block[i * 4 + 3]);
        }
        for (int i = 16; i < 64; ++i) {
            const std::uint32_t s0 = Rotr(w[i - 15], 7) ^ Rotr(w[i - 15], 18) ^ (w[i - 15] >> 3);
            const std::uint32_t s1 = Rotr(w[i - 2], 17) ^ Rotr(w[i - 2], 19) ^ (w[i - 2] >> 10);
            w[i] = w[i - 16] + s0 + w[i - 7] + s1;
        }
        std::uint32_t a = m_State[0];
        std::uint32_t b = m_State[1];
        std::uint32_t c = m_State[2];
        std::uint32_t d = m_State[3];
        std::uint32_t e = m_State[4];
        std::uint32_t f = m_State[5];
        std::uint32_t g = m_State[6];
        std::uint32_t h = m_State[7];
        for (int i = 0; i < 64; ++i) {
            const std::uint32_t s1 = Rotr(e, 6) ^ Rotr(e, 11) ^ Rotr(e, 25);
            const std::uint32_t ch = (e & f) ^ (~e & g);
            const std::uint32_t temp1 = h + s1 + ch + kRoundConstants[i] + w[i];
            const std::uint32_t s0 = Rotr(a, 2) ^ Rotr(a, 13) ^ Rotr(a, 22);
            const std::uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
            const std::uint32_t temp2 = s0 + maj;
            h = g;
            g = f;
            f = e;
            e = d + temp1;
            d = c;
            c = b;
            b = a;
            a = temp1 + temp2;
        }
        m_State[0] += a;
        m_State[1] += b;
        m_State[2] += c;
        m_State[3] += d;
        m_State[4] += e;
        m_State[5] += f;
        m_State[6] += g;
        m_State[7] += h;
    }

    std::array<std::uint32_t, 8> m_State = {0x6a09e667u, 0xbb67ae85u, 0x3c6ef372u, 0xa54ff53au,
                                            0x510e527fu, 0x9b05688cu, 0x1f83d9abu, 0x5be0cd19u};
    std::array<std::uint8_t, 64> m_Block{};
    std::size_t m_BlockLength = 0;
    std::uint64_t m_TotalBits = 0;
};

std::string ToHex(const std::array<std::uint8_t, 32>& digest) {
    static constexpr char kHex[] = "0123456789abcdef";
    std::string out;
    out.reserve(64);
    for (const std::uint8_t byte : digest) {
        out.push_back(kHex[byte >> 4]);
        out.push_back(kHex[byte & 0x0F]);
    }
    return out;
}

bool HashFile(const std::string& path, std::string& outHex) {
    std::ifstream file(ToFsPath(path), std::ios::binary);
    if (!file) {
        return false;
    }
    Sha256 sha;
    std::array<char, 64 * 1024> buffer{};
    while (file) {
        file.read(buffer.data(), static_cast<std::streamsize>(buffer.size()));
        const std::streamsize got = file.gcount();
        if (got > 0) {
            sha.Update(reinterpret_cast<const std::uint8_t*>(buffer.data()),
                       static_cast<std::size_t>(got));
        }
    }
    if (!file.eof()) {
        return false;
    }
    outHex = ToHex(sha.Finish());
    return true;
}

// ---------------------------------------------------------------------------
// 进程与 PowerShell 调用
// ---------------------------------------------------------------------------
std::string EscapePsSingleQuoted(std::string_view value) {
    std::string out;
    out.reserve(value.size() + 4);
    for (const char c : value) {
        out.push_back(c);
        if (c == '\'') {
            out.push_back('\'');
        }
    }
    return out;
}

bool IsBareParameterToken(const std::string& token) {
    if (token.size() < 2 || token.front() != '-') {
        return false;
    }
    for (const char c : token) {
        const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                        (c >= '0' && c <= '9') || c == '-';
        if (!ok) {
            return false;
        }
    }
    return true;
}

std::wstring BuildPowerShellCommandLine(const std::string& scriptPath,
                                        const std::vector<std::string>& args) {
    std::string command = "& { [Console]::OutputEncoding=[System.Text.Encoding]::UTF8; "
                          "$env:PYTHONIOENCODING='utf-8'; & '";
    command += EscapePsSingleQuoted(scriptPath);
    command += "'";
    for (const std::string& arg : args) {
        command.push_back(' ');
        if (IsBareParameterToken(arg)) {
            command += arg;
        } else {
            command.push_back('\'');
            command += EscapePsSingleQuoted(arg);
            command.push_back('\'');
        }
    }
    command += "; exit $LASTEXITCODE }";
    std::wstring wide = L"powershell.exe -NoProfile -ExecutionPolicy Bypass -Command \"";
    wide += Utf8ToWide(command);
    wide += L"\"";
    return wide;
}

std::string DecodeLine(const std::string& raw) {
    if (raw.empty()) {
        return {};
    }
    int wideLength = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, raw.data(),
                                         static_cast<int>(raw.size()), nullptr, 0);
    UINT codePage = CP_UTF8;
    DWORD flags = MB_ERR_INVALID_CHARS;
    if (wideLength <= 0) {
        codePage = CP_ACP;
        flags = 0;
        wideLength = MultiByteToWideChar(codePage, flags, raw.data(), static_cast<int>(raw.size()),
                                         nullptr, 0);
        if (wideLength <= 0) {
            return raw;
        }
    }
    std::wstring wide(static_cast<std::size_t>(wideLength), L'\0');
    MultiByteToWideChar(codePage, flags, raw.data(), static_cast<int>(raw.size()), wide.data(),
                        wideLength);
    while (!wide.empty() && (wide.back() == L'\r' || wide.back() == L'\n')) {
        wide.pop_back();
    }
    return WideToUtf8(wide);
}

bool RunProcessStreaming(const std::wstring& commandLine, const std::string& workingDirUtf8,
                         const std::function<void(const std::string&)>& onLine, int* exitCode) {
    if (exitCode != nullptr) {
        *exitCode = -1;
    }
    SECURITY_ATTRIBUTES sa{};
    sa.nLength = sizeof(sa);
    sa.bInheritHandle = TRUE;
    HANDLE readPipe = nullptr;
    HANDLE writePipe = nullptr;
    if (!CreatePipe(&readPipe, &writePipe, &sa, 0)) {
        if (onLine) {
            onLine("无法创建进程输出管道");
        }
        return false;
    }
    SetHandleInformation(readPipe, HANDLE_FLAG_INHERIT, 0);

    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdOutput = writePipe;
    si.hStdError = writePipe;
    si.hStdInput = nullptr;

    PROCESS_INFORMATION pi{};
    std::wstring mutableCommand = commandLine;
    const std::wstring workingDir = workingDirUtf8.empty() ? std::wstring{}
                                                           : Utf8ToWide(workingDirUtf8);
    const BOOL created = CreateProcessW(nullptr, mutableCommand.data(), nullptr, nullptr, TRUE,
                                        CREATE_NO_WINDOW, nullptr,
                                        workingDir.empty() ? nullptr : workingDir.c_str(), &si,
                                        &pi);
    CloseHandle(writePipe);
    if (!created) {
        CloseHandle(readPipe);
        const DWORD err = GetLastError();
        GS_LOG_ERROR("进程启动失败（错误码 {}）: {}", err, WideToUtf8(commandLine));
        if (onLine) {
            onLine("无法启动进程（错误码 " + std::to_string(err) + "）");
        }
        return false;
    }
    GS_LOG_INFO("子进程已启动: pid={}", pi.dwProcessId);

    std::string pending;
    std::size_t totalBytes = 0;
    std::array<char, 4096> buffer{};
    DWORD readBytes = 0;
    bool readOk = true;
    while (readOk) {
        readOk = ReadFile(readPipe, buffer.data(), static_cast<DWORD>(buffer.size()), &readBytes,
                          nullptr) != FALSE;
        if (!readOk || readBytes == 0) {
            break;
        }
        totalBytes += readBytes;
        pending.append(buffer.data(), readBytes);
        std::size_t start = 0;
        std::size_t newline = pending.find('\n', start);
        while (newline != std::string::npos) {
            const std::string line = pending.substr(start, newline - start);
            if (onLine) {
                onLine(DecodeLine(line));
            }
            start = newline + 1;
            newline = pending.find('\n', start);
        }
        pending.erase(0, start);
    }
    if (!pending.empty() && onLine) {
        onLine(DecodeLine(pending));
    }
    CloseHandle(readPipe);
    WaitForSingleObject(pi.hProcess, INFINITE);
    DWORD code = 0;
    GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    if (exitCode != nullptr) {
        *exitCode = static_cast<int>(code);
    }
    GS_LOG_INFO("子进程结束: pid={} bytes={} exit={}", pi.dwProcessId, totalBytes,
                static_cast<int>(code));
    return true;
}

std::string ReadJsonString(const nlohmann::json& object, const char* key) {
    if (!object.is_object()) {
        return {};
    }
    const auto it = object.find(key);
    if (it == object.end() || !it->is_string()) {
        return {};
    }
    return it->get<std::string>();
}

bool IsSafeVersionName(const std::string& version) {
    if (version.empty() || version.size() > 64) {
        return false;
    }
    for (const char c : version) {
        const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                        (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.';
        if (!ok) {
            return false;
        }
    }
    if (version == "." || version == "..") {
        return false;
    }
    return true;
}

std::string RewriteJsonSdkField(const std::string& projectJsonText, const std::string& newRef,
                                bool& ok) {
    ok = false;
    nlohmann::json root = nlohmann::json::parse(projectJsonText, nullptr, false);
    if (root.is_discarded() || !root.is_object()) {
        return {};
    }
    root["sdk"] = newRef;
    ok = true;
    return root.dump(2);
}

bool RewriteVcxprojSdkDir(const std::string& projectDir, const std::string& newValue,
                          std::string& error) {
    bool foundAny = false;
    // 顶层目录项（文件）用 std::filesystem 枚举，按扩展名筛 .vcxproj。
    std::error_code ec;
    for (std::filesystem::directory_iterator it(ToFsPath(projectDir), ec), end; !ec && it != end;
         it.increment(ec)) {
        std::error_code entryEc;
        if (!it->is_regular_file(entryEc) || entryEc) {
            continue;
        }
        std::string fileName = FromFsPath(it->path().filename());
        if (fileName.size() <= 8) {
            continue;
        }
        std::string lower = fileName;
        std::transform(lower.begin(), lower.end(), lower.begin(),
                       [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        if (lower.size() < 8 || lower.compare(lower.size() - 8, 8, ".vcxproj") != 0) {
            continue;
        }
        const std::string fullPath = JoinPath(projectDir, fileName);
        const auto text = gs::FileSystem::ReadText(fullPath);
        if (!text) {
            continue;
        }
        const std::string openTag = "<GSSDK_DIR>";
        const std::string closeTag = "</GSSDK_DIR>";
        const std::size_t start = text->find(openTag);
        if (start == std::string::npos) {
            continue;
        }
        const std::size_t valueStart = start + openTag.size();
        const std::size_t finish = text->find(closeTag, valueStart);
        if (finish == std::string::npos) {
            error = "vcxproj 的 <GSSDK_DIR> 缺少闭合标签: " + fileName;
            return false;
        }
        std::string updated = text->substr(0, valueStart) + newValue + text->substr(finish);
        if (!gs::FileSystem::WriteText(fullPath, updated)) {
            error = "写入 vcxproj 失败: " + fileName;
            return false;
        }
        foundAny = true;
    }
    if (!foundAny) {
        error = "项目目录下没有找到含 <GSSDK_DIR> 的 .vcxproj";
        return false;
    }
    return true;
}

} // namespace

std::vector<SdkVersionInfo> SdkService::LoadRegistry(const std::string& sdkRepo) {
    std::vector<SdkVersionInfo> versions;
    const std::string registryPath = JoinPath(sdkRepo, "registry.json");
    if (!PathExists(registryPath)) {
        return versions;
    }
    const auto text = gs::FileSystem::ReadText(registryPath);
    if (!text) {
        return versions;
    }
    const nlohmann::json root = nlohmann::json::parse(*text, nullptr, false);
    if (root.is_discarded() || !root.is_object()) {
        GS_LOG_WARN("SDK registry.json 解析失败: {}", registryPath);
        return versions;
    }
    const auto it = root.find("versions");
    if (it == root.end() || !it->is_array()) {
        return versions;
    }
    for (const nlohmann::json& entry : *it) {
        if (!entry.is_object()) {
            continue;
        }
        SdkVersionInfo info;
        info.version = ReadJsonString(entry, "version");
        if (info.version.empty()) {
            continue;
        }
        info.engineCommit = ReadJsonString(entry, "engineCommit");
        info.engineBranch = ReadJsonString(entry, "engineBranch");
        info.buildDate = ReadJsonString(entry, "buildDate");
        info.toolset = ReadJsonString(entry, "toolset");
        if (const auto sizeIt = entry.find("sizeBytes");
            sizeIt != entry.end() && sizeIt->is_number_unsigned()) {
            info.sizeBytes = sizeIt->get<std::uint64_t>();
        } else if (sizeIt != entry.end() && sizeIt->is_number()) {
            info.sizeBytes = static_cast<std::uint64_t>(sizeIt->get<double>());
        }
        if (const auto dirtyIt = entry.find("dirty");
            dirtyIt != entry.end() && dirtyIt->is_boolean()) {
            info.dirty = dirtyIt->get<bool>();
        }
        if (const auto editorIt = entry.find("hasEditor");
            editorIt != entry.end() && editorIt->is_boolean()) {
            info.hasEditor = editorIt->get<bool>();
        }
        if (const auto cfgIt = entry.find("configurations");
            cfgIt != entry.end() && cfgIt->is_array()) {
            for (const nlohmann::json& cfg : *cfgIt) {
                if (cfg.is_string()) {
                    info.configurations.push_back(cfg.get<std::string>());
                }
            }
        }
        const std::string dir = JoinPath(sdkRepo, info.version);
        info.dirExists = IsDirectory(dir);
        info.snapshotValid = info.dirExists && IsRegularFile(JoinPath(dir, "sdk.json"));
        versions.push_back(std::move(info));
    }
    return versions;
}

bool SdkService::LoadSnapshotInfo(const std::string& sdkDir, SdkVersionInfo& out,
                                  std::string* error) {
    const std::string sdkJsonPath = JoinPath(sdkDir, "sdk.json");
    if (!PathExists(sdkJsonPath)) {
        if (error != nullptr) {
            *error = "缺少 sdk.json: " + sdkJsonPath;
        }
        return false;
    }
    const auto text = gs::FileSystem::ReadText(sdkJsonPath);
    if (!text) {
        if (error != nullptr) {
            *error = "无法读取 sdk.json: " + sdkJsonPath;
        }
        return false;
    }
    const nlohmann::json root = nlohmann::json::parse(*text, nullptr, false);
    if (root.is_discarded() || !root.is_object()) {
        if (error != nullptr) {
            *error = "sdk.json 解析失败: " + sdkJsonPath;
        }
        return false;
    }
    SdkVersionInfo info;
    info.version = ReadJsonString(root, "version");
    info.engineCommit = ReadJsonString(root, "engineCommit");
    info.engineBranch = ReadJsonString(root, "engineBranch");
    info.buildDate = ReadJsonString(root, "buildDate");
    info.toolset = ReadJsonString(root, "toolset");
    if (const auto dirtyIt = root.find("dirty"); dirtyIt != root.end() && dirtyIt->is_boolean()) {
        info.dirty = dirtyIt->get<bool>();
    }
    if (const auto editorIt = root.find("hasEditor");
        editorIt != root.end() && editorIt->is_boolean()) {
        info.hasEditor = editorIt->get<bool>();
    }
    if (const auto sizeIt = root.find("sizeBytes");
        sizeIt != root.end() && sizeIt->is_number_unsigned()) {
        info.sizeBytes = sizeIt->get<std::uint64_t>();
    }
    if (const auto cfgIt = root.find("configurations");
        cfgIt != root.end() && cfgIt->is_array()) {
        for (const nlohmann::json& cfg : *cfgIt) {
            if (cfg.is_string()) {
                info.configurations.push_back(cfg.get<std::string>());
            }
        }
    }
    info.dirExists = IsDirectory(sdkDir);
    info.snapshotValid = true;
    out = std::move(info);
    return true;
}

bool SdkService::LoadSnapshotFiles(const std::string& sdkDir,
                                   std::map<std::string, std::string>& files,
                                   std::string* error) {
    files.clear();
    const std::string sdkJsonPath = JoinPath(sdkDir, "sdk.json");
    const auto text = gs::FileSystem::ReadText(sdkJsonPath);
    if (!text) {
        if (error != nullptr) {
            *error = "无法读取 sdk.json: " + sdkJsonPath;
        }
        return false;
    }
    const nlohmann::json root = nlohmann::json::parse(*text, nullptr, false);
    if (root.is_discarded() || !root.is_object()) {
        if (error != nullptr) {
            *error = "sdk.json 解析失败: " + sdkJsonPath;
        }
        return false;
    }
    const auto filesIt = root.find("files");
    if (filesIt == root.end() || !filesIt->is_object()) {
        if (error != nullptr) {
            *error = "sdk.json 缺少 files 表: " + sdkJsonPath;
        }
        return false;
    }
    for (auto it = filesIt->begin(); it != filesIt->end(); ++it) {
        if (!it.value().is_string()) {
            continue;
        }
        std::string hash = it.value().get<std::string>();
        std::transform(hash.begin(), hash.end(), hash.begin(),
                       [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        files.emplace(it.key(), std::move(hash));
    }
    if (files.empty()) {
        if (error != nullptr) {
            *error = "sdk.json 的 files 表为空: " + sdkJsonPath;
        }
        return false;
    }
    return true;
}

SdkRef SdkService::ResolveRef(const std::string& projectDir, const std::string& sdkRef,
                              const std::string& sdkRepo) {
    SdkRef result;
    result.ref = sdkRef;
    constexpr std::string_view kGsSdkPrefix = "gs-sdk://";
    constexpr std::string_view kLocalRef = "local://engine-sdk";
    if (sdkRef.starts_with(kGsSdkPrefix)) {
        const std::string version = sdkRef.substr(kGsSdkPrefix.size());
        result.version = version;
        if (!IsSafeVersionName(version)) {
            result.error = "非法的 SDK 版本号: " + version;
            return result;
        }
        result.dir = JoinPath(sdkRepo, version);
        if (!IsDirectory(result.dir)) {
            result.error = "SDK 版本 " + version + " 未找到（" + result.dir + "）";
            return result;
        }
        if (!IsRegularFile(JoinPath(result.dir, "sdk.json"))) {
            result.error = "SDK 快照不完整（缺少 sdk.json）: " + result.dir;
            return result;
        }
        result.ok = true;
        return result;
    }
    if (sdkRef == kLocalRef) {
        result.embedded = true;
        result.dir = JoinPath(projectDir, "engine-sdk");
        if (!IsDirectory(result.dir) || !IsRegularFile(JoinPath(result.dir, "sdk.json"))) {
            result.version = "embed";
            result.error = "项目缺少自带的 embed 快照: " + result.dir;
            return result;
        }
        SdkVersionInfo info;
        if (LoadSnapshotInfo(result.dir, info)) {
            result.version = info.version.empty() ? "embed" : info.version;
        } else {
            result.version = "embed";
        }
        result.ok = true;
        return result;
    }
    result.error = "无法识别的 SDK 引用: " + (sdkRef.empty() ? "(空)" : sdkRef);
    return result;
}

SdkVerifyResult SdkService::VerifySnapshot(const std::string& sdkDir,
                                           std::vector<std::string>* mismatchSamples) {
    SdkVerifyResult result;
    const std::string sdkJsonPath = JoinPath(sdkDir, "sdk.json");
    const auto text = gs::FileSystem::ReadText(sdkJsonPath);
    if (!text) {
        return result;
    }
    const nlohmann::json root = nlohmann::json::parse(*text, nullptr, false);
    if (root.is_discarded() || !root.is_object()) {
        return result;
    }
    const auto filesIt = root.find("files");
    if (filesIt == root.end() || !filesIt->is_object()) {
        return result;
    }
    for (auto it = filesIt->begin(); it != filesIt->end(); ++it) {
        const std::string relative = it.key();
        if (!it.value().is_string()) {
            continue;
        }
        const std::string expected = it.value().get<std::string>();
        result.total += 1;
        const std::string fullPath = JoinPath(sdkDir, relative);
        std::string actual;
        if (!IsRegularFile(fullPath) || !HashFile(fullPath, actual)) {
            result.missing += 1;
            if (mismatchSamples != nullptr && mismatchSamples->size() < 10) {
                mismatchSamples->push_back("缺失 " + relative);
            }
        } else {
            // sdk.json 的哈希统一小写；比较时忽略大小写。
            std::string lowered = actual;
            std::transform(lowered.begin(), lowered.end(), lowered.begin(),
                           [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
            std::string expectedLower = expected;
            std::transform(expectedLower.begin(), expectedLower.end(), expectedLower.begin(),
                           [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
            if (lowered == expectedLower) {
                result.matched += 1;
            } else {
                result.mismatched += 1;
                if (mismatchSamples != nullptr && mismatchSamples->size() < 10) {
                    mismatchSamples->push_back("哈希不符 " + relative);
                }
            }
        }
    }
    return result;
}

bool SdkService::DeleteVersion(const std::string& sdkRepo, const std::string& version,
                               std::string& error) {
    if (!IsSafeVersionName(version)) {
        error = "非法的版本号: " + version;
        return false;
    }
    const std::string repo = NormalizePath(sdkRepo);
    const std::string target = JoinPath(repo, version);
    if (!IsDirectory(target)) {
        error = "版本目录不存在: " + target;
        return false;
    }
    ClearReadOnlyRecursive(target);
    if (!RemoveAll(target)) {
        error = "删除版本目录失败（可能被占用）: " + target;
        return false;
    }
    // 更新 registry.json（保留原文件其它字段，仅移除该版本条目）
    const std::string registryPath = JoinPath(repo, "registry.json");
    if (PathExists(registryPath)) {
        if (const auto text = gs::FileSystem::ReadText(registryPath)) {
            nlohmann::json root = nlohmann::json::parse(*text, nullptr, false);
            if (!root.is_discarded() && root.is_object() && root.contains("versions") &&
                root["versions"].is_array()) {
                nlohmann::json kept = nlohmann::json::array();
                for (const nlohmann::json& entry : root["versions"]) {
                    if (entry.is_object() && ReadJsonString(entry, "version") == version) {
                        continue;
                    }
                    kept.push_back(entry);
                }
                root["versions"] = std::move(kept);
                (void)gs::FileSystem::WriteText(registryPath, root.dump(2));
            }
        }
    }
    GS_LOG_INFO("SDK 服务: 已删除版本 {}（{}）", version, target);
    return true;
}

bool SdkService::EmbedProject(const std::string& projectDir, const ManagerSettings& settings,
                              std::string& output) {
    const std::string dir = NormalizePath(projectDir);
    const std::string projectJsonPath = JoinPath(dir, "project.json");
    if (!IsRegularFile(projectJsonPath)) {
        output = "项目缺少 project.json: " + projectJsonPath;
        return false;
    }
    const auto projectText = gs::FileSystem::ReadText(projectJsonPath);
    if (!projectText) {
        output = "无法读取 project.json";
        return false;
    }
    const nlohmann::json root = nlohmann::json::parse(*projectText, nullptr, false);
    if (root.is_discarded() || !root.is_object()) {
        output = "project.json 解析失败";
        return false;
    }
    const std::string sdkRef = ReadJsonString(root, "sdk");
    const SdkRef resolved = ResolveRef(dir, sdkRef, settings.sdkRepo);
    if (!resolved.ok) {
        output = "无法锁定：" + resolved.error;
        return false;
    }
    if (resolved.embedded) {
        output = "项目已锁定到本地 embed 快照，无需重复锁定";
        return false;
    }
    const std::string dest = JoinPath(dir, "engine-sdk");
    if (PathExists(dest)) {
        output = "目标已存在: " + dest + "（请先确认是否已是 embed 项目）";
        return false;
    }
    const std::uintmax_t sourceBytes = DirectorySize(resolved.dir);
    GS_LOG_INFO("SDK 服务: 开始锁定项目到 embed: {} -> {}（约 {} MB）", resolved.dir, dest,
                sourceBytes / (1024 * 1024));
    if (!CopyTree(resolved.dir, dest)) {
        (void)RemoveAll(dest);
        output = "复制快照失败（磁盘空间/权限？）: " + resolved.dir;
        return false;
    }
    if (!MarkTreeReadOnly(dest)) {
        GS_LOG_WARN("SDK 服务: 部分 embed 文件未能设置只读属性（不影响使用）");
    }

    bool jsonOk = false;
    const std::string updatedJson = RewriteJsonSdkField(*projectText, "local://engine-sdk", jsonOk);
    if (!jsonOk || !gs::FileSystem::WriteText(projectJsonPath, updatedJson)) {
        ClearReadOnlyRecursive(dest);
        (void)RemoveAll(dest);
        output = "改写 project.json 失败，已回滚复制目录";
        return false;
    }
    std::string vcxError;
    if (!RewriteVcxprojSdkDir(dir, "$(ProjectDir)engine-sdk\\", vcxError)) {
        (void)gs::FileSystem::WriteText(projectJsonPath, *projectText);
        ClearReadOnlyRecursive(dest);
        (void)RemoveAll(dest);
        output = "改写 vcxproj GSSDK_DIR 失败，已回滚: " + vcxError;
        return false;
    }
    output = "已锁定到项目: " + dir + "/engine-sdk（版本 " + resolved.version + "，" +
             std::to_string(sourceBytes / (1024 * 1024)) +
             " MB，文件只读）；project.json → local://engine-sdk；vcxproj GSSDK_DIR → "
             "$(ProjectDir)engine-sdk\\";
    GS_LOG_INFO("SDK 服务: {}", output);
    return true;
}

bool SdkService::RunScript(const std::string& scriptPath, const std::vector<std::string>& args,
                           const std::function<void(const std::string&)>& onLine, int* exitCode) {
    if (!IsRegularFile(scriptPath)) {
        if (onLine) {
            onLine("脚本不存在: " + scriptPath);
        }
        if (exitCode != nullptr) {
            *exitCode = -1;
        }
        return false;
    }
    const std::wstring commandLine = BuildPowerShellCommandLine(scriptPath, args);
    // 工作目录取脚本所在目录的上级（引擎根/工具目录）无关紧要，统一用脚本目录。
    const std::string scriptDir = NormalizePath(scriptPath).substr(
        0, NormalizePath(scriptPath).find_last_of('/'));
    GS_LOG_INFO("执行脚本: {}（cwd={}）", scriptPath, scriptDir);
    GS_LOG_INFO("脚本命令行: {}", WideToUtf8(commandLine));
    const bool started = RunProcessStreaming(commandLine, scriptDir, onLine, exitCode);
    GS_LOG_INFO("脚本结束: {} started={} exitCode={}", scriptPath, started,
                exitCode != nullptr ? *exitCode : -999);
    return started;
}

bool SdkService::Publish(const ManagerSettings& settings, bool allowDirty, bool skipBuild,
                         const std::function<void(const std::string&)>& onLine, int* exitCode) {
    const std::string script = JoinPath(settings.engineDir, "tools/export_sdk.ps1");
    std::vector<std::string> args = {"-EngineDir", settings.engineDir,
                                     "-SdkRepo",  settings.sdkRepo,
                                     "-Builder",  "auto"};
    if (allowDirty) {
        args.push_back("-AllowDirty");
    }
    if (skipBuild) {
        args.push_back("-SkipBuild");
    }
    GS_LOG_INFO("SDK 服务: 发布请求 engine={} sdkRepo={} allowDirty={} skipBuild={}",
                settings.engineDir, settings.sdkRepo, allowDirty, skipBuild);
    const bool started = RunScript(script, args, onLine, exitCode);
    if (!started) {
        GS_LOG_ERROR("SDK 服务: 发布脚本启动失败: {}", script);
        return false;
    }
    GS_LOG_INFO("SDK 服务: 发布脚本结束 exitCode={}", exitCode != nullptr ? *exitCode : -999);
    return exitCode != nullptr && *exitCode == 0;
}

bool SdkService::RunCommand(const std::string& commandLine, const std::string& workingDir,
                            const std::function<void(const std::string&)>& onLine, int* exitCode) {
    return RunProcessStreaming(Utf8ToWide(commandLine), workingDir, onLine, exitCode);
}

} // namespace gs::manager
