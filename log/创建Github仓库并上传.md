# 会话日志：创建 Github 仓库并上传

> **后续变更（2026-12-20）**：`GSEngineShell` 宿主已从解决方案移除（工程文件与 `shell/` 保留在磁盘，不再构建）。
> 下文「F5 可运行 GSEngineShell」为当时的历史状态；当前 F5 启动项应为 `GSEngineEditor`。

> 本文件由 AI 助手在本次会话中生成，供后续开发者查阅，方便迭代。
> 记录的是一个仓库从「本地工程」到「首次推送 GitHub」的完整交接信息。

---

## 一、本次操作概要

| 项目 | 内容 |
| --- | --- |
| 操作时间 | 2026-12-18 16:02 (GMT+8) |
| 操作类型 | 首次创建远端仓库并推送 |
| 本次提交日志 | 引擎基础底座v1.0 |
| 远端仓库 | https://github.com/freedsky/GSEngine |
| 仓库可见性 | Public（公开） |
| 远端默认分支 | main |
| 授权账号 | freedsky（GitHub 登录账号） |
| 授权方式 | GitHub 官方设备码授权（device flow），令牌仅 `repo` 权限 |

> ⚠️ **账号说明**：需求中提供的账号为 `748962451s` / 邮箱 `748962451@qq.com`，
> 但浏览器实际登录并完成授权的 GitHub 账号是 **freedsky**。
> 令牌只能在其所属账号下建仓，因此仓库创建在 `freedsky` 名下。
> 如需迁移到 `748962451s` 账号，需由该账号重新授权后再迁移仓库所有权。

---

## 二、什么该 Push / 什么不该 Push（重点）

本项目是 Visual Studio C++ 游戏引擎工程，推送策略如下。

### ✅ 应该 Push（必须入库）

- `src/` — 引擎源码（`*.h` / `*.cpp`，核心、app、assets、foundation、platform、renderer 等）
- `shell/` — 宿主程序源码与入口
- `third_party/` — 第三方头文件与库
  - **特别注意**：`third_party/bin/SDL3.dll`、`third_party/lib/x64/SDL3.lib` 是**故意入库**的二进制。
    不入库的话，换一台机器无法编译。这是本项目能"开箱即编译"的关键，切勿误删。
- `assets/` — 资源文件（shaders、文字图集、字体、data json、贴图）
- `*.vcxproj` / `*.vcxproj.filters` / `*.slnx` — 工程与解决方案文件
- `README.md` — 项目说明
- `.gitignore` — 忽略规则（本次已更新，见第四节）
- `log/` — 团队协作日志（本目录，**特意放行入库**，供后续迭代查阅）

### ❌ 不应该 Push（已由 .gitignore 排除）

- `x64/` / `Win32/` — 编译输出目录（`.obj` / `.pdb` / `.tlog` / `.idb` 等）
- `.vs/` — Visual Studio 用户设置目录
- `*.vcxproj.user` — 本机相关的用户配置（含本地调试路径，因人而异）
- `*.suo` / `*.sdf` / `*.VC.db` 等 IDE 缓存
- `*.exe` / `*.lib` / `*.pdb` / `*.obj` 等编译产物（**例外**：`third_party` 下的第三方库，见上）
- `*.log` — 运行产生的日志（**例外**：`log/` 目录下的协作日志，见第四节）
- `framebuffer.tga` / `screenshot_*.png` — 运行时截图
- `assets/saves/` — 运行时存档
- `build_check*/` / `downloads/` — 临时探针与下载暂存区
- 系统文件：`Thumbs.db` / `desktop.ini` / `.DS_Store`

---

## 三、本次提交包含的内容

- 提交信息：`引擎基础底座v1.0`
- 包含截至 2026-12-18 的全部本地提交历史（命名空间 `eva` → `gs` 重构、宏前缀统一、shell 宿主、SDL3 入库、IntDir 分离等）
- 本次会话对 `.gitignore` 的新增改动（见第四节）
- 本交接日志文件

---

## 四、本次对 .gitignore 的改动

原规则中有 `*.log`，会连带忽略 `log/` 目录下的协作日志，导致本文件无法入库。
已在 `*.log` 之后追加例外规则，放行 `log/` 目录：

```gitignore
*.log
# 例外：log/ 目录下的是团队协作日志，需要入库、供后续开发者查阅
!log/
!log/*.log
```

> 后续开发者注意：若新增日志放在 `log/` 目录，可正常入库；放在其他目录的 `.log` 仍会被忽略。

---

## 五、后续开发者注意事项

1. **分支**：远端默认分支为 `main`。本地若显示 `master`，push 前请统一为 `main`：
   `git branch -M main`
2. **编译环境**：使用 Visual Studio 打开 `GSEngine.slnx`，直接 F5 可运行 `GSEngineShell` 宿主。
3. **第三方库**：`third_party/bin` 与 `third_party/lib/x64` 下的 SDL3 二进制是编译必需项，clone 后应完整保留。
4. **拉取代码**：
   `git clone https://github.com/freedsky/GSEngine.git`
5. **推送规范**：编译产物、IDE 配置、本机 `.user` 文件不要提交；新增第三方依赖二进制时，需在 `.gitignore` 中显式放行。
6. **认证**：后续 push 需使用 GitHub PAT（Personal Access Token），账号密码已无法用于 HTTPS 推送。

---

_—— 本日志随代码一同入库，愿后来者行路有灯。_
