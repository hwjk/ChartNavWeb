#pragma once

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <future>
#include <list>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

namespace chartnav {

class PdfRenderer;

struct ChartImageData {
    std::vector<std::uint8_t> bytes;
    std::string contentType;
    int width = 0;
    int height = 0;
    int pageCount = 1;
    std::string etag;
};

struct ChartRenderStats {
    std::size_t cacheBytes = 0;
    std::size_t cacheEntries = 0;
    std::uint64_t hits = 0;
    std::uint64_t misses = 0;
    std::uint64_t renders = 0;
    std::uint64_t failures = 0;
    std::uint64_t evictions = 0;
    bool pdfAvailable = false;
    std::uint64_t lastRenderMs = 0;
    int lastWidth = 0;
    int lastHeight = 0;
};

// Renders chart pages to a browser-friendly image on one background thread.
// Concurrent requests for the same page share one render. Encoded pages are
// kept in an LRU byte cache; eviction only costs a re-render, never data.
class ChartRenderService {
public:
    using Result = std::shared_future<std::shared_ptr<const ChartImageData>>;

    ChartRenderService();
    ~ChartRenderService();

    ChartRenderService(const ChartRenderService&) = delete;
    ChartRenderService& operator=(const ChartRenderService&) = delete;

    void start(std::filesystem::path pdfiumPath, std::size_t cacheLimitBytes);
    void stop();
    bool started() const { return started_; }
    bool pdfAvailable() const { return pdfAvailable_.load(std::memory_order_relaxed); }

    // `maxWidth` is the long edge in pixels. `error` is set only for requests
    // that cannot be queued (missing file, service stopped); render failures
    // surface as a null result.
    Result request(const std::filesystem::path& path, bool pdf, int page, int maxWidth,
                   std::string& error);
    ChartRenderStats stats() const;
    std::string lastRenderError() const;

private:
    struct Job {
        std::filesystem::path path;
        bool pdf = false;
        int page = 0;
        int maxWidth = 0;
        std::string cacheKey;
        std::string etag;
        std::promise<std::shared_ptr<const ChartImageData>> promise;
        std::shared_future<std::shared_ptr<const ChartImageData>> future;
    };

    struct CacheEntry {
        std::string key;
        std::shared_ptr<const ChartImageData> image;
    };

    void workerMain();
    std::shared_ptr<const ChartImageData> renderJob(const Job& job, PdfRenderer& pdfRenderer,
                                                    std::string& error);
    void insertCacheLocked(const std::string& key,
                           const std::shared_ptr<const ChartImageData>& image);

    std::filesystem::path pdfiumPath_;
    std::thread worker_;
    mutable std::mutex mutex_;
    std::condition_variable condition_;
    std::deque<std::shared_ptr<Job>> queue_;
    std::unordered_map<std::string, std::shared_ptr<Job>> pending_;

    std::list<CacheEntry> lru_;
    std::unordered_map<std::string, std::list<CacheEntry>::iterator> cacheIndex_;
    std::size_t cacheBytes_ = 0;
    std::size_t cacheLimitBytes_ = 0;

    bool started_ = false;
    bool stopping_ = false;
    std::atomic<bool> pdfAvailable_{false};

    std::uint64_t hits_ = 0;
    std::uint64_t misses_ = 0;
    std::uint64_t renders_ = 0;
    std::uint64_t failures_ = 0;
    std::uint64_t evictions_ = 0;
    std::uint64_t lastRenderMs_ = 0;
    int lastWidth_ = 0;
    int lastHeight_ = 0;
    std::string lastError_;
};

}  // namespace chartnav