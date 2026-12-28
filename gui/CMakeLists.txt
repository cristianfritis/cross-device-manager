find_package(Qt6 REQUIRED COMPONENTS Widgets Test)
find_package(GTest CONFIG REQUIRED)
include(GoogleTest)

set(CMAKE_AUTOMOC ON)

add_library(devmgr_gui STATIC
    src/device_list_model.cpp
    src/gui_app.cpp
    src/main_window.cpp
    src/module_list_model.cpp
    src/prose_row_delegate.cpp
    src/qt_ui_dispatcher.cpp
    src/snapshot_list_model.cpp
    src/update_list_model.cpp)
target_include_directories(devmgr_gui PUBLIC ${CMAKE_SOURCE_DIR})
target_link_libraries(devmgr_gui
    PUBLIC devmgr_app devmgr_core ${DEVMGR_PLATFORM_LIB} Qt6::Widgets)
target_compile_features(devmgr_gui PUBLIC cxx_std_20)

add_executable(devmgr_gui_tests
    tests/gui_test_main.cpp
    tests/test_device_list_model.cpp
    tests/test_main_window.cpp
    tests/test_module_list_model.cpp
    tests/test_r6_parity.cpp
    tests/test_qt_ui_dispatcher.cpp
    tests/test_snapshot_list_model.cpp
    tests/test_update_list_model.cpp)
target_include_directories(devmgr_gui_tests PRIVATE ${CMAKE_SOURCE_DIR}/tests)
target_link_libraries(devmgr_gui_tests PRIVATE devmgr_gui Qt6::Test GTest::gtest)
gtest_discover_tests(devmgr_gui_tests
    PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen;QT_STYLE_OVERRIDE=Fusion")

add_executable(devmgr-gui src/main.cpp)
target_link_libraries(devmgr-gui PRIVATE devmgr_gui)

# Windows only: link as a GUI-subsystem binary. A console-subsystem Qt app pops
# a stray empty conhost window beside its own window on every launch, which is a
# Linux assumption (every binary owns a terminal) carried onto a platform where
# it is visible. On Linux the property is meaningless and devmgr-gui stays a
# normal console binary, so `--version` and `--self-test` keep working there
# unchanged; main.cpp reattaches to the parent console on Windows so they keep
# working here too.
if(WIN32)
    set_target_properties(devmgr-gui PROPERTIES WIN32_EXECUTABLE ON)
endif()

# Offscreen launch smoke: full wiring (real PAL) + one enumeration + rebuild.
# In containers the netlink hotplug start may fail — the degrade path still
# exits 0; the smoke asserts wiring, not host capabilities.
add_test(NAME devmgr_gui_selftest COMMAND devmgr-gui --self-test)
set_tests_properties(devmgr_gui_selftest PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

# --version must print and exit 0 before QApplication exists — deliberately no
# QT_QPA_PLATFORM here so a display requirement would fail the test
# (release-versioning spec).
add_test(NAME devmgr_gui_version COMMAND devmgr-gui --version)
set_tests_properties(devmgr_gui_version PROPERTIES
    PASS_REGULAR_EXPRESSION "^devmgr-gui [0-9]+\\.[0-9]+\\.[0-9]+")

install(TARGETS devmgr-gui RUNTIME DESTINATION bin COMPONENT runtime)
