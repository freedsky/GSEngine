#include "foundation/AsyncLoader.h"

#include <utility>

#include "assets/loaders/StbImageLoader.h"
#include "foundation/ResourceManager.h"

namespace gs {

AsyncLoader::AsyncLoader(int workerCount, DecodeFn decodeFn) : m_Decode(std::move(decodeFn)) {
    if (!m_Decode) {
        m_Decode = [](const std::string& path) { return LoadImage(path, 4); };
    }
    if (workerCount < 1) {
        workerCount = 1;
    }
    m_Workers.reserve(static_cast<std::size_t>(workerCount));
    for (int i = 0; i < workerCount; ++i) {
        m_Workers.emplace_back([this]() { WorkerLoop(); });
    }
}

AsyncLoader::~AsyncLoader() {
    Shutdown();
}

void AsyncLoader::Submit(std::string key, std::string path) {
    {
        std::lock_guard<std::mutex> lock(m_Mutex);
        m_Jobs.push_back(Job{std::move(key), std::move(path)});
    }
    m_Cv.notify_one();
}

std::vector<DecodedImage> AsyncLoader::Pump() {
    std::vector<DecodedImage> out;
    {
        std::lock_guard<std::mutex> lock(m_Mutex);
        out.swap(m_Done);
    }
    return out;
}

std::size_t AsyncLoader::UploadCompleted(ResourceManager& resources) {
    const std::vector<DecodedImage> done = Pump();
    std::size_t uploaded = 0;
    for (const DecodedImage& item : done) {
        if (!item.ok || item.image.Empty()) {
            continue;
        }
        if (resources.LoadTextureFromImage(item.key, item.image) != nullptr) {
            ++uploaded;
        }
    }
    return uploaded;
}

std::size_t AsyncLoader::Pending() const {
    std::lock_guard<std::mutex> lock(m_Mutex);
    return m_Jobs.size();
}

std::size_t AsyncLoader::InFlight() const {
    std::lock_guard<std::mutex> lock(m_Mutex);
    return m_Active;
}

void AsyncLoader::Shutdown() {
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

void AsyncLoader::WorkerLoop() {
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

        std::optional<Image> decoded = m_Decode(job.path);

        {
            std::lock_guard<std::mutex> lock(m_Mutex);
            DecodedImage result;
            result.key = std::move(job.key);
            result.path = std::move(job.path);
            result.ok = decoded.has_value();
            if (decoded.has_value()) {
                result.image = std::move(*decoded);
            }
            m_Done.push_back(std::move(result));
            --m_Active;
        }
    }
}

} // namespace gs
