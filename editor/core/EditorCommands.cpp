#include "editor/core/EditorCommands.h"

#include <format>
#include <string>
#include <vector>

#include "app/EngineContext.h"
#include "core/Log.h"
#include "editor/core/EditorActions.h"
#include "editor/core/EditorContext.h"
#include "foundation/Console.h"
#include "framework/Scene.h"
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
                             NewScene(ctx);
                             out.Print("已新建空场景");
                         });

    ctx.console.Register("edit.reload", "edit.reload   重新加载当前场景文件",
                         [&ctx](Console& out, const std::vector<std::string>&) {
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

    ctx.console.Register("step", "step   单步推进一帧（仅暂停时有效，1/60 秒）",
                         [&ctx](Console& out, const std::vector<std::string>&) {
                             if (!ctx.play.CanStep()) {
                                 out.Print("先暂停才能单步");
                                 return;
                             }
                             PlayStep(ctx);
                             out.Print("单步推进 1/60 秒");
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

    ctx.console.Register("quit", "quit   退出编辑器",
                         [&ctx](Console& out, const std::vector<std::string>&) {
                             out.Print("正在退出…");
                             ctx.engine.window.RequestClose();
                         });
}

} // namespace gs::editor
