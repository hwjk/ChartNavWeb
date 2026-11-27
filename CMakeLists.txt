cmake_minimum_required(VERSION 3.24)

project(ChartNavWeb VERSION 1.1.0 LANGUAGES C CXX)

if(NOT WIN32)
    message(FATAL_ERROR "ChartNav Web targets X-Plane 11.20+ / X-Plane 12 on Windows (x64).")
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

option(CHARTNAV_BUILD_TESTS "Build the headless test suite" ON)
option(CHARTNAV_BUILD_PLUGIN "Build the X-Plane plugin target" ON)
option(CHARTNAV_BUILD_TOOLS "Build the standalone demo server" ON)

set(XPSDK_DIR "${CMAKE_CURRENT_SOURCE_DIR}/third_party/xplane-sdk")
set(PDFium_DIR "${CMAKE_CURRENT_SOURCE_DIR}/third_party/pdfium")
set(MBEDTLS_DIR "${CMAKE_CURRENT_SOURCE_DIR}/third_party/mbedtls")

# Vendored, statically linked TLS backend for the LAN HTTPS listener. Only the
# library sources are needed; the upstream programs/tests/framework are not
# shipped.
file(GLOB MBEDTLS_SOURCES CONFIGURE_DEPENDS "${MBEDTLS_DIR}/library/*.c")
add_library(chartnav_mbedtls STATIC ${MBEDTLS_SOURCES})
target_include_directories(chartnav_mbedtls
    PUBLIC "${MBEDTLS_DIR}/include"
    PRIVATE "${MBEDTLS_DIR}/library"
)
target_compile_definitions(chartnav_mbedtls PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX)
if(MSVC)
    target_compile_options(chartnav_mbedtls PRIVATE /W1 /utf-8 /MP)
endif()

add_library(chartnav_core STATIC
    src/core/Geo.cpp
    src/core/Calibration.cpp
    src/core/FileUtil.cpp
    src/core/JsonFile.cpp
    src/core/ChartLibrary.cpp
    src/core/AptDat.cpp
    src/core/TelemetryIpc.cpp
)
target_include_directories(chartnav_core PUBLIC
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
    "${CMAKE_CURRENT_SOURCE_DIR}/third_party"
)
target_compile_definitions(chartnav_core PUBLIC WIN32_LEAN_AND_MEAN NOMINMAX UNICODE _UNICODE)
target_compile_options(chartnav_core PRIVATE /W4 /permissive- /utf-8 /Zc:__cplusplus /EHsc)

add_library(chartnav_server STATIC
    src/server/AirportSource.cpp
    src/server/ChartRenderService.cpp
    src/server/ImageCodec.cpp
    src/server/Log.cpp
    src/server/NetworkInfo.cpp
    src/server/ServerStack.cpp
    src/server/Telemetry.cpp
    src/server/TelemetryReceiver.cpp
    src/server/TlsCertificate.cpp
    src/server/WebConfig.cpp
    src/server/WebServer.cpp
)
target_include_directories(chartnav_server PUBLIC
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
    "${CMAKE_CURRENT_SOURCE_DIR}/third_party"
)
target_include_directories(chartnav_server SYSTEM PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/third_party/cpp-httplib"
    "${PDFium_DIR}/include"
)
target_compile_definitions(chartnav_server PUBLIC
    WIN32_LEAN_AND_MEAN NOMINMAX UNICODE _UNICODE _WIN32_WINNT=0x0A00
    CPPHTTPLIB_MBEDTLS_SUPPORT
)
target_compile_options(chartnav_server PRIVATE /W4 /permissive- /utf-8 /Zc:__cplusplus /EHsc)
target_link_libraries(chartnav_server PUBLIC
    chartnav_core
    chartnav_mbedtls
    ws2_32
    ole32
    windowscodecs
    iphlpapi
    psapi
    shell32
    user32
    advapi32
    crypt32
    bcrypt
)

