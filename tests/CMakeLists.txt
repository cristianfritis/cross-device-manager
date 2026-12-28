find_package(GTest CONFIG REQUIRED)
include(GoogleTest)

add_executable(devmgr_tests
    unit/test_version.cpp
    unit/test_result.cpp
    unit/test_models.cpp
    unit/test_identity.cpp
    unit/test_refusing_backends.cpp
    unit/test_platform_backends.cpp
    unit/test_device_presentation.cpp
    unit/test_device_grouping.cpp
    unit/test_device_detail_fields.cpp
    unit/test_diagnostics.cpp
    unit/test_diagnostic_report.cpp
    unit/test_hardware_history.cpp
    unit/test_scoped_temp_dir.cpp
    unit/test_kernel_log.cpp
    unit/test_backend_wording.cpp
    unit/test_backend_parity.cpp
    unit/test_backend_status_vm.cpp
    unit/test_criticality.cpp
    unit/test_vm_criticality_accessors.cpp
    unit/test_snapshot_models.cpp
    unit/test_snapshot_json.cpp
    unit/test_snapshot_diff.cpp
    unit/test_snapshot_history.cpp
    unit/test_sha256.cpp
    unit/test_event_bus.cpp
    unit/test_logging.cpp
    unit/test_task_scheduler.cpp
    unit/test_delayed_scheduler.cpp
    unit/test_fake_pal.cpp
    unit/test_device_service.cpp
    unit/test_application_facade.cpp
    unit/test_application_facade_updates.cpp
    unit/test_device_list_vm.cpp
    unit/test_device_detail_vm.cpp
    unit/test_detail_document.cpp
    unit/test_hotplug_service.cpp
    unit/test_status_line_vm.cpp
    unit/test_critical_device_guard.cpp
    unit/test_device_key.cpp
    unit/test_disabled_overlay.cpp
    unit/test_modules_vm.cpp
    unit/test_update_models.cpp
    unit/test_updates_vm.cpp
    unit/test_snapshots_vm.cpp
    unit/test_terminal_width.cpp
    unit/test_tui_state_roles.cpp
)
target_link_libraries(devmgr_tests PRIVATE devmgr_core devmgr_app GTest::gtest GTest::gtest_main)
# ${CMAKE_SOURCE_DIR} reaches tui/src/state_roles.hpp — a toolkit-free header
# (no FTXUI), so the documented TUI colour table is unit-testable here.
target_include_directories(devmgr_tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_SOURCE_DIR})

# The Windows backend's DECISIONS — which property becomes which model field,
# which identifier prefix is which bus, when a hotplug callback may fire — live
# in platform-NEUTRAL sources on purpose (see platform/windows/CMakeLists.txt).
# Compiling those two files here, unconditionally, is what puts them under the
# Linux CI that gates this project: they are covered on every run, from captured
# property fixtures and a fake notification source, with no Windows machine
# involved. The Win32 half is not compiled here and cannot be.
target_include_directories(devmgr_tests PRIVATE ${CMAKE_SOURCE_DIR}/platform/windows/include)
target_sources(devmgr_tests PRIVATE
    ${CMAKE_SOURCE_DIR}/platform/windows/src/windows_device_mapper.cpp
    ${CMAKE_SOURCE_DIR}/platform/windows/src/windows_hotplug_monitor.cpp
    unit/test_windows_device_mapper.cpp
    unit/test_windows_hotplug_monitor.cpp)

if(DEVMGR_PLATFORM STREQUAL "windows")
    # The real Windows factory — the read-only guarantee is a property of which
    # objects it wires, so it can only be asserted where it is compiled.
    target_sources(devmgr_tests PRIVATE unit/test_windows_platform_backends.cpp)
    target_link_libraries(devmgr_tests PRIVATE devmgr_pal_windows)
endif()

