#pragma once

// ---- CellIO（M16.2 后台 cell 包读取 + 解析 worker）---------------------------
// 与 AsyncLoader 同构的模式：后台线程只做文件读 + GSCP 解码（纯 CPU/IO，不碰图形 API）；
// 主线程 Pump() 非阻塞取走已完成结果。读取与解析函数可注入，便于无文件单测。
//
// 回传序稳定：每个任务按提交序号（从 0 递增）编号，Pump 只按提交序号升序吐出
// 「连续已完成」的结果（序号小者未完成时，后续结果暂存等待，不越过它）——
// 多 worker 并发完成的先后不影响回传顺序，也不影响上层按 packagesPerFrame 收割的确定性。
//
// 生命周期：析构 / Shutdown 会 join 全部 worker 并排空任务队列；Shutdown 后 Submit 被忽略，
// Pump 仍可取走已完成结果。Shutdown 幂等。

#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "core/Types.h"
#include "foundation/World/CellPackage.h"
#include "foundation/World/WorldLayout.h"

namespace gs {

struct CellIoResult {
    CellCoord coord{};
    std::string path;
    bool ok = false;
    CellPackage package;
    std::string error;
};

class CellIO {
public:
    // 读取整文件：成功填 out 返回 true；失败返回 false 并写 error（不抛异常）。
    using ReadFn =
        std::function<bool(const std::string& path, std::vector<u8>& out, std::string& error)>;
    // 解析 GSCP 字节：成功填 out 返回 true；失败返回 false 并写 error。
    using ParseFn =
        std::function<bool(const std::vector<u8>& bytes, CellPackage& out, std::string& error)>;

    // workerCount < 1 视为 1；空回调走默认实现（FileSystem::ReadBinary / CellPackage::Decode）。
    explicit CellIO(int workerCount = 2, ReadFn readFn = {}, ParseFn parseFn = {});
    ~CellIO();

    CellIO(const CellIO&) = delete;
    CellIO& operator=(const CellIO&) = delete;

    // 提交一次「读文件 + 解析」任务（后台线程执行；可在任意线程调用；Shutdown 后忽略）。
    void Submit(CellCoord coord, std::string path);

    // 主线程：取走按提交序连续已完成的结果（非阻塞，稳定序）。
    [[nodiscard]] std::vector<CellIoResult> Pump();

    [[nodiscard]] usize Pending() const;   // 排队未开始
    [[nodiscard]] usize InFlight() const;  // 正在读/解析
    [[nodiscard]] usize Completed() const; // 已完成待取

    // 幂等：停止接收新任务，join 全部 worker（排空已入队任务后退出）。
    void Shutdown();

private:
    struct Job {
        u64 seq = 0;
        CellCoord coord{};
        std::string path;
    };

    void WorkerLoop();

    ReadFn m_Read;
    ParseFn m_Parse;
    mutable std::mutex m_Mutex;
    std::condition_variable m_Cv;
    std::deque<Job> m_Jobs;
    std::map<u64, CellIoResult> m_Done; // 按提交序号存放已完成结果
    u64 m_NextSeq = 0;
    u64 m_NextEmitSeq = 0;
    std::vector<std::thread> m_Workers;
    bool m_Stop = false;
    usize m_Active = 0;
};

} // namespace gs
