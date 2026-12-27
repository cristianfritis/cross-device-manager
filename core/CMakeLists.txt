find_package(spdlog CONFIG REQUIRED)
find_package(nlohmann_json CONFIG REQUIRED)
find_package(tl-expected CONFIG REQUIRED)
find_package(Threads REQUIRED)

# version.hpp is configure-generated so the semver stays single-sourced in the
# root project() call (release-versioning spec).
configure_file(include/devmgr/core/version.hpp.in
               ${CMAKE_CURRENT_BINARY_DIR}/generated/include/devmgr/core/version.hpp @ONLY)

add_library(devmgr_core
    src/models.cpp
    src/identity.cpp
    src/refusing_backends.cpp
    src/device_presentation.cpp
    src/device_grouping.cpp
    src/device_detail_fields.cpp
    src/device_json.cpp
    src/diagnostics.cpp
    src/diagnostic_report.cpp
    src/hardware_history.cpp
    src/kernel_log.cpp
    src/backend_wording.cpp
    src/criticality.cpp
    src/snapshot_models.cpp
    src/snapshot_json.cpp
    src/snapshot_diff.cpp
    src/snapshot_history.cpp
    src/snapshot_presentation.cpp
    src/sha256.cpp
    src/logging.cpp
    src/task_scheduler.cpp
    src/delayed_scheduler.cpp
    src/critical_device_guard.cpp
    src/device_key.cpp
    src/terminal_width.cpp
)
target_include_directories(devmgr_core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include
                                              ${CMAKE_CURRENT_BINARY_DIR}/generated/include)
target_link_libraries(devmgr_core
    PUBLIC spdlog::spdlog nlohmann_json::nlohmann_json tl::expected Threads::Threads)
target_compile_features(devmgr_core PUBLIC cxx_std_20)
