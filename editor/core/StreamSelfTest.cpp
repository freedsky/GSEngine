#include "editor/core/StreamSelfTest.h"

#include <algorithm>
#include <charconv>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

#include <glm/glm.hpp>

#include "core/Log.h"
#include "foundation/World/CellIO.h"
#include "foundation/World/CellPackage.h"
#include "foundation/World/StreamScheduler.h"
#include "foundation/World/WorldIndex.h"
#include "foundation/World/WorldLayout.h"
#include "framework/Components.h"
#include "framework/Entity.h"
#include "framework/Scene.h"
#include "framework/SceneSerializer.h"
#include "framework/World/WorldHost.h"
#include "platform/FileSystem.h"

namespace gs::editor {
namespace {

int g_SinkErrors = 0;
int g_SinkWarns = 0;

void SelfTestSink(void* /*user*/, LogLevel level, std::string_view /*message*/) {
    if (level == LogLevel::Error || level == LogLevel::Fatal) {
        ++g_SinkErrors;
    } else if (level == LogLevel::Warn) {
        ++g_SinkWarns;
    }
}

struct TestContext {
    int checks = 0;
    int failures = 0;

    void Check(bool ok, const char* what, int line) {
        ++checks;
        if (!ok) {
            ++failures;
            std::printf("[StreamSelfTest] FAIL (line %d): %s\n", line, what);
        }
    }
};

#define WT_CHECK(ctx, ...) (ctx).Check(static_cast<bool>(__VA_ARGS__), #__VA_ARGS__, __LINE__)

// ---- 公共辅助 ----------------------------------------------------------------

WorldIndex MakeGridIndex(int x0, int x1, int y0, int y1, const char* name = "stream_selftest") {
    WorldIndex index;
    index.name = name;
    for (int y = y0; y <= y1; ++y) {
        for (int x = x0; x <= x1; ++x) {
            index.cells.push_back(MakeWorldCellEntry(CellCoord{x, y}));
        }
    }
    return index;
}

int StateCount(const StreamScheduler& sched, CellState state) {
    return sched.Stats().stateCounts[static_cast<int>(state)];
}

CellPackage MakeDummyPackage(const CellCoord& coord) {
    CellPackage package;
    package.coord = coord;
    package.boundsMin = CellMinXZ(coord);
    package.boundsMax = CellMaxXZ(coord);
    return package;
}

// 模拟宿主：即时 IO（下一帧回传结果）+ 按预算挂载/卸载，用于纯调度器轨迹与预算测试。
struct SimHost {
    StreamScheduler& sched;
    int cellEntities = 1;
    int cellGpu = 0;

    void Step(const glm::vec3& anchor, float dt) {
        // 先回传上一帧 Update 提交的 IO 请求（即时完成）。
        const std::vector<CellCoord> submits = sched.SubmitQueue(); // 拷贝：Update 会重建队列
        for (const CellCoord& coord : submits) {
            if (sched.StateOf(coord) == CellState::IoInFlight) {
                sched.PushIoResult(coord, true, MakeDummyPackage(coord));
            }
        }
        sched.Update(anchor, dt);
        // 预算内挂载 MountQueue（按距离序）。
        const std::vector<CellCoord> mountable = sched.MountQueue(); // 拷贝
        for (const CellCoord& coord : mountable) {
            if (sched.StateOf(coord) != CellState::Decoded) {
                continue;
            }
            if (!sched.TryConsumeMountBudget(cellEntities, cellGpu)) {
                break;
            }
            if (!sched.BeginMount(coord)) {
                continue;
            }
            sched.NotifyMounted(coord);
        }
        // 卸载立即确认。
        const std::vector<CellCoord> unmounts = sched.UnmountQueue(); // 拷贝
        for (const CellCoord& coord : unmounts) {
            if (sched.StateOf(coord) == CellState::Unloading) {
                sched.NotifyUnmounted(coord);
            }
        }
    }

