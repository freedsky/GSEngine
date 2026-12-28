#include "foundation/World/CellIO.h"

#include <utility>

#include "platform/FileSystem.h"

namespace gs {
namespace {

bool DefaultRead(const std::string& path, std::vector<u8>& out, std::string& error) {
    const auto bytes = FileSystem::ReadBinary(path);
    if (!bytes.has_value()) {
        error = "读取包文件失败: " + path;
        return false;
    }
    out = *bytes;
    return true;
}

bool DefaultParse(const std::vector<u8>& bytes, CellPackage& out, std::string& error) {
    return CellPackage::Decode(bytes, out, &error);
}

} // namespace

CellIO::CellIO(int workerCount, ReadFn readFn, ParseFn parseFn)
    : m_Read(std::move(readFn)), m_Parse(std::move(parseFn)) {
    if (!m_Read) {
        m_Read = &DefaultRead;
    }
    if (!m_Parse) {
        m_Parse = &DefaultParse;
    }
    if (workerCount < 1) {
        workerCount = 1;
    }
    m_Workers.reserve(static_cast<usize>(workerCount));
    for (int i = 0; i < workerCount; ++i) {
        m_Workers.emplace_back([this]() { WorkerLoop(); });
    }
}

CellIO::~CellIO() { Shutdown(); }

void CellIO::Submit(CellCoord coord, std::string path) {
    {
        std::lock_guard<std::mutex> lock(m_Mutex);
        if (m_Stop) {
            return;
        }
        const u64 seq = m_NextSeq++;
        Job job;
        job.seq = seq;
        job.coord = coord;
        job.path = std::move(path);
        m_Jobs.push_back(std::move(job));
    }
    m_Cv.notify_one();
}

std::vector<CellIoResult> CellIO::Pump() {
    std::vector<CellIoResult> out;
    std::lock_guard<std::mutex> lock(m_Mutex);
    for (;;) {
        const auto it = m_Done.find(m_NextEmitSeq);
        if (it == m_Done.end()) {
            break;
        }
        out.push_back(std::move(it->second));
        m_Done.erase(it);
        ++m_NextEmitSeq;
    }
    return out;
}

usize CellIO::Pending() const {
    std::lock_guard<std::mutex> lock(m_Mutex);
    return m_Jobs.size();
}

usize CellIO::InFlight() const {
    std::lock_guard<std::mutex> lock(m_Mutex);
    return m_Active;
}

usize CellIO::Completed() const {
    std::lock_guard<std::mutex> lock(m_Mutex);
    return m_Done.size();
}

void CellIO::Shutdown() {
    {
        std::lock_guard<std::mutex> lock(m_Mutex);
        if (m_Stop && m_Workers.empty()) {
            return;
        }
        m_Stop = true;
    }
    m_Cv.notify_all();
    for (std::thread& worker : m_Workers) {
        if (worker.joinable()) {
            worker.join();
        }
    }
    m_Workers.clear();
}

void CellIO::WorkerLoop() {
    for (;;) {
        Job job;
        {
            std::unique_lock<std::mutex> lock(m_Mutex);
            m_Cv.wait(lock, [this]() { return m_Stop || !m_Jobs.empty(); });
            if (m_Stop && m_Jobs.empty()) {
                return;
            }
            job = std::move(m_Jobs.front());
            m_Jobs.pop_front();
            ++m_Active;
        }

        CellIoResult result;
        result.coord = job.coord;
        result.path = job.path;
        std::vector<u8> bytes;
        std::string error;
        if (m_Read(job.path, bytes, error)) {
            result.ok = m_Parse(bytes, result.package, error);
        }
        if (!result.ok && result.error.empty()) {
            result.error = error.empty() ? std::string{"未知错误"} : std::move(error);
        }

        {
            std::lock_guard<std::mutex> lock(m_Mutex);
            m_Done.emplace(job.seq, std::move(result));
            --m_Active;
        }
    }
}

} // namespace gs
