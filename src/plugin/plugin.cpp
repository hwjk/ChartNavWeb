#include "plugin/XpService.h"
#include "server/Log.h"

#include "XPLMDefs.h"
#include "XPLMPlugin.h"

#include <cstdio>
#include <memory>
#include <string>

namespace {

chartnav::XpService* g_service = nullptr;

void copyText(char* destination, std::size_t capacity, const char* text) {
    if (!destination || capacity == 0) {
        return;
    }
    std::snprintf(destination, capacity, "%s", text ? text : "");
}

}  // namespace

extern "C" {

#if defined(_WIN32)
#define CHARTNAV_EXPORT __declspec(dllexport)
#else
#define CHARTNAV_EXPORT
#endif

CHARTNAV_EXPORT int XPluginStart(char* outName, char* outSig, char* outDesc) {
    copyText(outName, 256, "ChartNav Web");
    copyText(outSig, 256, "chartnav.web");
    copyText(outDesc, 512,
             "X-Plane 11.20+/12 航图网页通讯插件：只向模拟器外的 ChartNav Web 服务器推送"
             "飞机位置等飞行数据，不托管网页、不打开任何窗口");

    try {
        auto service = std::make_unique<chartnav::XpService>();
        if (!service->start()) {
            return 0;
        }
        g_service = service.release();
        return 1;
    } catch (const std::exception& ex) {
        chartnav::logError("Unhandled startup exception: %s", ex.what());
        return 0;
    } catch (...) {
        chartnav::logError("Unhandled startup exception");
        return 0;
    }
}

CHARTNAV_EXPORT void XPluginStop() {
    try {
        if (g_service) {
            g_service->stop();
            delete g_service;
            g_service = nullptr;
        }
        chartnav::logInfo("Plugin stopped");
        chartnav::logShutdown();
    } catch (...) {
    }
}

CHARTNAV_EXPORT int XPluginEnable() {
    // No C++ exception may escape an exported entry point: X-Plane calls it
    // through a C boundary and an escaping exception terminates the sim.
    try {
        if (g_service) {
            g_service->enable();
        }
    } catch (const std::exception& ex) {
        chartnav::logError("Exception while enabling: %s", ex.what());
    } catch (...) {
        chartnav::logError("Unhandled exception while enabling");
    }
    return 1;
}

CHARTNAV_EXPORT void XPluginDisable() {
    try {
        if (g_service) {
            g_service->disable();
        }
    } catch (const std::exception& ex) {
        chartnav::logError("Exception while disabling: %s", ex.what());
    } catch (...) {
    }
}

CHARTNAV_EXPORT void XPluginReceiveMessage(XPLMPluginID from, int message, void* param) {
    (void)from;
    if (!g_service) {
        return;
    }
    try {
        if (message == XPLM_MSG_PLANE_LOADED) {
            if (param == nullptr || reinterpret_cast<std::intptr_t>(param) == 0) {
                g_service->onPlaneLoaded();
            }
        }
    } catch (const std::exception& ex) {
        chartnav::logError("Exception in plugin message handler: %s", ex.what());
    } catch (...) {
        chartnav::logError("Unhandled exception in plugin message handler");
    }
}

}  // extern "C"