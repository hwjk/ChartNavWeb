#pragma once

#include "core/AptDat.h"

#include <cstddef>
#include <filesystem>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>

namespace chartnav {

class IAirportSource {
public:
    virtual ~IAirportSource() = default;

    // Lazy start is allowed; ensureStarted() must be safe to call repeatedly.
    virtual void ensureStarted() {}
    virtual bool ready() const = 0;
    virtual std::string status() const = 0;
    virtual std::shared_ptr<const AirportInfo> get(std::string_view icao,
                                                   std::string& error) = 0;
    virtual std::size_t count() const { return 0; }
};

// Indexes (or reuses the cached index of) X-Plane's apt.dat files. The first
// run has to scan the installed scenery; later runs load the index cache.
class AirportDatabaseSource : public IAirportSource {
public:
    explicit AirportDatabaseSource(std::filesystem::path xplaneRoot,
                                   std::filesystem::path cachePath = {});
    ~AirportDatabaseSource() override;

    AirportDatabaseSource(const AirportDatabaseSource&) = delete;
    AirportDatabaseSource& operator=(const AirportDatabaseSource&) = delete;

    void ensureStarted() override;
    bool ready() const override;
    std::string status() const override;
    std::shared_ptr<const AirportInfo> get(std::string_view icao,
                                           std::string& error) override;
    std::size_t airportCount() const { return database_.airportCount(); }
    std::size_t count() const override { return database_.airportCount(); }

private:
    std::filesystem::path root_;
    std::filesystem::path cachePath_;
    AirportDatabase database_;
    mutable std::once_flag startFlag_;
};

}  // namespace chartnav