#include "server/AirportSource.h"

#include "server/Log.h"

namespace chartnav {

AirportDatabaseSource::AirportDatabaseSource(std::filesystem::path xplaneRoot,
                                             std::filesystem::path cachePath)
    : root_(std::move(xplaneRoot)), cachePath_(std::move(cachePath)) {}

AirportDatabaseSource::~AirportDatabaseSource() {
    database_.shutdown();
}

void AirportDatabaseSource::ensureStarted() {
    std::call_once(startFlag_, [this] {
        database_.setCachePath(cachePath_);
        logInfo("Indexing airport data under %s", root_.string().c_str());
        database_.start(root_);
    });
}

bool AirportDatabaseSource::ready() const {
    return database_.ready();
}

std::string AirportDatabaseSource::status() const {
    return database_.status();
}

std::shared_ptr<const AirportInfo> AirportDatabaseSource::get(std::string_view icao,
                                                              std::string& error) {
    ensureStarted();
    return database_.getAirport(icao, error);
}

}  // namespace chartnav