    void Run(const glm::vec3& anchor, float dt, int frames) {
        for (int i = 0; i < frames; ++i) {
            Step(anchor, dt);
        }
    }
};

float SnapshotTimer(const StreamScheduler& sched, const CellCoord& coord) {
    for (const CellStatus& status : sched.SnapshotCells()) {
        if (status.coord == coord) {
            return status.unloadTimer;
        }
    }
    return -1.0f;
}

// ---- StreamScheduler：直线穿越 / 抖动 / 瞬移 ---------------------------------

void TestSchedulerStraightTraverse(TestContext& t) {
    const WorldIndex world = MakeGridIndex(0, 11, 0, 2);
    StreamConfig cfg;
    cfg.loadRadius = 3;
    cfg.unloadRadius = 4;
    cfg.unloadDelaySec = 0.5f;
    cfg.retryDelaySec = 0.5f;
    cfg.budget = StreamBudget{256, 64, 64};
    StreamScheduler sched(cfg);
    sched.SetWorld(world);
    SimHost sim{sched};

    const int frames = 600;
    const float dt = 1.0f / 60.0f;
    bool targetRingOk = true;
    for (int frame = 0; frame < frames; ++frame) {
        const float alpha = static_cast<float>(frame) / static_cast<float>(frames - 1);
        const glm::vec3 anchor{8.0f + 112.0f * alpha, 0.0f, 8.0f};
        sim.Step(anchor, dt);
        const CellCoord anchorCell = WorldToCell(anchor.x, anchor.z);
        for (const CellStatus& status : sched.SnapshotCells()) {
            if (CellRingDistance(anchorCell, status.coord) <= cfg.loadRadius &&
                status.state == CellState::Unloaded) {
                targetRingOk = false;
            }
        }
    }
    WT_CHECK(t, targetRingOk);
    sim.Run(glm::vec3{120.0f, 0.0f, 8.0f}, dt, 120);

    const CellCoord endCell = WorldToCell(120.0f, 8.0f);
    WT_CHECK(t, endCell == CellCoord{7, 0});
    WT_CHECK(t, sched.Stats().totalSubmitted == 33);
    WT_CHECK(t, sched.Stats().totalMounted == 33);
    WT_CHECK(t, sched.Stats().totalUnmounted == 9);

    bool statesOk = true;
    for (int y = 0; y <= 2; ++y) {
        for (int x = 0; x <= 11; ++x) {
            const CellCoord coord{x, y};
            const bool everTarget = x <= 10;
            const bool expectMounted = everTarget && CellRingDistance(endCell, coord) <= cfg.unloadRadius;
            const CellState st = sched.StateOf(coord);
            if ((expectMounted && st != CellState::Mounted) ||
                (!expectMounted && st != CellState::Unloaded)) {
                statesOk = false;
            }
        }
    }
    WT_CHECK(t, statesOk);
    WT_CHECK(t, StateCount(sched, CellState::Mounted) == 24);
    WT_CHECK(t, StateCount(sched, CellState::Unloaded) == 12);
    WT_CHECK(t, StateCount(sched, CellState::Unloading) == 0);
    WT_CHECK(t, StateCount(sched, CellState::IoInFlight) == 0);
}

void TestSchedulerJitter(TestContext& t) {
    const WorldIndex world = MakeGridIndex(-5, 6, -5, 5);
    StreamConfig cfg;
    cfg.loadRadius = 3;
    cfg.unloadRadius = 4;
    cfg.unloadDelaySec = 1.5f;
    cfg.budget = StreamBudget{256, 64, 64};
    StreamScheduler sched(cfg);
    sched.SetWorld(world);
    SimHost sim{sched};

    const float dt = 1.0f / 60.0f;
    bool submitBounded = true;
    bool mountedInBounds = true;
    for (int frame = 0; frame < 900; ++frame) {
        const float ax = (frame % 2 == 0) ? 15.9f : 16.1f; // 在 cell 0/1 边界来回抖动
        sim.Step(glm::vec3{ax, 0.0f, 8.0f}, dt);
        if (sched.Stats().totalSubmitted > 56) {
            submitBounded = false;
        }
        const CellCoord anchorCell = WorldToCell(ax, 8.0f);
        for (const CellStatus& status : sched.SnapshotCells()) {
            if (status.state == CellState::Mounted &&
                CellRingDistance(anchorCell, status.coord) > cfg.unloadRadius) {
                mountedInBounds = false;
            }
        }
    }
    WT_CHECK(t, submitBounded);
    WT_CHECK(t, mountedInBounds);
    WT_CHECK(t, sched.Stats().totalSubmitted == 56);
    WT_CHECK(t, sched.Stats().totalMounted == 56);
    WT_CHECK(t, sched.Stats().totalUnmounted == 0);
    WT_CHECK(t, StateCount(sched, CellState::Mounted) == 56);
    WT_CHECK(t, StateCount(sched, CellState::Unloaded) == 132 - 56);
    WT_CHECK(t, StateCount(sched, CellState::Unloading) == 0);

    bool unionOk = true;
    for (const CellStatus& status : sched.SnapshotCells()) {
        const int d0 = CellRingDistance(CellCoord{0, 0}, status.coord);
        const int d1 = CellRingDistance(CellCoord{1, 0}, status.coord);
        const bool inUnion = d0 <= 3 || d1 <= 3;
        if (inUnion != (status.state == CellState::Mounted)) {
            unionOk = false;
        }
    }
    WT_CHECK(t, unionOk);
}

void TestSchedulerTeleport(TestContext& t) {
    const WorldIndex world = MakeGridIndex(0, 20, 0, 20);
    StreamConfig cfg;
    cfg.loadRadius = 3;
    cfg.unloadRadius = 4;
    cfg.unloadDelaySec = 0.5f;
    cfg.budget = StreamBudget{256, 64, 64};
    StreamScheduler sched(cfg);
    sched.SetWorld(world);
    SimHost sim{sched};

    const glm::vec3 anchorA{88.0f, 0.0f, 88.0f}; // cell (5,5)
    WT_CHECK(t, WorldToCell(anchorA.x, anchorA.z) == CellCoord{5, 5});
    sim.Run(anchorA, 1.0f / 60.0f, 80);
    WT_CHECK(t, StateCount(sched, CellState::Mounted) == 49);
    WT_CHECK(t, sched.Stats().totalMounted == 49);
    WT_CHECK(t, sched.Stats().totalSubmitted == 49);

    // 瞬移后单帧驱动：目标环 49 个 cell 必须全部在当帧进入 IoInFlight 并进入 SubmitQueue。
    const glm::vec3 anchorB{248.0f, 0.0f, 248.0f}; // cell (15,15)
    WT_CHECK(t, WorldToCell(anchorB.x, anchorB.z) == CellCoord{15, 15});
    sched.Update(anchorB, 1.0f / 60.0f);
    const std::vector<CellCoord> submits = sched.SubmitQueue();
    WT_CHECK(t, submits.size() == 49);
    bool newRingAllSubmitted = true;
    int newRingCount = 0;
    for (const CellStatus& status : sched.SnapshotCells()) {
        const int dB = CellRingDistance(CellCoord{15, 15}, status.coord);
        if (dB <= cfg.loadRadius) {
            ++newRingCount;
            if (status.state != CellState::IoInFlight) {
                newRingAllSubmitted = false;
            }
        }
    }
    WT_CHECK(t, newRingCount == 49);
    WT_CHECK(t, newRingAllSubmitted);
    bool submitsInRing = true;
    for (const CellCoord& coord : submits) {
        if (CellRingDistance(CellCoord{15, 15}, coord) > cfg.loadRadius) {
            submitsInRing = false;
        }
    }
    WT_CHECK(t, submitsInRing);
    WT_CHECK(t, sched.MountQueue().empty()); // 尚未回传，无 Decoded
    // 卸载延迟未到（1/60 < 0.5）：旧环 49 个 cell 仍保持 Mounted。
    WT_CHECK(t, StateCount(sched, CellState::Mounted) == 49);
    WT_CHECK(t, sched.StateOf(CellCoord{5, 5}) == CellState::Mounted);

    // 继续模拟 20 帧（dt=0.1）→ 新环挂载完毕、旧环过延迟卸载。
    sim.Run(anchorB, 0.1f, 20);
    WT_CHECK(t, sched.Stats().totalMounted == 98);
    WT_CHECK(t, sched.Stats().totalUnmounted == 49);
    WT_CHECK(t, StateCount(sched, CellState::Mounted) == 49);
    WT_CHECK(t, StateCount(sched, CellState::Unloaded) == 441 - 49);
    bool oldRingGone = true;
    bool newRingMounted = true;
    for (const CellStatus& status : sched.SnapshotCells()) {
        const int dA = CellRingDistance(CellCoord{5, 5}, status.coord);
        const int dB = CellRingDistance(CellCoord{15, 15}, status.coord);
        if (dA <= cfg.loadRadius && status.state != CellState::Unloaded) {
            oldRingGone = false;
        }
        if (dB <= cfg.loadRadius && status.state != CellState::Mounted) {
            newRingMounted = false;
        }
    }
    WT_CHECK(t, oldRingGone);
    WT_CHECK(t, newRingMounted);
}

// ---- StreamScheduler：迟滞 / 卸载延迟 / pinned -------------------------------

void TestSchedulerHysteresisDelayAndPinned(TestContext& t) {
    {
        const WorldIndex world = MakeGridIndex(0, 10, 0, 0);
        StreamConfig cfg;
        cfg.loadRadius = 1;
        cfg.unloadRadius = 2;
        cfg.unloadDelaySec = 1.0f;
        cfg.budget = StreamBudget{256, 64, 64};
        StreamScheduler sched(cfg);
        sched.SetWorld(world);
        SimHost sim{sched};

        sim.Run(glm::vec3{8.0f, 0.0f, 8.0f}, 1.0f / 60.0f, 30); // anchor cell (0,0)
        WT_CHECK(t, StateCount(sched, CellState::Mounted) == 2);
        WT_CHECK(t, sched.StateOf(CellCoord{0, 0}) == CellState::Mounted);
        WT_CHECK(t, sched.StateOf(CellCoord{1, 0}) == CellState::Mounted);
        WT_CHECK(t, sched.StateOf(CellCoord{2, 0}) == CellState::Unloaded);

        const glm::vec3 anchor{56.0f, 0.0f, 8.0f}; // cell (3,0)
        WT_CHECK(t, WorldToCell(anchor.x, anchor.z) == CellCoord{3, 0});
        // 0.4s：cell(0,0) 距 3 超出卸载环但未到 1.0s 延迟 → 仍 Mounted（计时 0.4）。
        sim.Step(anchor, 0.4f);
        WT_CHECK(t, sched.StateOf(CellCoord{0, 0}) == CellState::Mounted);
        const float timer1 = SnapshotTimer(sched, CellCoord{0, 0});
        WT_CHECK(t, timer1 > 0.35f && timer1 < 0.45f);
        // 再 0.4s（累计 0.8s）：cell(0,0) 仍未卸载；新环 2/3/4 已挂载。
        sim.Step(anchor, 0.4f);
        WT_CHECK(t, sched.StateOf(CellCoord{0, 0}) == CellState::Mounted);
        const float timer2 = SnapshotTimer(sched, CellCoord{0, 0});
        WT_CHECK(t, timer2 > 0.75f && timer2 < 0.85f);
        WT_CHECK(t, sched.StateOf(CellCoord{2, 0}) == CellState::Mounted);
        WT_CHECK(t, sched.StateOf(CellCoord{3, 0}) == CellState::Mounted);
        WT_CHECK(t, sched.StateOf(CellCoord{4, 0}) == CellState::Mounted);
        // 再 0.4s（累计 1.2s ≥ 1.0）：cell(0,0) 转 Unloading 并由 SimHost 立即确认卸载。
        sim.Step(anchor, 0.4f);
        WT_CHECK(t, sched.StateOf(CellCoord{0, 0}) == CellState::Unloaded);
        WT_CHECK(t, sched.Stats().totalUnmounted == 1);

        // 迟滞带：cell(1,0) 距 2 ≤ unloadRadius(2) → 不累计卸载计时、长期保留。
        WT_CHECK(t, sched.StateOf(CellCoord{1, 0}) == CellState::Mounted);
        sim.Run(anchor, 0.2f, 100);
        WT_CHECK(t, sched.StateOf(CellCoord{1, 0}) == CellState::Mounted);
        WT_CHECK(t, SnapshotTimer(sched, CellCoord{1, 0}) == 0.0f);
        WT_CHECK(t, sched.StateOf(CellCoord{5, 0}) == CellState::Unloaded); // 带内但未加载不加载
    }
    {
        const WorldIndex world = MakeGridIndex(0, 10, 0, 0);
        StreamConfig cfg;
        cfg.loadRadius = 1;
        cfg.unloadRadius = 2;
        cfg.unloadDelaySec = 1.0f;
        cfg.budget = StreamBudget{256, 64, 64};
        StreamScheduler sched(cfg);
        sched.SetWorld(world);
        SimHost sim{sched};

        sim.Run(glm::vec3{8.0f, 0.0f, 8.0f}, 1.0f / 60.0f, 30);
        WT_CHECK(t, sched.StateOf(CellCoord{0, 0}) == CellState::Mounted);
        WT_CHECK(t, sched.StateOf(CellCoord{1, 0}) == CellState::Mounted);
        sched.SetPinned(CellCoord{0, 0}, true);
        WT_CHECK(t, sched.IsPinned(CellCoord{0, 0}));

        const glm::vec3 farAnchor{88.0f, 0.0f, 8.0f}; // cell (5,0)
        sim.Run(farAnchor, 0.2f, 50); // 10s
        WT_CHECK(t, sched.StateOf(CellCoord{0, 0}) == CellState::Mounted);
        WT_CHECK(t, SnapshotTimer(sched, CellCoord{0, 0}) == 0.0f);
        WT_CHECK(t, sched.StateOf(CellCoord{1, 0}) == CellState::Unloaded);
        WT_CHECK(t, sched.StateOf(CellCoord{4, 0}) == CellState::Mounted);
        WT_CHECK(t, sched.StateOf(CellCoord{5, 0}) == CellState::Mounted);
        WT_CHECK(t, sched.StateOf(CellCoord{6, 0}) == CellState::Mounted);
        WT_CHECK(t, sched.Stats().totalUnmounted == 1);

        // 解除固定后按延迟正常卸载。
        sched.SetPinned(CellCoord{0, 0}, false);
        sim.Run(farAnchor, 0.2f, 10); // 2s > 1.0s
        WT_CHECK(t, sched.StateOf(CellCoord{0, 0}) == CellState::Unloaded);
        WT_CHECK(t, sched.Stats().totalUnmounted == 2);

        // pinned 的远 cell 即使 Unloaded 也属于目标：会被提交并挂载。
        sched.SetPinned(CellCoord{10, 0}, true);
        sim.Run(farAnchor, 0.2f, 5);
        WT_CHECK(t, sched.StateOf(CellCoord{10, 0}) == CellState::Mounted);
        sched.SetPinned(CellCoord{10, 0}, false);
        sim.Run(farAnchor, 0.2f, 10);
        WT_CHECK(t, sched.StateOf(CellCoord{10, 0}) == CellState::Unloaded);
        WT_CHECK(t, sched.Stats().totalUnmounted == 3);
    }
}

// ---- StreamScheduler：失败冷却 / 作废 / 包预算 / 挂载预算 --------------------

void TestSchedulerCooldownAndBudgets(TestContext& t) {
    {
        // 失败冷却 0.5s。
        const WorldIndex world = MakeGridIndex(0, 4, 0, 0);
        StreamConfig cfg;
        cfg.loadRadius = 1;
        cfg.unloadRadius = 2;
        cfg.retryDelaySec = 0.5f;
        cfg.budget = StreamBudget{256, 64, 2};
        StreamScheduler sched(cfg);
        sched.SetWorld(world);
        const glm::vec3 anchor{8.0f, 0.0f, 8.0f}; // cell (0,0)
        sched.Update(anchor, 0.0f);
        WT_CHECK(t, sched.SubmitQueue().size() == 2);
        WT_CHECK(t, sched.StateOf(CellCoord{0, 0}) == CellState::IoInFlight);
        WT_CHECK(t, sched.StateOf(CellCoord{1, 0}) == CellState::IoInFlight);

        sched.PushIoResult(CellCoord{0, 0}, true, MakeDummyPackage(CellCoord{0, 0}));
        sched.PushIoResult(CellCoord{1, 0}, false, CellPackage{}, "boom");
        sched.Update(anchor, 0.1f);
        WT_CHECK(t, sched.StateOf(CellCoord{0, 0}) == CellState::Decoded);
        WT_CHECK(t, sched.StateOf(CellCoord{1, 0}) == CellState::Unloaded);
        WT_CHECK(t, sched.Stats().totalIoFailed == 1);
        WT_CHECK(t, sched.Stats().packagesHarvestedThisFrame == 2);
        WT_CHECK(t, sched.Stats().pendingIoResults == 0);
        WT_CHECK(t, sched.SubmitQueue().empty());
        WT_CHECK(t, sched.MountQueue().size() == 1 &&
                       sched.MountQueue().front() == CellCoord{0, 0});

        sched.Update(anchor, 0.25f); // 冷却 0.5 -> 0.25：不提交
        WT_CHECK(t, sched.StateOf(CellCoord{1, 0}) == CellState::Unloaded);
        WT_CHECK(t, sched.SubmitQueue().empty());
        sched.Update(anchor, 0.25f); // 冷却 0.25 -> 0：重新提交
        WT_CHECK(t, sched.StateOf(CellCoord{1, 0}) == CellState::IoInFlight);
        WT_CHECK(t, sched.SubmitQueue().size() == 1 &&
                       sched.SubmitQueue().front() == CellCoord{1, 0});
        WT_CHECK(t, sched.Stats().totalSubmitted == 3);
    }
    {
        // 在途结果遇瞬移作废。
        const WorldIndex world = MakeGridIndex(0, 10, 0, 0);
        StreamConfig cfg;
        cfg.loadRadius = 1;
        cfg.unloadRadius = 2;
        cfg.retryDelaySec = 0.5f;
        cfg.budget = StreamBudget{256, 64, 8};
        StreamScheduler sched(cfg);
        sched.SetWorld(world);
        const glm::vec3 anchor0{8.0f, 0.0f, 8.0f};
        const glm::vec3 anchor8{136.0f, 0.0f, 8.0f}; // cell (8,0)
        WT_CHECK(t, WorldToCell(anchor8.x, anchor8.z) == CellCoord{8, 0});
        sched.Update(anchor0, 0.0f);
        WT_CHECK(t, sched.SubmitQueue().size() == 2);
        sched.PushIoResult(CellCoord{0, 0}, true, MakeDummyPackage(CellCoord{0, 0}));
        sched.Update(anchor8, 0.0f);
        WT_CHECK(t, sched.StateOf(CellCoord{0, 0}) == CellState::Unloaded);
        WT_CHECK(t, sched.PackageOf(CellCoord{0, 0}) == nullptr);
        WT_CHECK(t, sched.Stats().totalDecoded == 0);
        WT_CHECK(t, sched.SubmitQueue().size() == 3); // 7,8,9

        sched.PushIoResult(CellCoord{1, 0}, true, MakeDummyPackage(CellCoord{1, 0}));
        sched.Update(anchor8, 0.0f);
        WT_CHECK(t, sched.StateOf(CellCoord{1, 0}) == CellState::Unloaded);
        WT_CHECK(t, sched.PackageOf(CellCoord{1, 0}) == nullptr);
        WT_CHECK(t, sched.Stats().totalDecoded == 0);
    }
    {
        // 挂载中遇瞬移 → Unloading → 宿主确认归还。
        const WorldIndex world = MakeGridIndex(0, 10, 0, 0);
        StreamConfig cfg;
        cfg.loadRadius = 1;
        cfg.unloadRadius = 2;
        cfg.unloadDelaySec = 1.0f;
        cfg.budget = StreamBudget{256, 64, 8};
        StreamScheduler sched(cfg);
        sched.SetWorld(world);
        const glm::vec3 anchor0{8.0f, 0.0f, 8.0f};
        sched.Update(anchor0, 0.0f);
        sched.PushIoResult(CellCoord{0, 0}, true, MakeDummyPackage(CellCoord{0, 0}));
        sched.PushIoResult(CellCoord{1, 0}, true, MakeDummyPackage(CellCoord{1, 0}));
        sched.Update(anchor0, 0.0f);
        WT_CHECK(t, sched.MountQueue().size() == 2);
        WT_CHECK(t, sched.BeginMount(CellCoord{0, 0}));
        WT_CHECK(t, sched.NotifyMounted(CellCoord{0, 0}));
        WT_CHECK(t, sched.BeginMount(CellCoord{1, 0}));
        WT_CHECK(t, sched.StateOf(CellCoord{1, 0}) == CellState::Mounting);

        const glm::vec3 anchor8{136.0f, 0.0f, 8.0f};
        sched.Update(anchor8, 0.0f);
        WT_CHECK(t, sched.StateOf(CellCoord{1, 0}) == CellState::Unloading);
        WT_CHECK(t, sched.PackageOf(CellCoord{1, 0}) == nullptr);
        WT_CHECK(t, sched.UnmountQueue().size() == 1 &&
                       sched.UnmountQueue().front() == CellCoord{1, 0});
        WT_CHECK(t, sched.StateOf(CellCoord{0, 0}) == CellState::Mounted); // 延迟未到
        WT_CHECK(t, sched.NotifyUnmounted(CellCoord{1, 0}));
        WT_CHECK(t, sched.StateOf(CellCoord{1, 0}) == CellState::Unloaded);
        WT_CHECK(t, sched.Stats().totalUnmounted == 1);
        WT_CHECK(t, !sched.NotifyUnmounted(CellCoord{1, 0}));
    }
    {
        // packagesPerFrame=2：每帧最多收割 2 个已回传结果。
        const WorldIndex world = MakeGridIndex(0, 4, 0, 0);
        StreamConfig cfg;
        cfg.loadRadius = 2;
        cfg.unloadRadius = 3;
        cfg.budget = StreamBudget{256, 64, 2};
        StreamScheduler sched(cfg);
        sched.SetWorld(world);
        const glm::vec3 anchor{40.0f, 0.0f, 8.0f}; // cell (2,0)，环半径 2 覆盖全部 5 cell
        sched.Update(anchor, 0.0f);
        WT_CHECK(t, sched.SubmitQueue().size() == 5);
        for (int x = 0; x <= 4; ++x) {
            sched.PushIoResult(CellCoord{x, 0}, true, MakeDummyPackage(CellCoord{x, 0}));
        }
        WT_CHECK(t, sched.Stats().pendingIoResults == 5);
        sched.Update(anchor, 0.0f);
        WT_CHECK(t, sched.Stats().packagesHarvestedThisFrame == 2);
        WT_CHECK(t, sched.Stats().pendingIoResults == 3);
        WT_CHECK(t, StateCount(sched, CellState::Decoded) == 2);
        WT_CHECK(t, StateCount(sched, CellState::IoInFlight) == 3);
        WT_CHECK(t, sched.MountQueue().size() == 2);
        WT_CHECK(t, sched.Stats().peakPackagesHarvestedPerFrame == 2);
        sched.Update(anchor, 0.0f);
        WT_CHECK(t, sched.Stats().packagesHarvestedThisFrame == 2);
        WT_CHECK(t, sched.Stats().pendingIoResults == 1);
        WT_CHECK(t, StateCount(sched, CellState::Decoded) == 4);
        WT_CHECK(t, StateCount(sched, CellState::IoInFlight) == 1);
        sched.Update(anchor, 0.0f);
        WT_CHECK(t, sched.Stats().packagesHarvestedThisFrame == 1);
        WT_CHECK(t, sched.Stats().pendingIoResults == 0);
        WT_CHECK(t, StateCount(sched, CellState::Decoded) == 5);
        WT_CHECK(t, sched.MountQueue().size() == 5);
        WT_CHECK(t, sched.Stats().peakPackagesHarvestedPerFrame == 2);
        WT_CHECK(t, sched.Stats().totalDecoded == 5);
    }
    {
        // 挂载预算记账：超限拒绝、按帧重置、峰值记录。
        StreamConfig cfg;
        cfg.budget = StreamBudget{5, 3, 2};
        StreamScheduler sched(cfg);
        sched.Update(glm::vec3{0.0f}, 0.0f);
        WT_CHECK(t, sched.RemainingEntityBudget() == 5 && sched.RemainingGpuBudget() == 3);
        WT_CHECK(t, sched.TryConsumeMountBudget(3, 2));
        WT_CHECK(t, sched.RemainingEntityBudget() == 2 && sched.RemainingGpuBudget() == 1);
        WT_CHECK(t, !sched.TryConsumeMountBudget(3, 0));
        WT_CHECK(t, !sched.TryConsumeMountBudget(0, 2));
        WT_CHECK(t, sched.TryConsumeMountBudget(2, 1));
        WT_CHECK(t, sched.RemainingEntityBudget() == 0 && sched.RemainingGpuBudget() == 0);
        WT_CHECK(t, !sched.TryConsumeMountBudget(1, 0));
        WT_CHECK(t, !sched.TryConsumeMountBudget(-1, 0));
        WT_CHECK(t, sched.Stats().entitiesMountedThisFrame == 5);
        WT_CHECK(t, sched.Stats().gpuResourcesThisFrame == 3);
        WT_CHECK(t, sched.Stats().peakEntitiesMountedPerFrame == 5);
        WT_CHECK(t, sched.Stats().peakGpuResourcesPerFrame == 3);
        sched.Update(glm::vec3{0.0f}, 0.0f);
        WT_CHECK(t, sched.Stats().entitiesMountedThisFrame == 0);
        WT_CHECK(t, sched.Stats().gpuResourcesThisFrame == 0);
        WT_CHECK(t, sched.Stats().peakEntitiesMountedPerFrame == 5);
    }
}

// ---- StreamScheduler：预算=1 时 64 cell 世界收敛 -------------------------------

void TestSchedulerBudgetOneConvergence(TestContext& t) {
    const WorldIndex world = MakeGridIndex(0, 7, 0, 7); // 64 cell
    StreamConfig cfg;
    cfg.loadRadius = 3;
    cfg.unloadRadius = 4;
    cfg.unloadDelaySec = 1.5f;
    cfg.retryDelaySec = 1.0f;
    cfg.budget = StreamBudget{1, 1, 1};
    StreamScheduler sched(cfg);
    sched.SetWorld(world);
    SimHost sim{sched};
    sim.cellEntities = 1;
    sim.cellGpu = 1;

    const glm::vec3 anchor{56.0f, 0.0f, 56.0f}; // cell (3,3)，环 3 → 7×7=49 cell
    const float dt = 1.0f / 60.0f;
    int framesUsed = 0;
    bool neverOverBudget = true;
    bool converged = false;
    for (int frame = 0; frame < 400; ++frame) {
        sim.Step(anchor, dt);
        ++framesUsed;
        const StreamStats& s = sched.Stats();
        if (s.packagesHarvestedThisFrame > 1 || s.entitiesMountedThisFrame > 1 ||
            s.gpuResourcesThisFrame > 1) {
            neverOverBudget = false;
        }
        if (StateCount(sched, CellState::Mounted) == 49 &&
            StateCount(sched, CellState::IoInFlight) == 0 &&
            StateCount(sched, CellState::Decoded) == 0 &&
            StateCount(sched, CellState::Mounting) == 0 && s.pendingIoResults == 0) {
            converged = true;
            break;
        }
    }
    WT_CHECK(t, converged);
    WT_CHECK(t, framesUsed <= 64);
    WT_CHECK(t, neverOverBudget);
    const StreamStats& s = sched.Stats();
    WT_CHECK(t, s.totalSubmitted == 49);
    WT_CHECK(t, s.totalMounted == 49);
    WT_CHECK(t, s.peakPackagesHarvestedPerFrame == 1);
    WT_CHECK(t, s.peakEntitiesMountedPerFrame == 1);
    WT_CHECK(t, s.peakGpuResourcesPerFrame == 1);
    WT_CHECK(t, StateCount(sched, CellState::Unloaded) == 64 - 49);
}

// ---- CellIO ------------------------------------------------------------------

std::vector<CellIoResult> CollectCellIo(CellIO& io, usize expected, int maxSpins = 8000) {
    std::vector<CellIoResult> all;
    for (int spin = 0; spin < maxSpins && all.size() < expected; ++spin) {
        std::vector<CellIoResult> part = io.Pump();
        for (CellIoResult& result : part) {
            all.push_back(std::move(result));
        }
        if (all.size() < expected) {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
    }
    return all;
}

CellIO::ReadFn MakeInjectedRead() {
    return [](const std::string& path, std::vector<u8>& out, std::string& error) -> bool {
        const std::size_t slash = path.find('/');
        if (slash == std::string::npos) {
            error = "bad path";
            return false;
        }
        int value = 0;
        const char* first = path.data() + slash + 1;
        const char* last = path.data() + path.size();
        const auto parsed = std::from_chars(first, last, value);
        if (parsed.ec != std::errc{} || parsed.ptr != last || value < 0 || value > 255) {
            error = "bad id";
            return false;
        }
        out = {static_cast<u8>(value & 0xFF)};
        return true;
    };
}

CellIO::ParseFn MakeInjectedParse() {
    return [](const std::vector<u8>& bytes, CellPackage& out, std::string& error) -> bool {
        if (bytes.empty()) {
            error = "short";
            return false;
        }
        const int value = static_cast<int>(bytes[0]);
        if (value % 2 == 0) {
            std::this_thread::sleep_for(std::chrono::milliseconds(3));
        }
        if (value == 13) {
            error = "parse fail";
            return false;
        }
        out = CellPackage{};
        out.coord = CellCoord{value, value + 100};
        return true;
    };
}

void TestCellIO(TestContext& t) {
    // (a) 注入式 16 包并发：偶数包延迟 3ms 造成乱序完成；回传仍按提交序，失败包如实回报。
    {
        CellIO io(4, MakeInjectedRead(), MakeInjectedParse());
        for (int i = 0; i < 16; ++i) {
            io.Submit(CellCoord{i, i * 2}, "inj/" + std::to_string(i));
        }
        const std::vector<CellIoResult> results = CollectCellIo(io, 16);
        WT_CHECK(t, results.size() == 16);
        bool orderOk = true;
        bool contentOk = true;
        for (usize i = 0; i < results.size(); ++i) {
            const int idx = static_cast<int>(i);
            const CellIoResult& result = results[i];
            if (result.coord != CellCoord{idx, idx * 2}) {
                orderOk = false;
            }
            if (idx == 13) {
                contentOk = contentOk && !result.ok && result.error == "parse fail";
            } else {
                contentOk = contentOk && result.ok && result.package.coord == CellCoord{idx, idx + 100};
            }
        }
        WT_CHECK(t, orderOk);
        WT_CHECK(t, contentOk);
        WT_CHECK(t, io.Pending() == 0 && io.InFlight() == 0 && io.Completed() == 0);
        io.Shutdown();
        io.Submit(CellCoord{99, 99}, "inj/99");
        WT_CHECK(t, io.Pending() == 0 && io.InFlight() == 0);
        WT_CHECK(t, io.Pump().empty());
    }
    // (b) 默认读写路径：16 个真实临时包文件 GSCP 往返。
    {
        const int count = 16;
        std::vector<std::string> paths;
        std::vector<std::string> payloads;
        bool writeOk = true;
        for (int i = 0; i < count; ++i) {
            const CellCoord coord{i, -i};
            CellPackage package;
            package.coord = coord;
            package.boundsMin = CellMinXZ(coord);
            package.boundsMax = CellMaxXZ(coord);
            const std::string payload = "P_" + std::to_string(i) + "_";
            payloads.push_back(payload);
            package.SetSegment(CellSegmentType::Entities, std::vector<u8>(payload.begin(), payload.end()));
            const std::vector<u8> bytes = package.Encode();
            if (bytes.empty()) {
                writeOk = false;
                continue;
            }
            const std::string path = "cellio_selftest_" + std::to_string(i) + ".gsc";
            paths.push_back(path);
            writeOk = writeOk && FileSystem::WriteText(
                                     path, std::string(reinterpret_cast<const char*>(bytes.data()),
                                                       bytes.size()));
        }
        WT_CHECK(t, writeOk);
        if (writeOk) {
            CellIO io(2);
            for (int i = 0; i < count; ++i) {
                io.Submit(CellCoord{i, -i}, paths[static_cast<usize>(i)]);
            }
            const std::vector<CellIoResult> results = CollectCellIo(io, static_cast<usize>(count));
            WT_CHECK(t, results.size() == static_cast<usize>(count));
            bool ok = results.size() == static_cast<usize>(count);
            for (usize i = 0; ok && i < results.size(); ++i) {
                const int idx = static_cast<int>(i);
                const CellIoResult& result = results[i];
                const CellSegment* seg = result.package.Find(CellSegmentType::Entities);
                const std::string text = seg != nullptr
                                             ? std::string(seg->payload.begin(), seg->payload.end())
                                             : std::string{};
                ok = result.ok && result.coord == CellCoord{idx, -idx} &&
                     result.package.coord == CellCoord{idx, -idx} &&
                     text == payloads[static_cast<usize>(idx)];
            }
            WT_CHECK(t, ok);
            io.Shutdown();
        }
        for (const std::string& path : paths) {
            (void)FileSystem::RemoveFile(path);
        }
        bool clean = true;
        for (const std::string& path : paths) {
            clean = clean && !FileSystem::Exists(path);
        }
        WT_CHECK(t, clean);
    }
    // (c) 读取失败不进入解析，错误信息透传。
    {
        int parseCalls = 0;
        CellIO io(1,
                  [](const std::string&, std::vector<u8>&, std::string& error) {
                      error = "模拟读取失败";
                      return false;
                  },
                  [&parseCalls](const std::vector<u8>&, CellPackage&, std::string&) {
                      ++parseCalls;
                      return true;
                  });
        io.Submit(CellCoord{0, 0}, "fail/0");
        io.Submit(CellCoord{1, 0}, "fail/1");
        const std::vector<CellIoResult> results = CollectCellIo(io, 2);
        WT_CHECK(t, results.size() == 2);
        bool ok = results.size() == 2;
        for (const CellIoResult& result : results) {
            ok = ok && !result.ok && result.error == "模拟读取失败";
        }
        WT_CHECK(t, ok);
        WT_CHECK(t, parseCalls == 0);
        io.Shutdown();
    }
    // (d) Shutdown 排空并 join：多轮创建/提交/关闭无崩溃、无泄漏；Shutdown 后 Submit 被忽略。
    {
        for (int cycle = 0; cycle < 3; ++cycle) {
            CellIO tmp(2, MakeInjectedRead(), MakeInjectedParse());
            for (int i = 0; i < 8; ++i) {
                tmp.Submit(CellCoord{i, 0}, "x/" + std::to_string(i));
            }
            tmp.Shutdown();
            WT_CHECK(t, tmp.Pending() == 0 && tmp.InFlight() == 0);
            const std::vector<CellIoResult> results = tmp.Pump();
            WT_CHECK(t, results.size() == 8);
            bool orderOk = results.size() == 8;
            for (usize i = 0; orderOk && i < results.size(); ++i) {
                orderOk = results[i].ok && results[i].coord == CellCoord{static_cast<int>(i), 0};
            }
            WT_CHECK(t, orderOk);
            tmp.Submit(CellCoord{9, 0}, "x/9");
            WT_CHECK(t, tmp.Pending() == 0 && tmp.InFlight() == 0);
            WT_CHECK(t, tmp.Pump().empty());
            tmp.Shutdown();
        }
        CellIO zeroWorkers(0, MakeInjectedRead(), MakeInjectedParse());
        zeroWorkers.Submit(CellCoord{0, 0}, "x/0");
        const std::vector<CellIoResult> results = CollectCellIo(zeroWorkers, 1);
        WT_CHECK(t, results.size() == 1 && results[0].ok);
        zeroWorkers.Shutdown();
    }
}

// ---- WorldHost：直线穿越 128 m 集成测 ---------------------------------------

struct TempWorld {
    std::string worldPath;
    std::vector<std::string> packages;
    std::unordered_map<CellCoord, u64, CellCoordHash> propUid;
};

bool BuildTempWorld(TempWorld& out) {
    const int width = 8;
    const int height = 2;
    WorldIndex index;
    index.name = "stream_selftest";
    out.worldPath = "world_stream_selftest.world";
    u64 nextUid = 10000;
    for (int y = 0; y < height; ++y) {
        for (int x = 0; x < width; ++x) {
            const CellCoord coord{x, y};
            Scene tmp;
            Entity& prop = tmp.CreateEntity(
                "Prop_" + std::to_string(x) + "_" + std::to_string(y), "prop");
            const u64 propUid = nextUid++;
            prop.uid = propUid;
            tmp.ReserveUid(propUid);
            prop.transform.SetLocalPosition(CellOrigin(coord) + glm::vec3{8.0f, 0.0f, 8.0f});
            prop.Add<SpriteRenderer>();

            Entity& tag =
                tmp.CreateEntity("Tag_" + std::to_string(x) + "_" + std::to_string(y), "tag");
            const u64 tagUid = nextUid++;
            tag.uid = tagUid;
            tmp.ReserveUid(tagUid);
            tag.transform.SetParent(&prop.transform);
            tag.transform.SetLocalPosition(glm::vec3{0.0f, 1.0f, 0.0f});

            const std::string fragment = SceneSerializer::SaveEntityFragment(tmp, {prop.id, tag.id});
            CellPackage package;
            package.coord = coord;
            package.boundsMin = CellMinXZ(coord);
            package.boundsMax = CellMaxXZ(coord);
            package.SetSegment(CellSegmentType::Entities,
                               std::vector<u8>(fragment.begin(), fragment.end()));
            const std::vector<u8> bytes = package.Encode();
            if (bytes.empty()) {
                return false;
            }
            const std::string path = "world_stream_selftest_c_" + std::to_string(x) + "_" +
                                     std::to_string(y) + ".gsc";
            if (!FileSystem::WriteText(
                    path, std::string(reinterpret_cast<const char*>(bytes.data()), bytes.size()))) {
                return false;
            }
            out.packages.push_back(path);
            out.propUid.emplace(coord, propUid);
            index.cells.push_back(MakeWorldCellEntry(coord, path));
        }
    }
    return index.Save(out.worldPath);
}

bool ParseNameCoord(const std::string& name, std::string_view prefix, CellCoord& out) {
    if (name.size() <= prefix.size() || name.compare(0, prefix.size(), prefix) != 0) {
        return false;
    }
    const std::string_view rest(name.data() + prefix.size(), name.size() - prefix.size());
    const std::size_t sep = rest.find('_');
    if (sep == std::string_view::npos || sep == 0 || sep + 1 >= rest.size()) {
        return false;
    }
    int x = 0;
    int y = 0;
    const auto rx = std::from_chars(rest.data(), rest.data() + sep, x);
    const auto ry = std::from_chars(rest.data() + sep + 1, rest.data() + rest.size(), y);
    if (rx.ec != std::errc{} || ry.ec != std::errc{} || rx.ptr != rest.data() + sep ||
        ry.ptr != rest.data() + rest.size()) {
        return false;
    }
    out = CellCoord{x, y};
    return true;
}

bool CheckWorldInvariants(const WorldHost& host, Scene& scene,
                          const std::unordered_map<CellCoord, u64, CellCoordHash>& propUids,
                          const StreamConfig& cfg, std::string& why) {
    const StreamStats& stats = host.Stats();
    if (stats.stateCounts[static_cast<int>(CellState::Unloading)] != 0) {
        why = "存在未处理的 Unloading cell";
        return false;
    }
    if (stats.unmountQueue != 0) {
        why = "卸载队列未清空";
        return false;
    }
    if (stats.packagesHarvestedThisFrame > cfg.budget.packagesPerFrame) {
        why = "packages 预算超额";
        return false;
    }
    if (stats.entitiesMountedThisFrame > cfg.budget.entitiesPerFrame) {
        why = "实体预算超额";
        return false;
    }
    if (stats.gpuResourcesThisFrame > cfg.budget.gpuResourcesPerFrame) {
        why = "GPU 预算超额";
        return false;
    }
    if (stats.peakEntitiesMountedPerFrame > cfg.budget.entitiesPerFrame ||
        stats.peakGpuResourcesPerFrame > cfg.budget.gpuResourcesPerFrame ||
        stats.peakPackagesHarvestedPerFrame > cfg.budget.packagesPerFrame) {
        why = "峰值预算超额";
        return false;
    }

    const std::vector<CellStatus> statuses = host.Scheduler().SnapshotCells();
    std::unordered_map<CellCoord, CellState, CellCoordHash> stateOf;
    stateOf.reserve(statuses.size());
    for (const CellStatus& status : statuses) {
        stateOf.emplace(status.coord, status.state);
        if (status.state == CellState::Unloading) {
            why = "快照含 Unloading";
            return false;
        }
        if (status.ringDistance <= cfg.loadRadius && status.state == CellState::Unloaded) {
            why = "目标环内 cell 仍 Unloaded";
            return false;
        }
        if (status.state == CellState::Mounted && status.ringDistance > cfg.unloadRadius &&
            !status.pinned && status.unloadTimer >= cfg.unloadDelaySec) {
            why = "超出卸载环且延迟已到仍 Mounted";
            return false;
        }
    }

    struct LiveCell {
        Entity* root = nullptr;
        Entity* prop = nullptr;
        Entity* tag = nullptr;
    };
    std::unordered_map<CellCoord, LiveCell, CellCoordHash> live;
    int rootCount = 0;
    int propCount = 0;
    int tagCount = 0;
    bool iterOk = true;
    std::string iterWhy;
    scene.ForEachEntity([&](Entity& entity) {
        if (!iterOk) {
            return;
        }
        if (entity.tag == "world_cell") {
            ++rootCount;
            CellCoord coord;
            if (!ParseNameCoord(entity.name, "cell_", coord)) {
                iterOk = false;
                iterWhy = "cell 根命名非法: " + entity.name;
                return;
            }
            live[coord].root = &entity;
        } else if (entity.tag == "prop") {
            ++propCount;
            CellCoord coord;
            if (!ParseNameCoord(entity.name, "Prop_", coord)) {
                iterOk = false;
                iterWhy = "Prop 命名非法: " + entity.name;
                return;
            }
            live[coord].prop = &entity;
        } else if (entity.tag == "tag") {
            ++tagCount;
            CellCoord coord;
            if (!ParseNameCoord(entity.name, "Tag_", coord)) {
                iterOk = false;
                iterWhy = "Tag 命名非法: " + entity.name;
                return;
            }
            live[coord].tag = &entity;
        } else {
            iterOk = false;
            iterWhy = "场景出现未知 tag 实体: " + entity.tag;
        }
    });
    if (!iterOk) {
        why = iterWhy;
        return false;
    }
    if (static_cast<usize>(scene.EntityCount()) !=
        static_cast<usize>(rootCount + propCount + tagCount)) {
        why = "场景实体分类计数不符";
        return false;
    }

    const std::vector<WorldHost::MountedCell> mounted = host.MountedCells();
    if (mounted.size() != static_cast<usize>(rootCount)) {
        why = "cell 根数量与 Host 运行态不一致";
        return false;
    }
    if (static_cast<usize>(scene.EntityCount()) != host.MountedEntityCount()) {
        why = "场景实体数与 Host 记录不一致";
        return false;
    }

    for (const WorldHost::MountedCell& info : mounted) {
        const auto stIt = stateOf.find(info.coord);
        if (stIt == stateOf.end()) {
            why = "运行态 cell 不在世界索引";
            return false;
        }
        const CellState st = stIt->second;
        if (st != CellState::Mounting && st != CellState::Mounted) {
            why = "运行态 cell 状态非 Mounting/Mounted";
            return false;
        }
        const auto liveIt = live.find(info.coord);
        if (liveIt == live.end() || liveIt->second.root == nullptr) {
            why = "cell 根实体缺失";
            return false;
        }
        Entity* root = liveIt->second.root;
        if (root->id != info.rootId) {
            why = "cell 根句柄不匹配";
            return false;
        }
        Entity* prop = liveIt->second.prop;
        Entity* tag = liveIt->second.tag;
        const auto uidIt = propUids.find(info.coord);
        if (uidIt == propUids.end()) {
            why = "测试世界缺少期望 uid 记录";
            return false;
        }
        const u64 expectPropUid = uidIt->second;
        if (st == CellState::Mounted && (prop == nullptr || tag == nullptr)) {
            why = "Mounted cell 缺少 Prop/Tag";
            return false;
        }
        if (tag != nullptr && prop == nullptr) {
            why = "Tag 已挂载但 Prop 缺失";
            return false;
        }
        if (prop != nullptr) {
            if (prop->uid != expectPropUid) {
                why = "Prop uid 不匹配";
                return false;
            }
            if (prop->transform.GetParent() != &root->transform) {
                why = "Prop 未挂到 cell 根";
                return false;
            }
        }
        if (tag != nullptr) {
            if (tag->uid != expectPropUid + 1) {
                why = "Tag uid 不匹配";
                return false;
            }
            if (tag->transform.GetParent() != &prop->transform) {
                why = "Tag 未挂到 Prop";
                return false;
            }
        }
        const u32 expectCount =
            1u + (prop != nullptr ? 1u : 0u) + (tag != nullptr ? 1u : 0u);
        if (info.entityCount != expectCount) {
            why = "Host entityCount 与场景不符";
            return false;
        }
    }
    for (const auto& [coord, cellLive] : live) {
        (void)cellLive;
        const bool inHost = std::any_of(
            mounted.begin(), mounted.end(),
            [&coord](const WorldHost::MountedCell& info) { return info.coord == coord; });
        if (!inHost) {
            why = "场景残留已卸载 cell 的实体";
            return false;
        }
    }
    return true;
}

void TestWorldHostTraverse(TestContext& t) {
    Log::SetLevel(LogLevel::Off);
    {
        Scene scene;
        WorldHost host;
        WT_CHECK(t, !host.Open("world_stream_selftest_missing.world", scene));
        WT_CHECK(t, !host.IsOpen());
        WT_CHECK(t, host.MountedEntityCount() == 0);
        WT_CHECK(t, !host.IsDirty(CellCoord{0, 0}));
    }

    TempWorld temp;
    const bool built = BuildTempWorld(temp);
    WT_CHECK(t, built);
    if (!built) {
        for (const std::string& path : temp.packages) {
            (void)FileSystem::RemoveFile(path);
        }
        (void)FileSystem::RemoveFile(temp.worldPath);
        return;
    }

    Scene scene;
    StreamConfig cfg;
    cfg.loadRadius = 1;
    cfg.unloadRadius = 2;
    cfg.unloadDelaySec = 0.25f;
    cfg.retryDelaySec = 0.5f;
    cfg.budget = StreamBudget{2, 1, 2};
    WorldHost host(cfg, 2);

    // 以 Warn 级开启日志：INFO 被抑制，WARN/ERROR 照常捕获（正常流送应 0 条）。
    Log::SetLevel(LogLevel::Warn);
    const int warnBefore = g_SinkWarns;
    const int errBefore = g_SinkErrors;

    WT_CHECK(t, host.Open(temp.worldPath, scene));
    WT_CHECK(t, host.IsOpen());
    WT_CHECK(t, host.Index().CellCount() == 16);
    WT_CHECK(t, host.Config().budget.entitiesPerFrame == 2);

    host.SetFrozen(true);
    WT_CHECK(t, host.IsFrozen());
    host.Update(glm::vec3{8.0f, 0.0f, 8.0f}, 1.0f / 60.0f);
    WT_CHECK(t, host.Stats().totalSubmitted == 0);
    WT_CHECK(t, scene.EntityCount() == 0);
    WT_CHECK(t, host.MountedCells().empty());
    host.SetFrozen(false);
    WT_CHECK(t, !host.IsFrozen());

    host.MarkDirty(CellCoord{0, 0});
    WT_CHECK(t, host.IsDirty(CellCoord{0, 0}));
    WT_CHECK(t, host.Scheduler().IsPinned(CellCoord{0, 0}));

    const int traverseFrames = 600;
    const float dt = 1.0f / 60.0f;
    bool invariantsOk = true;
    std::string firstWhy;
    int firstFrame = -1;
    bool sawMounting = false;
    const auto checkFrame = [&](int frame) {
        if (!sawMounting) {
            for (const CellStatus& status : host.Scheduler().SnapshotCells()) {
                if (status.state == CellState::Mounting) {
                    sawMounting = true;
                    break;
                }
            }
        }
        std::string why;
        if (!CheckWorldInvariants(host, scene, temp.propUid, cfg, why)) {
            if (invariantsOk) {
                firstWhy = why;
                firstFrame = frame;
            }
            invariantsOk = false;
        }
    };

    for (int frame = 0; frame < traverseFrames; ++frame) {
        const float alpha = static_cast<float>(frame) / static_cast<float>(traverseFrames - 1);
        const glm::vec3 anchor{8.0f + 112.0f * alpha, 0.0f, 8.0f};
        host.Update(anchor, dt);
        checkFrame(frame);
        // 真实 1ms 节拍：给 CellIO 后台 worker 完成读包/解码的窗口（否则 Release 下
        // 整段 600 帧模拟空转在毫秒内跑完，锚点早已远离、在途结果被正常作废）。
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    // 停在终点（128 m 另一端）等待收敛与卸载延迟。
    const glm::vec3 endAnchor{120.0f, 0.0f, 8.0f};
    for (int frame = 0; frame < 240; ++frame) {
        host.Update(endAnchor, dt);
        checkFrame(traverseFrames + frame);
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    if (!invariantsOk) {
        std::printf("[StreamSelfTest] WorldHost 不变量首个失败 @frame %d: %s\n", firstFrame,
                    firstWhy.c_str());
    }
    WT_CHECK(t, invariantsOk);

    const StreamStats& stats = host.Stats();
    const CellCoord endCell = WorldToCell(endAnchor.x, endAnchor.z);
    WT_CHECK(t, endCell == CellCoord{7, 0});
    int expectedMounted = 0;
    bool statesOk = true;
    for (int y = 0; y <= 1; ++y) {
        for (int x = 0; x <= 7; ++x) {
            const CellCoord coord{x, y};
            const bool expect =
                (x == 0 && y == 0) || CellRingDistance(endCell, coord) <= cfg.unloadRadius;
            if (expect) {
                ++expectedMounted;
            }
            const CellState st = host.Scheduler().StateOf(coord);
            if ((expect && st != CellState::Mounted) || (!expect && st != CellState::Unloaded)) {
                statesOk = false;
            }
        }
    }
    WT_CHECK(t, statesOk);
    WT_CHECK(t, expectedMounted == 7);
    WT_CHECK(t, stats.totalSubmitted == 16);
    WT_CHECK(t, stats.totalMounted == 16);
    WT_CHECK(t, stats.totalUnmounted == 9);
    WT_CHECK(t, stats.totalIoFailed == 0 && stats.totalMountFailed == 0);
    WT_CHECK(t, stats.stateCounts[static_cast<int>(CellState::Mounted)] == 7);
    WT_CHECK(t, stats.stateCounts[static_cast<int>(CellState::Unloaded)] == 9);
    WT_CHECK(t, stats.stateCounts[static_cast<int>(CellState::IoInFlight)] == 0);
    WT_CHECK(t, stats.stateCounts[static_cast<int>(CellState::Decoded)] == 0);
    WT_CHECK(t, stats.stateCounts[static_cast<int>(CellState::Mounting)] == 0);
    WT_CHECK(t, stats.stateCounts[static_cast<int>(CellState::Unloading)] == 0);
    WT_CHECK(t, stats.pendingIoResults == 0 && stats.mountQueue == 0 && stats.unmountQueue == 0);
    WT_CHECK(t, stats.peakEntitiesMountedPerFrame <= cfg.budget.entitiesPerFrame);
    WT_CHECK(t, stats.peakGpuResourcesPerFrame <= cfg.budget.gpuResourcesPerFrame);
    WT_CHECK(t, stats.peakPackagesHarvestedPerFrame <= cfg.budget.packagesPerFrame);
    WT_CHECK(t, sawMounting);
    WT_CHECK(t, host.MountedEntityCount() == 21);
    WT_CHECK(t, scene.EntityCount() == 21);
    WT_CHECK(t, host.MountedCells().size() == 7);
    WT_CHECK(t, host.IsDirty(CellCoord{0, 0}) && host.Scheduler().IsPinned(CellCoord{0, 0}));

    for (const CellCoord coord : {CellCoord{0, 0}, CellCoord{7, 0}, CellCoord{5, 1}}) {
        const std::string xs = std::to_string(coord.x);
        const std::string ys = std::to_string(coord.y);
        Entity* root = scene.FindByName("cell_" + xs + "_" + ys);
        Entity* prop = scene.FindByName("Prop_" + xs + "_" + ys);
        Entity* tag = scene.FindByName("Tag_" + xs + "_" + ys);
        const u64 propUid = temp.propUid.at(coord);
        WT_CHECK(t, root != nullptr && root->tag == "world_cell");
        WT_CHECK(t, prop != nullptr && prop->uid == propUid && prop->Get<SpriteRenderer>() != nullptr);
        WT_CHECK(t, tag != nullptr && tag->uid == propUid + 1);
        WT_CHECK(t, root != nullptr && prop != nullptr && tag != nullptr &&
                       prop->transform.GetParent() == &root->transform &&
                       tag->transform.GetParent() == &prop->transform);
    }
    WT_CHECK(t, g_SinkWarns == warnBefore);
    WT_CHECK(t, g_SinkErrors == errBefore);

    host.Close();
    WT_CHECK(t, !host.IsOpen());
    WT_CHECK(t, scene.EntityCount() == 0);
    WT_CHECK(t, host.MountedEntityCount() == 0 && host.MountedCells().empty());
    WT_CHECK(t, host.Stats().cellCount == 0);
    WT_CHECK(t, !host.IsDirty(CellCoord{0, 0}));
    Log::SetLevel(LogLevel::Off);

    for (const std::string& path : temp.packages) {
        (void)FileSystem::RemoveFile(path);
    }
    (void)FileSystem::RemoveFile(temp.worldPath);
    bool clean = true;
    for (const std::string& path : temp.packages) {
        clean = clean && !FileSystem::Exists(path);
    }
    clean = clean && !FileSystem::Exists(temp.worldPath);
    WT_CHECK(t, clean);
}

} // namespace

int RunStreamSelfTest() {
    const LogLevel savedLevel = Log::GetLevel();
    g_SinkErrors = 0;
    g_SinkWarns = 0;
    Log::AddSink(&SelfTestSink, nullptr);
    Log::SetLevel(LogLevel::Off);

    TestContext t;
    TestSchedulerStraightTraverse(t);
    TestSchedulerJitter(t);
    TestSchedulerTeleport(t);
    TestSchedulerHysteresisDelayAndPinned(t);
    TestSchedulerCooldownAndBudgets(t);
    TestSchedulerBudgetOneConvergence(t);
    TestCellIO(t);
    TestWorldHostTraverse(t);

    Log::RemoveSink(&SelfTestSink, nullptr);
    Log::SetLevel(savedLevel);
    std::printf(
        "[StreamSelfTest] StreamScheduler/CellIO/WorldHost checks=%d failures=%d\n",
        t.checks, t.failures);
    std::printf("[StreamSelfTest] %s\n", t.failures == 0 ? "PASS" : "FAIL");
    return t.failures;
}

} // namespace gs::editor