if(DEVMGR_PLATFORM STREQUAL "linux")
    # Header-only udev mapping helpers (NO libudev link) — unit-test them directly.
    # The header lives under platform/linux, so the test that covers it is
    # Linux-gated even though it links nothing.
    target_include_directories(devmgr_tests PRIVATE ${CMAKE_SOURCE_DIR}/platform/linux/include)
    # Linux-only concrete PAL units (controller/prober) — these DO link the PAL lib.
    target_sources(devmgr_tests PRIVATE
        unit/test_udev_field_mapping.cpp
        unit/test_linux_hardware_diagnostics.cpp
        unit/test_kmsg_reader.cpp
        unit/test_sysfs_device_controller.cpp
        unit/test_linux_criticality_prober.cpp
        unit/test_request_processor.cpp
        unit/test_dbus_contract.cpp
        unit/test_state_store.cpp
        unit/test_snapshot_store.cpp
        unit/test_atomic_file.cpp
        unit/test_snapshot_service.cpp
        unit/test_kmod_driver_manager.cpp
        unit/test_kmod_error_taxonomy.cpp
        unit/test_linux_system_info.cpp
        unit/test_enforcement_service.cpp
        unit/test_cab_resolver.cpp
        unit/test_dkms_status_provider.cpp)
    target_link_libraries(devmgr_tests PRIVATE devmgr_pal_linux devmgrd_lib)

    # KmodDriverManagerTest needs real depmod-processed .ko files: libkmod's
    # module lookup reads modules.dep.bin/modules.alias.bin exclusively and
    # has never had a text-index fallback. Build three tiny fake .ko files
    # (host CC + objcopy) once, at configure/build time, and hand the tests
    # the directory they land in via a compile definition.
    find_program(DEVMGR_HOST_CC NAMES cc gcc clang)
    find_program(DEVMGR_HOST_OBJCOPY NAMES objcopy)
    if(NOT DEVMGR_HOST_CC OR NOT DEVMGR_HOST_OBJCOPY)
        message(FATAL_ERROR "KmodDriverManagerTest fixtures need a host C compiler and objcopy")
    endif()
    set(DEVMGR_KMOD_FIXTURE_DIR ${CMAKE_CURRENT_BINARY_DIR}/kmod_fixtures)
    set(DEVMGR_KMOD_FIXTURE_SCRIPT ${CMAKE_CURRENT_SOURCE_DIR}/fixtures/kmod/generate_fixtures.sh)
    add_custom_command(
        OUTPUT ${DEVMGR_KMOD_FIXTURE_DIR}/helper.ko
               ${DEVMGR_KMOD_FIXTURE_DIR}/dummy.ko
               ${DEVMGR_KMOD_FIXTURE_DIR}/usbhid.ko
        COMMAND ${DEVMGR_KMOD_FIXTURE_SCRIPT} ${DEVMGR_KMOD_FIXTURE_DIR} ${DEVMGR_HOST_CC}
                ${DEVMGR_HOST_OBJCOPY}
        DEPENDS ${DEVMGR_KMOD_FIXTURE_SCRIPT}
        COMMENT "Generating fake .ko fixtures for KmodDriverManagerTest"
        VERBATIM)
    add_custom_target(devmgr_kmod_fixtures DEPENDS
        ${DEVMGR_KMOD_FIXTURE_DIR}/helper.ko
        ${DEVMGR_KMOD_FIXTURE_DIR}/dummy.ko
        ${DEVMGR_KMOD_FIXTURE_DIR}/usbhid.ko)
    add_dependencies(devmgr_tests devmgr_kmod_fixtures)
    target_compile_definitions(devmgr_tests PRIVATE
        DEVMGR_KMOD_FIXTURE_DIR="${DEVMGR_KMOD_FIXTURE_DIR}")
endif()

if(DEVMGR_WITH_SDBUS)
    target_sources(devmgr_tests PRIVATE
        unit/test_fwupd_contract.cpp
        unit/test_fwupd_provider_nodaemon.cpp)
    target_link_libraries(devmgr_tests PRIVATE SDBusCpp::sdbus-c++)  # sdbus::Variant in test bodies
endif()

gtest_discover_tests(devmgr_tests)

# Native platform property identifiers stay inside their own backend directory
# (windows-device-inventory spec). Script mode, so it runs on every platform and
# needs no shell — the rule is gated by the Linux CI too, not only the Windows
# job that could produce a violation.
add_test(NAME native_property_key_guard
         COMMAND ${CMAKE_COMMAND} -DDEVMGR_SOURCE_DIR=${CMAKE_SOURCE_DIR}
                 -P ${CMAKE_SOURCE_DIR}/scripts/check-native-keys.cmake)

if(UNIX)
    add_test(NAME assert_absent_targets_guard
             COMMAND bash ${CMAKE_SOURCE_DIR}/tests/scripts/test_assert_absent_targets.sh)
endif()

if(DEVMGR_PLATFORM STREQUAL "linux")
    add_test(NAME packaging_contract_guard
             COMMAND bash ${CMAKE_SOURCE_DIR}/scripts/verify-packaging-contracts.sh
                     ${CMAKE_SOURCE_DIR})
endif()
