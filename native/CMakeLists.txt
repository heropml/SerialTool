cmake_minimum_required(VERSION 3.21)
project(CommToolQt6 LANGUAGES CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_AUTOMOC ON)
set(CMAKE_CXX_EXTENSIONS OFF)
include(CTest)
find_package(Qt6 6.5 REQUIRED COMPONENTS Widgets Network SerialPort Concurrent)
# Qt 6.8.3 可能找到系统的 AGL 运行时目录，但当前 SDK 未必提供链接库。
if(CMAKE_SYSTEM_NAME STREQUAL "Darwin" AND TARGET WrapOpenGL::WrapOpenGL)
    get_target_property(opengl_libs WrapOpenGL::WrapOpenGL INTERFACE_LINK_LIBRARIES)
    if("-framework AGL" IN_LIST opengl_libs OR WrapOpenGL_AGL IN_LIST opengl_libs)
        include(CheckLinkerFlag)
        check_linker_flag(CXX "LINKER:-framework,AGL" COMMTOOL_CAN_LINK_AGL)
        if(NOT COMMTOOL_CAN_LINK_AGL)
            list(REMOVE_ITEM opengl_libs "-framework AGL" "${WrapOpenGL_AGL}")
            set_property(TARGET WrapOpenGL::WrapOpenGL PROPERTY INTERFACE_LINK_LIBRARIES "${opengl_libs}")
        endif()
    endif()
endif()
find_package(Python3 3.11 REQUIRED COMPONENTS Interpreter)
if(MSVC)
    add_compile_options(/utf-8 /permissive- /Zc:__cplusplus /bigobj)
    # 部分中文环境中的 CMake 按系统代码页读取了 cl 的 UTF-8 前缀。
    # 仅对可逆的误解码做修正，否则 Ninja 会把头文件依赖全部丢弃。
    if(WIN32 AND CMAKE_GENERATOR MATCHES "Ninja" AND CMAKE_CL_SHOWINCLUDES_PREFIX)
        execute_process(
            COMMAND "${Python3_EXECUTABLE}" -c
                "import sys; b=sys.argv[1].encode('mbcs'); b.decode('utf-8'); sys.stdout.buffer.write(b)"
                "${CMAKE_CL_SHOWINCLUDES_PREFIX}"
            RESULT_VARIABLE prefix_status OUTPUT_VARIABLE utf8_prefix
            ENCODING UTF-8 ERROR_QUIET)
        if(prefix_status EQUAL 0 AND utf8_prefix)
            set(CMAKE_CL_SHOWINCLUDES_PREFIX "${utf8_prefix}")
        endif()
    endif()
endif()

set(resources "${CMAKE_CURRENT_SOURCE_DIR}/resources")

set(codec_tables "${CMAKE_CURRENT_BINARY_DIR}/codec_tables.inc")
add_custom_command(OUTPUT "${codec_tables}"
    COMMAND Python3::Interpreter -I -B "${CMAKE_CURRENT_SOURCE_DIR}/session/generate_codecs.py" "${codec_tables}"
    DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/session/generate_codecs.py"
    VERBATIM)
add_library(ct_session STATIC "${codec_tables}" session/session_store.cpp session/connections.cpp
    modbus/modbus_engine.cpp modbus/modbus_codec.cpp protocol/frames.cpp project/registers.cpp
    session/receive_format.cpp session/send_plan.cpp session/setting_value.cpp
    transport/link.h transport/network_link.cpp transport/serial_link.cpp transport/hardware_link.cpp)
target_include_directories(ct_session PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}" PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
target_link_libraries(ct_session PUBLIC Qt6::Core Qt6::Network Qt6::SerialPort)
qt_add_resources(ct_session "serial_adapter" PREFIX "/" BASE "${CMAKE_CURRENT_SOURCE_DIR}/transport"
    FILES "${CMAKE_CURRENT_SOURCE_DIR}/transport/serial_helper.py")
qt_add_resources(ct_session "hardware_adapter" PREFIX "/" BASE "${CMAKE_CURRENT_SOURCE_DIR}/transport"
    FILES "${CMAKE_CURRENT_SOURCE_DIR}/transport/hardware_helper.py")
qt_add_resources(ct_session "hardware_compat" PREFIX "/drivers" BASE "${CMAKE_CURRENT_SOURCE_DIR}/transport"
    FILES "${CMAKE_CURRENT_SOURCE_DIR}/transport/ble_io.py" "${CMAKE_CURRENT_SOURCE_DIR}/transport/ble_uuid.py"
          "${CMAKE_CURRENT_SOURCE_DIR}/transport/rtt_io.py" "${CMAKE_CURRENT_SOURCE_DIR}/transport/rtt_worker.py")
