#pragma once

#include <filesystem>
#include <string>

namespace chartnav {

// Writes a small set of demo charts for ZBAD/ZBAA (PNG airport, taxi, SID,
// STAR, approach plates plus a two-page PDF) so the browser UI can be tested
// without X-Plane. The caller must have COM initialized for WIC.
bool generateDemoCharts(const std::filesystem::path& chartsDir, std::string& error);

}  // namespace chartnav