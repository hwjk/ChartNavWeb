#include "server/ChartRenderService.h"

#include "core/FileUtil.h"
#include "server/ImageCodec.h"
#include "server/Log.h"

#include <windows.h>
#include <objbase.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <system_error>

namespace chartnav {
namespace {

std::string fnvHex(const std::string& text) {
    std::uint64_t hash = 1469598103934665603ull;
    for (const unsigned char byte : text) {
        hash ^= byte;
        hash *= 1099511628211ull;
    }
    char buffer[32];
    std::snprintf(buffer, sizeof(buffer), "%016llx", static_cast<unsigned long long>(hash));
    return buffer;
}

ChartRenderService::Result readyResult(std::shared_ptr<const ChartImageData> image) {
    std::promise<std::shared_ptr<const ChartImageData>> promise;
    promise.set_value(std::move(image));
    return promise.get_future().share();
}

}  // namespace

ChartRenderService::ChartRenderService() = default;

ChartRenderService::~ChartRenderService() {
    stop();
}

void ChartRenderService::start(std::filesystem::path pdfiumPath, std::size_t cacheLimitBytes) {
    if (started_) {
        return;
    }
    pdfiumPath_ = std::move(pdfiumPath);
    cacheLimitBytes_ = std::max<std::size_t>(cacheLimitBytes, 8ull * 1024 * 1024);
    stopping_ = false;
    started_ = true;
    worker_ = std::thread([this] { workerMain(); });
}

void ChartRenderService::stop() {
    if (!started_) {
        return;
    }
    {
        std::lock_guard lock(mutex_);
        stopping_ = true;
        for (auto& entry : pending_) {
            entry.second->promise.set_value(nullptr);
        }
        pending_.clear();
        queue_.clear();
    }
    condition_.notify_all();
    if (worker_.joinable()) {
        worker_.join();
    }
    started_ = false;
    pdfAvailable_.store(false, std::memory_order_relaxed);
}

ChartRenderService::Result ChartRenderService::request(const std::filesystem::path& path,
                                                       bool pdf, int page, int maxWidth,
                                                       std::string& error) {
    error.clear();
    if (!started_) {
        error = "渲染服务未启动";
        return readyResult(nullptr);
    }
    std::error_code ec;
    const auto size = std::filesystem::file_size(path, ec);
    if (ec) {
        error = "航图文件不可用";
        return readyResult(nullptr);
    }
    const auto mtime = std::filesystem::last_write_time(path, ec);
    if (ec) {
        error = "航图文件不可用";
        return readyResult(nullptr);
    }
    const int width = std::clamp(maxWidth, 512, 4096);
    const int clampedPage = std::max(0, page);
    const std::string key = fsutil::pathToUtf8(path) + "|" + std::to_string(size) + "|" +
                            std::to_string(mtime.time_since_epoch().count()) + "|" +
                            std::to_string(clampedPage) + "|" + std::to_string(width);
    const std::string etag = "\"" + fnvHex(key) + "\"";

    std::lock_guard lock(mutex_);
    if (stopping_) {
        error = "渲染服务正在关闭";
        return readyResult(nullptr);
    }
    if (const auto it = cacheIndex_.find(key); it != cacheIndex_.end()) {
        ++hits_;
        // Move to the front of the LRU list without rebuilding the entry.
        lru_.splice(lru_.begin(), lru_, it->second);
        return readyResult(it->second->image);
    }
    if (const auto it = pending_.find(key); it != pending_.end()) {
        return it->second->future;
    }

    auto job = std::make_shared<Job>();
    job->path = path;
    job->pdf = pdf;
    job->page = clampedPage;
    job->maxWidth = width;
    job->cacheKey = key;
    job->etag = etag;
    job->future = job->promise.get_future().share();
    pending_.emplace(key, job);
    queue_.push_back(job);
    ++misses_;
    condition_.notify_one();
    return job->future;
}

void ChartRenderService::insertCacheLocked(
    const std::string& key, const std::shared_ptr<const ChartImageData>& image) {
    const std::size_t bytes = image->bytes.size();
    if (bytes > cacheLimitBytes_) {
        return;
    }
    lru_.push_front(CacheEntry{key, image});
    cacheIndex_[key] = lru_.begin();
    cacheBytes_ += bytes;
    while (cacheBytes_ > cacheLimitBytes_ && !lru_.empty()) {
        const auto& last = lru_.back();
        cacheBytes_ -= last.image->bytes.size();
        cacheIndex_.erase(last.key);
        lru_.pop_back();
        ++evictions_;
    }
}

void ChartRenderService::workerMain() {
    const HRESULT comResult = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    const bool comInitialized = SUCCEEDED(comResult);
    if (!comInitialized) {
        logError("Chart renderer COM initialization failed");
    }

    PdfRenderer pdfRenderer;
    if (!pdfRenderer.load(pdfiumPath_)) {
        pdfAvailable_.store(false, std::memory_order_relaxed);
        logWarn("pdfium.dll could not be loaded from %s; PDF charts are unavailable",
                fsutil::pathToUtf8(pdfiumPath_).c_str());
    } else {
        pdfAvailable_.store(true, std::memory_order_relaxed);
        logInfo("pdfium loaded from %s", fsutil::pathToUtf8(pdfiumPath_).c_str());
    }

    while (true) {
        std::shared_ptr<Job> job;
        {
            std::unique_lock lock(mutex_);
            condition_.wait(lock, [&] { return stopping_ || !queue_.empty(); });
            if (stopping_) {
                break;
            }
            job = std::move(queue_.front());
            queue_.pop_front();
        }

        const auto started = std::chrono::steady_clock::now();
        std::string renderError;
        std::shared_ptr<const ChartImageData> image;
        try {
            image = renderJob(*job, pdfRenderer, renderError);
        } catch (const std::exception& ex) {
            renderError = ex.what();
        } catch (...) {
            renderError = "unknown rendering failure";
        }
        const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
                                 std::chrono::steady_clock::now() - started)
                                 .count();

        std::lock_guard lock(mutex_);
        pending_.erase(job->cacheKey);
        ++renders_;
        lastRenderMs_ = static_cast<std::uint64_t>(std::max<std::int64_t>(elapsed, 0));
        if (image) {
            lastWidth_ = image->width;
            lastHeight_ = image->height;
            insertCacheLocked(job->cacheKey, image);
        } else {
            ++failures_;
            lastError_ = renderError;
            logWarn("Chart render failed for %s: %s", fsutil::pathToUtf8(job->path).c_str(),
                    renderError.c_str());
        }
        job->promise.set_value(image);
    }

