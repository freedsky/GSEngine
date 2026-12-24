#pragma once

#include <condition_variable>
#include <cstddef>
#include <deque>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include "assets/Image.h"

namespace gs {

class ResourceManager;

// 一张已解码（CPU 侧）的图片结果。
struct DecodedImage {
    std::string key;  // 缓存键（纹理上传用）
    std::string path; // 源路径
    bool ok = false;
    Image image;
};

// ---- AsyncLoader（T2-B+ 异步解码）------------------------------------------
// 后台线程池 **只做 CPU 解码**（StbImageLoader 线程安全）；GPU 上传由主线程在 Pump 后
// 通过 UploadCompleted 完成——严格遵守引擎"单设备、单线程"约定（后台绝不碰图形 API）。
//
// 解码函数可注入（默认走 assets::LoadImage），便于脱机单测与替换为自定义解码。
// 生命周期：宿主须在图形后端销毁前 Shutdown()/析构（join 所有 worker）。
class AsyncLoader {
public:
    using DecodeFn = std::function<std::optional<Image>(const std::string& path)>;

    // workerCount<1 视为 1；decodeFn 为空时使用默认 assets::LoadImage(path, 4)。
    explicit AsyncLoader(int workerCount = 1, DecodeFn decodeFn = {});
    ~AsyncLoader();

    AsyncLoader(const AsyncLoader&) = delete;
    AsyncLoader& operator=(const AsyncLoader&) = delete;

    // 提交一个解码任务（后台线程执行）。
    void Submit(std::string key, std::string path);

    // 主线程：取走所有已完成的解码结果（非阻塞）。
    [[nodiscard]] std::vector<DecodedImage> Pump();

    // 主线程：Pump 后在主线程把解码结果上传为纹理（LoadTextureFromImage）；
    // 返回成功上传的数量。无图形设备时返回 0（但会消费掉结果）。
    std::size_t UploadCompleted(ResourceManager& resources);

    [[nodiscard]] std::size_t Pending() const;  // 队列中未取任务数
    [[nodiscard]] std::size_t InFlight() const; // 正在解码的任务数

    void Shutdown();

private:
    void WorkerLoop();

    struct Job {
        std::string key;
        std::string path;
    };

    DecodeFn m_Decode;
    mutable std::mutex m_Mutex;
    std::condition_variable m_Cv;
    std::deque<Job> m_Jobs;
    std::vector<DecodedImage> m_Done;
    std::vector<std::thread> m_Workers;
    bool m_Stop = false;
    std::size_t m_Active = 0;
};

} // namespace gs