add_library(ct_ui OBJECT ui/main_window.cpp ui/terminal.cpp ui/workbench.cpp
    ui/link_workspace.cpp ui/hardware_tools.cpp ui/xfer_tools.cpp transfer/xfer.cpp
    ui/bridge_tools.cpp bridge/bridge_engine.cpp ui/update_tools.cpp app/updater.cpp
    ui/desktop.cpp ui/delete_dialog.cpp app/diagnostics.cpp
    ui/data_workspace.cpp ui/project_workspace.cpp ui/project_wizard.cpp project/project.cpp
    ui/record_tools.cpp record/record_file.cpp record/record_diff.cpp record/record_pcap.cpp
    ui/plot_tools.cpp record/plot_data.cpp ui/dashboard_tools.cpp ui/structured_tools.cpp
    record/dashboard.cpp record/structured.cpp
    ui/protocol_workspace.cpp ui/device_center.cpp ui/modbus_tools.cpp ui/frame_tools.cpp ui/toolbox.cpp
    ui/receive_tools.cpp ui/terminal_mode.cpp ui/periodic_timer.cpp ui/send_tools.cpp ui/render.cpp ui/live_log.cpp
    ui/terminal_actions.cpp ui/trigger_tools.cpp ui/reply_tools.cpp ui/script_tools.cpp ui/sequence_tools.cpp
    automation/import_gate.cpp automation/trigger_match.cpp automation/reply_engine.cpp
    automation/script_runner.cpp automation/sequence_engine.cpp workers/worker_channel.cpp
    ui/appearance.cpp ui/resources.cpp ui/sidebar.cpp ui/connection_presets.cpp app/profile.cpp)
target_link_libraries(ct_ui PUBLIC ct_session Qt6::Widgets Qt6::Concurrent)
if(WIN32)
    target_link_libraries(ct_ui PRIVATE dwmapi)
endif()
qt_add_resources(ct_ui "automation_workers" PREFIX "/" BASE "${CMAKE_CURRENT_SOURCE_DIR}/automation"
    FILES "${CMAKE_CURRENT_SOURCE_DIR}/automation/reply_worker.py"
          "${CMAKE_CURRENT_SOURCE_DIR}/automation/script_worker.py"
          "${CMAKE_CURRENT_SOURCE_DIR}/automation/trigger_worker.py")
qt_add_resources(ct_ui "automation_compat" PREFIX "/" BASE "${CMAKE_CURRENT_SOURCE_DIR}/automation"
    FILES "${CMAKE_CURRENT_SOURCE_DIR}/automation/auto_reply_core.py" "${CMAKE_CURRENT_SOURCE_DIR}/automation/trigger_safe.py"
          "${CMAKE_CURRENT_SOURCE_DIR}/automation/trigger_actions.py")
qt_add_resources(ct_ui "sequence_files" PREFIX "/sequence" BASE "${CMAKE_CURRENT_SOURCE_DIR}/automation"
    FILES "${CMAKE_CURRENT_SOURCE_DIR}/automation/seq_report.py" "${CMAKE_CURRENT_SOURCE_DIR}/automation/junit_report.py"
          "${CMAKE_CURRENT_SOURCE_DIR}/automation/sequence_dataset.py" "${CMAKE_CURRENT_SOURCE_DIR}/automation/seq_context.py")
qt_add_resources(ct_ui "sequence_worker" PREFIX "/sequence" BASE "${CMAKE_CURRENT_SOURCE_DIR}/automation"
    FILES "${CMAKE_CURRENT_SOURCE_DIR}/automation/sequence_files.py")
qt_add_resources(ct_ui "ui_data" PREFIX "/" BASE "${resources}"
    FILES "${resources}/catalog.json" "${resources}/theme.json")
qt_add_resources(ct_ui "app_icon" PREFIX "/" BASE "${CMAKE_CURRENT_SOURCE_DIR}/../assets"
    FILES "${CMAKE_CURRENT_SOURCE_DIR}/../assets/icon.ico" "${CMAKE_CURRENT_SOURCE_DIR}/../assets/icon_preview.png")
