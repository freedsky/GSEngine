#include "editor/core/EditorCommands.h"

#include <cmath>
#include <format>
#include <sstream>
#include <string>
#include <vector>

#include "app/EngineContext.h"
#include "core/Log.h"
#include "editor/core/EditorActions.h"
#include "editor/core/EditorContext.h"
#include "foundation/Console.h"
#include "framework/Scene.h"
#include "physics/PhysicsSettings.h"
#include "platform/Window.h"

namespace gs::editor {
namespace {

std::string JoinArgsFrom(const std::vector<std::string>& args, std::size_t start) {
    std::string joined;
    for (std::size_t i = start; i < args.size(); ++i) {
        if (!joined.empty()) {
            joined.push_back(' ');
        }
        joined += args[i];
    }
    return joined;
}

const char* PlayStateText(const EditorContext& ctx) {
    if (ctx.play.IsPlaying()) {
        return "播放中";
    }
    if (ctx.play.IsPaused()) {
        return "已暂停";
    }
    return "编辑";
}

} // namespace

void RegisterEditorCommands(EditorContext& ctx) {
    // ---- 文件 / 场景 ----
    ctx.console.Register(
        "edit.open", "edit.open <path>   打开场景（相对 assets/ 的路径或绝对路径）",
        [&ctx](Console& out, const std::vector<std::string>& args) {
            if (!ctx.IsEditable()) {
                out.Print("播放中不能打开场景，请先停止播放");
                return;
            }
            if (args.empty()) {
                out.Print("用法: edit.open <path>（例如 edit.open scenes/demo.scene）");
                return;
            }
            if (OpenScene(ctx, args[0])) {
                out.Print(std::format("已打开场景: {}（{} 个实体）", ctx.files.Path(),
                                      ctx.scene != nullptr ? ctx.scene->EntityCount() : 0));
            } else {
                out.Print(std::format("打开失败（当前场景保持不变）: {}", args[0]));
            }
        });

    ctx.console.Register("edit.new", "edit.new   新建空场景（清空选中与撤销栈）",
                         [&ctx](Console& out, const std::vector<std::string>&) {
                             if (!ctx.IsEditable()) {
                                 out.Print("播放中不能新建场景，请先停止播放");
                                 return;
                             }
                             NewScene(ctx);
                             out.Print("已新建空场景");
                         });

    ctx.console.Register("edit.reload", "edit.reload   重新加载当前场景文件",
                         [&ctx](Console& out, const std::vector<std::string>&) {
                             if (!ctx.IsEditable()) {
                                 out.Print("播放中不能重载场景，请先停止播放");
                                 return;
                             }
                             if (ReloadScene(ctx)) {
                                 out.Print(std::format("已重新加载: {}（{} 个实体）",
                                                       ctx.files.Path(),
                                                       ctx.scene != nullptr
                                                           ? ctx.scene->EntityCount()
                                                           : 0));
                             } else {
                                 out.Print("重新加载失败（当前场景保持不变）");
                             }
                         });

    ctx.console.Register("edit.save", "edit.save   保存到当前场景路径（Ctrl+S）",
                         [&ctx](Console& out, const std::vector<std::string>&) {
                             if (!ctx.IsEditable()) {
                                 out.Print("播放中不能保存场景，请先停止播放");
                                 return;
                             }
                             if (!ctx.files.HasPath()) {
                                 out.Print("当前场景没有文件路径，请使用 edit.saveas <path>");
                                 return;
                             }
                             if (SaveScene(ctx)) {
                                 out.Print(std::format("已保存: {}（{} 个实体）", ctx.files.Path(),
                                                       ctx.scene != nullptr
                                                           ? ctx.scene->EntityCount()
                                                           : 0));
                             } else {
                                 out.Print("保存失败（详见日志），当前场景与存档点保持不变");
                             }
                         });

    ctx.console.Register(
        "edit.saveas", "edit.saveas <path>   另存为（纯文件名存到 scenes/，自动补 .scene）",
        [&ctx](Console& out, const std::vector<std::string>& args) {
            if (!ctx.IsEditable()) {
                out.Print("播放中不能另存为，请先停止播放");
                return;
            }
            if (args.empty()) {
                out.Print("用法: edit.saveas <文件名或路径>（例如 edit.saveas test_m3）");
                return;
            }
            if (SaveSceneAs(ctx, args[0])) {
                out.Print(std::format("已另存为: {}（{} 个实体）", ctx.files.Path(),
                                      ctx.scene != nullptr ? ctx.scene->EntityCount() : 0));
            } else {
                out.Print(std::format("另存为失败（当前路径保持不变）: {}", args[0]));
            }
        });

    ctx.console.Register(
        "scene", "scene   显示当前场景路径、实体数、修改与播放状态",
        [&ctx](Console& out, const std::vector<std::string>&) {
            const std::string path =
                ctx.files.HasPath() ? ctx.files.Path() : std::string{"(未保存的空场景)"};
            const std::size_t count =
                (ctx.scene != nullptr) ? static_cast<std::size_t>(ctx.scene->EntityCount()) : 0;
            out.Print(std::format("场景: {} | 实体 {} 个 | {} | 状态 {} | 撤销栈 {} 重做栈 {}",
                                  path, count, ctx.IsDirty() ? "已修改 *" : "未修改",
                                  PlayStateText(ctx), ctx.undo.UndoDepth(), ctx.undo.RedoDepth()));
        });

    // ---- 撤销 / 重做 ----
    ctx.console.Register("edit.undo", "edit.undo   撤销（Ctrl+Z）",
                         [&ctx](Console& out, const std::vector<std::string>&) {
                             if (UndoAction(ctx)) {
                                 out.Print(std::format("已撤销（撤销栈剩 {}，重做栈 {}）",
                                                       ctx.undo.UndoDepth(), ctx.undo.RedoDepth()));
                             } else {
                                 out.Print("没有可撤销的操作（或当前正在播放）");
                             }
                         });

    ctx.console.Register("edit.redo", "edit.redo   重做（Ctrl+Y）",
                         [&ctx](Console& out, const std::vector<std::string>&) {
                             if (RedoAction(ctx)) {
                                 out.Print(std::format("已重做（撤销栈 {}，重做栈剩 {}）",
                                                       ctx.undo.UndoDepth(), ctx.undo.RedoDepth()));
                             } else {
                                 out.Print("没有可重做的操作（或当前正在播放）");
                             }
                         });

    // ---- 实体（全部经撤销栈）----
    ctx.console.Register(
        "edit.create", "edit.create [empty|sprite]   创建实体（空实体 / 带 SpriteRenderer 的 2D 对象）",
        [&ctx](Console& out, const std::vector<std::string>& args) {
            const bool wantSprite = !args.empty() && args[0] == "sprite";
            const EntityId id = wantSprite ? CreateSpriteEntity(ctx) : CreateEmptyEntity(ctx);
            if (id.IsNull()) {
                out.Print("创建失败（当前正在播放）");
                return;
            }
            const Entity* entity = ctx.scene->Find(id);
            out.Print(std::format("已创建 '{}'（#{}，order {}）",
                                  entity != nullptr ? entity->name : "?",
                                  entity != nullptr ? entity->id.index : 0,
                                  entity != nullptr ? entity->order : 0));
        });

    ctx.console.Register("edit.delete", "edit.delete   删除选中实体",
                         [&ctx](Console& out, const std::vector<std::string>&) {
                             if (!ctx.selection.HasSelection()) {
                                 out.Print("没有选中实体");
                                 return;
                             }
                             if (DeleteEntity(ctx, ctx.selection.Primary())) {
                                 out.Print("已删除选中实体");
                             } else {
                                 out.Print("删除失败（实体不存在或当前正在播放）");
                             }
                         });

    ctx.console.Register("edit.dup", "edit.dup   复制选中实体（生成 副本）",
                         [&ctx](Console& out, const std::vector<std::string>&) {
                             if (!ctx.selection.HasSelection()) {
                                 out.Print("没有选中实体");
                                 return;
                             }
                             const EntityId id = DuplicateEntity(ctx, ctx.selection.Primary());
                             if (id.IsNull()) {
                                 out.Print("复制失败（当前正在播放）");
                                 return;
                             }
                             const Entity* entity = ctx.scene->Find(id);
                             out.Print(std::format("已复制为 '{}'（#{}）",
                                                   entity != nullptr ? entity->name : "?",
                                                   entity != nullptr ? entity->id.index : 0));
                         });

    ctx.console.Register("edit.rename", "edit.rename <name>   重命名选中实体",
                         [&ctx](Console& out, const std::vector<std::string>& args) {
                             if (!ctx.selection.HasSelection()) {
                                 out.Print("没有选中实体");
                                 return;
                             }
                             if (args.empty()) {
                                 out.Print("用法: edit.rename <新名字>");
                                 return;
                             }
                             const std::string newName = JoinArgsFrom(args, 0);
                             if (RenameEntity(ctx, ctx.selection.Primary(), newName)) {
                                 out.Print(std::format("已重命名为 '{}'", newName));
                             } else {
                                 out.Print("重命名失败（名字未变、实体不存在或当前正在播放）");
                             }
                         });

    ctx.console.Register("edit.select", "edit.select <name>   按名字选中实体",
                         [&ctx](Console& out, const std::vector<std::string>& args) {
                             if (args.empty()) {
                                 out.Print("用法: edit.select <实体名>");
                                 return;
                             }
                             const std::string name = JoinArgsFrom(args, 0);
                             if (Entity* entity = ctx.scene->FindByName(name); entity != nullptr) {
                                 ctx.selection.Select(entity->id);
                                 out.Print(std::format("已选中 '{}'（#{}，order {}）", name,
                                                       entity->id.index, entity->order));
                             } else {
                                 out.Print(std::format("找不到实体: {}", name));
                             }
                         });

    // ---- 播放 ----
    ctx.console.Register("play", "play   进入播放（保存场景快照并清空选中）",
                         [&ctx](Console& out, const std::vector<std::string>&) {
                             if (PlayStart(ctx)) {
                                 out.Print("开始播放（快照已保存，编辑已锁定）");
                             } else {
                                 out.Print("无法开始播放（已在播放中）");
                             }
                         });

    ctx.console.Register("pause", "pause   暂停播放（保持当前画面）",
                         [&ctx](Console& out, const std::vector<std::string>&) {
                             PlayPause(ctx);
                             out.Print(ctx.play.IsPaused() ? "已暂停" : "当前不在播放状态");
                         });

    ctx.console.Register("resume", "resume   从暂停继续播放",
                         [&ctx](Console& out, const std::vector<std::string>&) {
                             PlayResume(ctx);
                             out.Print(ctx.play.IsPlaying() ? "继续播放" : "当前没有暂停");
                         });

    ctx.console.Register("step", "step   单步推进一帧（仅暂停时有效，步长取固定步长配置）",
                         [&ctx](Console& out, const std::vector<std::string>&) {
                             if (!ctx.play.CanStep()) {
                                 out.Print("先暂停才能单步");
                                 return;
                             }
                             PlayStep(ctx);
                             out.Print(std::format("单步推进 {:.5f} 秒", ctx.engine.fixedDt));
                         });

    ctx.console.Register("stop", "stop   停止播放并还原到进入播放前的快照",
                         [&ctx](Console& out, const std::vector<std::string>&) {
                             if (ctx.play.State() == PlayState::Stopped) {
                                 out.Print("当前不在播放状态");
                                 return;
                             }
                             if (PlayStop(ctx)) {
                                 out.Print("已停止并还原场景（选中与撤销栈已清空）");
                             } else {
                                 out.Print("停止失败：快照无法还原，场景与播放状态保持不变");
                             }
                         });

    // ---- 物理（M9.7）----
    ctx.console.Register(
        "physics.dump", "physics.dump   打印实体 → 物理体对账表（绑定/角色/未绑定）",
        [&ctx](Console& out, const std::vector<std::string>&) {
            if (ctx.scene == nullptr ||
                (ctx.physicsSystem2D == nullptr && ctx.physicsSystem3D == nullptr)) {
                out.Print("physics.dump: 当前没有运行中的物理系统（请先 play 进入播放）");
                return;
            }
            std::string table;
            if (ctx.physicsSystem2D != nullptr) {
                table += ctx.physicsSystem2D->DumpBindings(*ctx.scene);
            }
            if (ctx.physicsSystem3D != nullptr) {
                table += ctx.physicsSystem3D->DumpBindings(*ctx.scene);
            }
            std::istringstream lines(table);
            std::string line;
            while (std::getline(lines, line)) {
                if (line.empty()) {
                    continue;
                }
                out.Print(line);
                GS_LOG_INFO("physics.dump: {}", line);
            }
        });

    ctx.console.Register(
        "physics.toggle", "physics.toggle   切换物理碰撞体线框显示",
        [&ctx](Console& out, const std::vector<std::string>&) {
            const bool visible = TogglePhysicsWireframe(ctx);
            out.Print(std::format("物理线框: {}", visible ? "显示" : "隐藏"));
        });

    ctx.console.Register(
        "physics.gravity",
        "physics.gravity [x,y,z]   查看或设置重力（3D 按 m/s²；2D 自动换算为 px/s² 且 Y 取反）",
        [&ctx](Console& out, const std::vector<std::string>& args) {
            if (args.empty()) {
                if (ctx.physicsSystem3D != nullptr) {
                    const glm::vec3 g = ctx.physicsSystem3D->Gravity();
                    out.Print(std::format("当前 3D gravity = ({:.2f}, {:.2f}, {:.2f}) m/s^2",
                                          g.x, g.y, g.z));
                }
                if (ctx.physicsSystem2D != nullptr) {
                    const glm::vec2 g = ctx.physicsSystem2D->Gravity();
                    out.Print(std::format("当前 2D gravity = ({:.2f}, {:.2f}) px/s^2", g.x,
                                          g.y));
                }
                if (ctx.physicsSystem2D == nullptr && ctx.physicsSystem3D == nullptr) {
                    out.Print("physics.gravity: 当前没有运行中的物理系统（请先 play 进入播放）");
                }
                return;
            }
            if (ctx.physicsSystem2D == nullptr && ctx.physicsSystem3D == nullptr) {
                out.Print("physics.gravity: 当前没有运行中的物理系统（请先 play 进入播放）");
                return;
            }
            std::string joined = JoinArgsFrom(args, 0);
            for (char& c : joined) {
                if (c == ',') {
                    c = ' ';
                }
            }
            std::istringstream input(joined);
            double x = 0.0;
            double y = 0.0;
            double z = 0.0;
            std::string extra;
            if (!(input >> x >> y >> z) || (input >> extra) || !std::isfinite(x) ||
                !std::isfinite(y) || !std::isfinite(z)) {
                out.Print("用法: physics.gravity x,y,z（三个有限数值，例如 physics.gravity 0,-9.8,0）");
                return;
            }
            const glm::vec3 g3{static_cast<float>(x), static_cast<float>(y),
                               static_cast<float>(z)};
            const glm::vec2 g2 = PhysicsGravity2DFrom3D(g3);
            bool applied = false;
            if (ctx.physicsSystem3D != nullptr) {
                applied = ctx.physicsSystem3D->SetGravity(g3) || applied;
            }
            if (ctx.physicsSystem2D != nullptr) {
                applied = ctx.physicsSystem2D->SetGravity(g2) || applied;
            }
            if (!applied) {
                out.Print("physics.gravity: 重力设置失败（含非有限值或世界不可用）");
                return;
            }
            const std::string message = std::format(
                "physics.gravity: 3D=({:.2f}, {:.2f}, {:.2f}) m/s^2；2D=({:.2f}, {:.2f}) px/s^2"
                "（2D Y 向下，自动按 -y×{} 换算）",
                g3.x, g3.y, g3.z, g2.x, g2.y, kPixelsPerMeter);
            out.Print(message);
            GS_LOG_INFO("{}", message);
        });

    ctx.console.Register("quit", "quit   退出编辑器",
                         [&ctx](Console& out, const std::vector<std::string>&) {
                             out.Print("正在退出…");
                             ctx.engine.window.RequestClose();
                         });
}

} // namespace gs::editor
