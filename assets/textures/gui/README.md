# 默认 UI 主题纹理（assets/textures/gui/）

本目录是一套**中性、可染色**的九宫格 UI 主题资产，供通用 UI 系统的 `UIImage`
（`sliced=true`）和 `UIRoot.defaultTexture` 使用。引擎 `src/framework/gui/` 不硬编码
任何资源路径：缺纹理时回退纯色块，空项目也能直接运行。

| 文件 | 尺寸 | 九宫格 border（左/上/右/下） | 用途 |
| --- | --- | --- | --- |
| `panel9.png` | 64×64 | 16 / 16 / 16 / 16 | 面板、HUD 底板（白色可染色） |
| `button9.png` | 64×64 | 16 / 16 / 16 / 16 | 按钮底图（白色 + 细描边，可染色） |
| `slider9.png` | 32×32 | 8 / 8 / 8 / 8 | 滑条轨道（圆角胶囊，白色可染色） |

## 来源与授权

- 全部为程序化绘制的原创图形（圆角矩形 + 细描边），不含任何第三方素材；
  以 CC0 / 公有领域方式随工程使用与分发。
- 生成脚本：`tools/gen_ui_theme.py`（Pillow 4× 超采样，确定性输出）。
- `panel9.png` 为 M1 阶段已有的 64×64 白色圆角面板，保持兼容；其余两张由脚本生成。

## 使用建议

- `UIImage` 勾选「九宫格」，border 填上表对应数值；用 `UIImage.color` /
  `UIInteractive` 状态色染色，不要直接为每种状态复制贴图。
- 画布需要统一缺省外观时，把 `panel9.png` 等路径填入 `UIRoot.defaultTexture`：
  本画布下没有单独绑定纹理的 `UIImage` 会回退使用该纹理（仍按自身九宫格/颜色绘制）。
- 路径相对 `assets/`，例如 `textures/gui/panel9.png`。