file(GLOB projects CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/../examples/*.ctproj")
qt_add_resources(ct_ui "quick_example" PREFIX "/" BASE "${CMAKE_CURRENT_SOURCE_DIR}/../examples"
    FILES ${projects})
qt_add_resources(ct_ui "structured_excel" PREFIX "/" BASE "${CMAKE_CURRENT_SOURCE_DIR}/record"
    FILES "${CMAKE_CURRENT_SOURCE_DIR}/record/structured_excel.py")

qt_add_executable(CommToolQt6 WIN32 MACOSX_BUNDLE app/main.cpp)
set_target_properties(CommToolQt6 PROPERTIES OUTPUT_NAME CommTool)
target_link_libraries(CommToolQt6 PRIVATE ct_ui)
if(WIN32)
    target_sources(CommToolQt6 PRIVATE app/icon.rc)
endif()
install(TARGETS CommToolQt6 BUNDLE DESTINATION . RUNTIME DESTINATION .)
if(BUILD_TESTING)
    find_package(Qt6 REQUIRED COMPONENTS Test)
    add_test(NAME trigger_worker_test COMMAND Python3::Interpreter -I -B -X utf8
             "${CMAKE_CURRENT_SOURCE_DIR}/tests/trigger_worker_test.py")
    set_tests_properties(trigger_worker_test PROPERTIES TIMEOUT 30)
    foreach(test IN ITEMS session_test network_test serial_test connection_test modbus_test)
        add_executable(${test} tests/${test}.cpp)
        target_link_libraries(${test} PRIVATE ct_session Qt6::Test)
    endforeach()
    add_executable(network_bench tests/network_bench.cpp)
    target_link_libraries(network_bench PRIVATE ct_session)
    add_executable(differential_runner EXCLUDE_FROM_ALL tests/differential_runner.cpp)
    target_link_libraries(differential_runner PRIVATE ct_ui Qt6::Test)
    add_executable(business_runner EXCLUDE_FROM_ALL tests/business_runner.cpp)
    target_link_libraries(business_runner PRIVATE ct_ui Qt6::Test)
    add_executable(gui_bench tests/gui_bench.cpp)
    target_link_libraries(gui_bench PRIVATE ct_ui)
    add_executable(soak_mixed tests/soak_mixed.cpp)
    target_link_libraries(soak_mixed PRIVATE ct_ui)
    if(WIN32)
        target_link_libraries(soak_mixed PRIVATE advapi32)
    endif()
    add_executable(serial_gui_bench tests/serial_gui_bench.cpp)
    target_link_libraries(serial_gui_bench PRIVATE ct_ui)
    add_executable(bulk_bench tests/bulk_bench.cpp)
    target_link_libraries(bulk_bench PRIVATE ct_ui)
    add_executable(sidebar_test tests/sidebar_test.cpp)
    target_link_libraries(sidebar_test PRIVATE ct_ui Qt6::Test)
    add_executable(transport_ui_test tests/transport_ui_test.cpp)
    target_link_libraries(transport_ui_test PRIVATE ct_ui Qt6::Test)
    add_executable(ui_test tests/ui_test.cpp)
    target_link_libraries(ui_test PRIVATE ct_ui Qt6::Test)
    add_executable(worker_test tests/worker_test.cpp workers/worker_channel.cpp)
    target_include_directories(worker_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
    target_link_libraries(worker_test PRIVATE Qt6::Core Qt6::Test)
    # 真机验收仅手动构建和启动，不加入自动回归。
    add_executable(hardware_acceptance EXCLUDE_FROM_ALL tests/hardware_acceptance.cpp)
    target_link_libraries(hardware_acceptance PRIVATE ct_ui Qt6::Test)
    add_executable(console_acceptance EXCLUDE_FROM_ALL tests/console_acceptance.cpp)
    target_link_libraries(console_acceptance PRIVATE ct_session Qt6::Test)
    set(terminal_tests terminal_mode_test send_tools_test receive_tools_test terminal_test
        hardware_tools_test bridge_tools_test xfer_tools_test update_tools_test desktop_test
        record_tools_test dashboard_tools_test plot_tools_test project_test
        modbus_tools_test frame_tools_test protocol_test
        trigger_tools_test reply_tools_test sequence_tools_test script_tools_test)
    foreach(test IN LISTS terminal_tests)
        add_executable(${test} tests/${test}.cpp)
        target_link_libraries(${test} PRIVATE ct_ui Qt6::Test)
    endforeach()
    foreach(test IN ITEMS session_test ui_test worker_test network_test serial_test connection_test modbus_test sidebar_test transport_ui_test ${terminal_tests})
        add_test(NAME ${test} COMMAND ${test})
        set_tests_properties(${test} PROPERTIES TIMEOUT 120)
    endforeach()
    # Windows 的 offscreen 插件没有系统字库。用真实平台绘制隐藏窗口。
    set(ui_platform offscreen)
    if(WIN32)
        set(ui_platform "windows:fontengine=gdi")
    elseif(APPLE)
        set(ui_platform cocoa)
    endif()
    set_tests_properties(serial_test modbus_test PROPERTIES ENVIRONMENT
        "COMMTOOL_PYTHON=${Python3_EXECUTABLE};COMMTOOL_TEST_NO_PORTS=1;QT_FORCE_STDERR_LOGGING=1")
    set_tests_properties(ui_test sidebar_test transport_ui_test ${terminal_tests} PROPERTIES ENVIRONMENT
        "QT_QPA_PLATFORM=${ui_platform};QT_SCALE_FACTOR=1;QT_FONT_DPI=96;QT_FORCE_STDERR_LOGGING=1;COMMTOOL_TEST_NO_PORTS=1;COMMTOOL_PYTHON=${Python3_EXECUTABLE};COMMTOOL_SERIAL_BACKEND=qserialport")
endif()