    if (comInitialized) {
        CoUninitialize();
    }
}

std::shared_ptr<const ChartImageData> ChartRenderService::renderJob(const Job& job,
                                                                   PdfRenderer& pdfRenderer,
                                                                   std::string& error) {
    BitmapRgba bitmap;
    int pageCount = 1;
    bool ok = false;
    if (job.pdf) {
        // The renderer holds thread-local pdfium state, so it is created and
        // destroyed on this worker thread only.
        if (!pdfRenderer.available()) {
            error = "PDF 渲染组件不可用 (pdfium.dll 缺失)";
            return nullptr;
        }
        ok = pdfRenderer.renderPage(job.path, job.page, job.maxWidth, bitmap, pageCount, error);
    } else {
        ok = decodeImageToRgba(job.path, job.maxWidth, bitmap, error);
    }
    if (!ok) {
        return nullptr;
    }

    auto image = std::make_shared<ChartImageData>();
    image->width = bitmap.width;
    image->height = bitmap.height;
    image->pageCount = pageCount;
    image->etag = job.etag;
    const bool encoded = job.pdf ? encodePng(bitmap, image->bytes, error)
                                 : encodeJpeg(bitmap, 90, image->bytes, error);
    if (!encoded) {
        return nullptr;
    }
    image->contentType = job.pdf ? "image/png" : "image/jpeg";
    return image;
}

ChartRenderStats ChartRenderService::stats() const {
    std::lock_guard lock(mutex_);
    ChartRenderStats stats;
    stats.cacheBytes = cacheBytes_;
    stats.cacheEntries = lru_.size();
    stats.hits = hits_;
    stats.misses = misses_;
    stats.renders = renders_;
    stats.failures = failures_;
    stats.evictions = evictions_;
    stats.pdfAvailable = pdfAvailable_.load(std::memory_order_relaxed);
    stats.lastRenderMs = lastRenderMs_;
    stats.lastWidth = lastWidth_;
    stats.lastHeight = lastHeight_;
    return stats;
}

std::string ChartRenderService::lastRenderError() const {
    std::lock_guard lock(mutex_);
    return lastError_;
}

}  // namespace chartnav