if(CHARTNAV_BUILD_PLUGIN)
add_library(chartnav_plugin SHARED
    src/plugin/plugin.cpp
    src/plugin/XpService.cpp
    src/server/Log.cpp
)
target_include_directories(chartnav_plugin PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
    "${XPSDK_DIR}/CHeaders/XPLM"
)
target_compile_definitions(chartnav_plugin PRIVATE
    APL=0 IBM=1 LIN=0
    # 3.0.1 is the API level of X-Plane 11.20; nothing newer is used, so the
    # same binary loads in X-Plane 11.20+ and X-Plane 12.
    XPLM200 XPLM210 XPLM300 XPLM301
    WIN32_LEAN_AND_MEAN NOMINMAX UNICODE _UNICODE
    CHARTNAV_VERSION="${PROJECT_VERSION}"
)
target_compile_options(chartnav_plugin PRIVATE /W4 /permissive- /utf-8 /Zc:__cplusplus /EHsc)
target_link_libraries(chartnav_plugin PRIVATE
    chartnav_core
    ws2_32
    "${XPSDK_DIR}/Libraries/Win/XPLM_64.lib"
)
set_target_properties(chartnav_plugin PROPERTIES
    PREFIX ""
    SUFFIX ".xpl"
    OUTPUT_NAME "win"
)
endif()

if(CHARTNAV_BUILD_TOOLS)
add_executable(chartnav_serve
    src/demo/serve_main.cpp
    src/demo/DemoWorld.cpp
    src/demo/DemoCharts.cpp
)
target_compile_definitions(chartnav_serve PRIVATE
    CHARTNAV_VERSION="${PROJECT_VERSION}"
    CHARTNAV_PDFIUM_BUILD_PATH="${PDFium_DIR}/pdfium.dll"
    CHARTNAV_WEB_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/web"
)
target_compile_options(chartnav_serve PRIVATE /W4 /permissive- /utf-8 /Zc:__cplusplus /EHsc)
target_link_libraries(chartnav_serve PRIVATE chartnav_server)
endif()

if(CHARTNAV_BUILD_TESTS)
enable_testing()
add_executable(chartnav_tests
    src/tests/test_main.cpp
    src/tests/test_geo.cpp
    src/tests/test_calibration.cpp
    src/tests/test_charts.cpp
    src/tests/test_apt.cpp
    src/tests/test_server.cpp
)
target_compile_definitions(chartnav_tests PRIVATE
    CHARTNAV_PDFIUM_PATH="${PDFium_DIR}/pdfium.dll"
    CHARTNAV_WEB_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/web"
)
target_compile_options(chartnav_tests PRIVATE /W4 /permissive- /utf-8 /Zc:__cplusplus /EHsc)
target_link_libraries(chartnav_tests PRIVATE chartnav_server)
add_test(NAME chartnav_web_tests COMMAND chartnav_tests)
endif()

# Ready-to-copy package: the whole "ChartNav Web" folder goes to
# Resources/plugins. The plugin finds Charts/, Data/ and web/ relative to the
# .xpl directory's parent, so renaming 64 to win_x64 keeps working.
install(TARGETS chartnav_plugin RUNTIME DESTINATION "ChartNav Web/64")
if(CHARTNAV_BUILD_TOOLS)
install(TARGETS chartnav_serve RUNTIME DESTINATION "ChartNav Web/tools")
install(FILES "${PDFium_DIR}/pdfium.dll" DESTINATION "ChartNav Web/tools")
endif()
install(DIRECTORY web/ DESTINATION "ChartNav Web/web")
install(FILES README.md 使用教程.md 操作手册.md CHANGELOG.md THIRD_PARTY_NOTICES.md LICENSE
        DESTINATION "ChartNav Web" OPTIONAL)
install(FILES Charts/README.txt DESTINATION "ChartNav Web/Charts")
install(FILES Data/README.txt DESTINATION "ChartNav Web/Data")
install(DIRECTORY tools/ DESTINATION "ChartNav Web/tools")