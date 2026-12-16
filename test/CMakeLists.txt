enable_testing()

set(TARGET_NAME kiran-screensaver-test)

# 测试代码（统一使用绝对路径，便于与单元测试源列表按字符串精确排除）
file(GLOB_RECURSE TEST_SRCS "${CMAKE_CURRENT_SOURCE_DIR}/*.cpp"
     "${CMAKE_CURRENT_SOURCE_DIR}/*.h")

# 动态背景集成测试带独立 main，不能混入 kiran-screensaver-test 的 GLOB 源清单。
list(REMOVE_ITEM TEST_SRCS
     "${CMAKE_CURRENT_SOURCE_DIR}/test-dynamic-background.cpp"
     "${CMAKE_CURRENT_SOURCE_DIR}/test-dynamic-background.h")

# 单元测试由独立目标编译，排除在集成测试源列表之外（统一用绝对路径匹配）
file(GLOB_RECURSE UNIT_SRCS "${CMAKE_CURRENT_SOURCE_DIR}/unit/*.cpp"
     "${CMAKE_CURRENT_SOURCE_DIR}/unit/*.h")
list(REMOVE_ITEM TEST_SRCS ${UNIT_SRCS})

kiran_qt5_add_dbus_interface_ex(
  DBUS_SRC ${PROJECT_SOURCE_DIR}/dbus/com.kylinsec.Kiran.ScreenSaver.xml
  kiran_screensaver_proxy KiranScreenSaverProxy)
list(APPEND TEST_SRCS ${DBUS_SRC})

# 主程序代码
file(GLOB_RECURSE SCREENSAVER_SRC "${PROJECT_SOURCE_DIR}/src/*.cpp"
     "${PROJECT_SOURCE_DIR}/src/*.h")
list(REMOVE_ITEM SCREENSAVER_SRC ${PROJECT_SOURCE_DIR}/src/main.cpp)

qt5_add_dbus_adaptor(
  DBUS_SRC ${PROJECT_SOURCE_DIR}/dbus/com.kylinsec.Kiran.ScreenSaver.xml
  ${PROJECT_SOURCE_DIR}/src/listener/listener.h Kiran::ScreenSaver::Listener
  kiran_adaptor KiranAdaptor)
list(APPEND SCREENSAVER_SRC ${DBUS_SRC})

kiran_qt5_add_dbus_interface_ex(
  DBUS_SRC ${PROJECT_SOURCE_DIR}/dbus/org.gnome.SessionManager.Presence.xml
  gsm_presence_proxy GSMPresenceProxy)
list(APPEND SCREENSAVER_SRC ${DBUS_SRC})

kiran_qt5_add_dbus_interface_ex(
  DBUS_SRC
  ${PROJECT_SOURCE_DIR}/dbus/com.kylinsec.Kiran.SessionDaemon.Appearance.xml
  kiran_appearance_proxy KiranAppearance)
list(APPEND SCREENSAVER_SRC ${DBUS_SRC})

add_executable(${TARGET_NAME} ${TEST_SRCS} ${SCREENSAVER_SRC})
target_link_libraries(
  ${TARGET_NAME}
  Qt5::Core
  Qt5::Gui
  Qt5::Widgets
  Qt5::DBus
  Qt5::X11Extras
  Qt5::Test
  ${KIRANWIDGETS_QT5_LIBRARIES}
  ${KIRAN_LOG_QT5_LIBRARIES}
  ${GSETTINGS_QT_LIBRARIES}
  ${XCB_LIBRARIES}
  ${XCB_RANDR_LIBRARIES})

target_include_directories(
  ${TARGET_NAME}
  PRIVATE ${PROJECT_BINARY_DIR}/
          ${PROJECT_BINARY_DIR}/test
          ${PROJECT_BINARY_DIR}/data
          ${PROJECT_SOURCE_DIR}/include
          ${PROJECT_SOURCE_DIR}/src
          ${SRC_INTERNAL_DIRS}
          ${KIRANWIDGETS_QT5_INCLUDE_DIRS}
          ${KIRAN_LOG_QT5_INCLUDE_DIRS}
          ${GSETTINGS_QT_INCLUDE_DIRS}
          ${XCB_INCLUDE_DIRS}
          ${XCB_RANDR_INCLUDE_DIRS})

add_test(NAME ${TARGET_NAME} COMMAND ${TARGET_NAME})

# 动态背景生命周期集成目标：复用现有 Xephyr/D-Bus 基础设施，使用真实 Plugin/Window 与
# 可注入 Capture/Processor 两条路径；显式列源，避免 GLOB 把独立 main 混入原目标。
set(DYNAMIC_BG_TARGET test-dynamic-background)
add_executable(
  ${DYNAMIC_BG_TARGET}
  ${CMAKE_CURRENT_SOURCE_DIR}/test-dynamic-background.cpp
  ${CMAKE_CURRENT_SOURCE_DIR}/test-dynamic-background.h
  ${CMAKE_CURRENT_SOURCE_DIR}/common/dbus-session.cpp
  ${CMAKE_CURRENT_SOURCE_DIR}/common/dbus-session.h
  ${CMAKE_CURRENT_SOURCE_DIR}/common/test-utils.cpp
  ${CMAKE_CURRENT_SOURCE_DIR}/common/test-utils.h
  ${CMAKE_CURRENT_SOURCE_DIR}/common/xephyr-process.cpp
  ${CMAKE_CURRENT_SOURCE_DIR}/common/xephyr-process.h
  ${SCREENSAVER_SRC})
target_link_libraries(
  ${DYNAMIC_BG_TARGET}
  Qt5::Core
  Qt5::Gui
  Qt5::Widgets
  Qt5::DBus
  Qt5::X11Extras
  Qt5::Test
  ${KIRANWIDGETS_QT5_LIBRARIES}
  ${KIRAN_LOG_QT5_LIBRARIES}
  ${GSETTINGS_QT_LIBRARIES}
  ${XCB_LIBRARIES}
  ${XCB_RANDR_LIBRARIES})
target_include_directories(
  ${DYNAMIC_BG_TARGET}
  PRIVATE ${PROJECT_BINARY_DIR}/
          ${PROJECT_BINARY_DIR}/test
          ${PROJECT_BINARY_DIR}/data
          ${PROJECT_SOURCE_DIR}/include
          ${PROJECT_SOURCE_DIR}/src
          ${SRC_INTERNAL_DIRS}
          ${KIRANWIDGETS_QT5_INCLUDE_DIRS}
          ${KIRAN_LOG_QT5_INCLUDE_DIRS}
          ${GSETTINGS_QT_INCLUDE_DIRS}
          ${XCB_INCLUDE_DIRS}
          ${XCB_RANDR_INCLUDE_DIRS})

find_program(KIRAN_DYNAMIC_XVFB_RUN xvfb-run)
if(KIRAN_DYNAMIC_XVFB_RUN)
  add_test(NAME ${DYNAMIC_BG_TARGET}
           COMMAND ${KIRAN_DYNAMIC_XVFB_RUN} -a -s "-screen 0 1280x800x24"
                   $<TARGET_FILE:${DYNAMIC_BG_TARGET}>)
else()
  add_test(NAME ${DYNAMIC_BG_TARGET} COMMAND $<TARGET_FILE:${DYNAMIC_BG_TARGET}>)
endif()

# 单元测试统一入口：显式列出被测源及头文件，每个目标一个 QTEST_MAIN。
# LIBRARIES 供被测源引入额外依赖（如 klog），INCLUDE_DIRS 用于额外私有头文件目录。
function(kiran_add_unit_test name)
  cmake_parse_arguments(UNIT "" "" "SOURCES;HEADERS;INCLUDE_DIRS;LIBRARIES"
                        ${ARGN})
  if(NOT UNIT_SOURCES)
    message(FATAL_ERROR "${name}: 缺少 SOURCES")
  endif()

  add_executable(${name} ${UNIT_SOURCES} ${UNIT_HEADERS})
  set_target_properties(${name} PROPERTIES AUTOMOC ON)
  target_include_directories(
    ${name} PRIVATE ${PROJECT_BINARY_DIR}
                     ${PROJECT_SOURCE_DIR}/include
                     ${PROJECT_SOURCE_DIR}/src
                     ${PROJECT_SOURCE_DIR}/src/view
                     ${KIRAN_LOG_QT5_INCLUDE_DIRS} ${UNIT_INCLUDE_DIRS})
  target_link_libraries(
    ${name} PRIVATE Qt5::Core Qt5::Gui Qt5::Widgets Qt5::Test
                     ${KIRAN_LOG_QT5_LIBRARIES} ${UNIT_LIBRARIES})

  add_test(NAME ${name} COMMAND ${name})
  set_tests_properties(${name} PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
endfunction()

add_subdirectory(unit)

if(TARGET kiran-prefs-test-schemas)
  add_dependencies(${DYNAMIC_BG_TARGET} kiran-prefs-test-schemas)
endif()
set_tests_properties(
  ${DYNAMIC_BG_TARGET}
  PROPERTIES
    RUN_SERIAL TRUE
    TIMEOUT 120
    ENVIRONMENT
    "QT_QPA_PLATFORM=xcb;GSETTINGS_BACKEND=memory;GSETTINGS_SCHEMA_DIR=${CMAKE_CURRENT_BINARY_DIR}/unit/prefs-schemas-new"
)

# 两个独立 X screen 提供两块真实 QScreen，单独进程执行多屏资格/逐屏回退用例。
if(KIRAN_DYNAMIC_XVFB_RUN)
  add_test(NAME ${DYNAMIC_BG_TARGET}-dual
           COMMAND ${KIRAN_DYNAMIC_XVFB_RUN} -a
                   -s "-screen 0 800x600x24 -screen 1 800x600x24"
                   $<TARGET_FILE:${DYNAMIC_BG_TARGET}>
                   testMultiScreenDynamicEligibility)
  set_tests_properties(
    ${DYNAMIC_BG_TARGET}-dual
    PROPERTIES
      RUN_SERIAL TRUE
      TIMEOUT 60
      ENVIRONMENT
      "QT_QPA_PLATFORM=xcb;KIRAN_TEST_USE_EXISTING_DISPLAY=1;GSETTINGS_BACKEND=memory;GSETTINGS_SCHEMA_DIR=${CMAKE_CURRENT_BINARY_DIR}/unit/prefs-schemas-new"
  )
else()
  message(WARNING "xvfb-run not found: test-dynamic-background-dual is not registered; "
                  "two-QScreen eligibility coverage is unavailable")
endif()

# 真实 RandR 分辨率变化：Xephyr 提供可切换模式，独立进程避免影响其他用例的屏幕尺寸。
find_program(KIRAN_XRANDR_EXECUTABLE xrandr)
if(KIRAN_DYNAMIC_XVFB_RUN AND KIRAN_XRANDR_EXECUTABLE)
  add_test(NAME ${DYNAMIC_BG_TARGET}-display-mode
           COMMAND ${KIRAN_DYNAMIC_XVFB_RUN} -a -s "-screen 0 1280x800x24"
                   $<TARGET_FILE:${DYNAMIC_BG_TARGET}> testDisplayModeChange)
  set_tests_properties(
    ${DYNAMIC_BG_TARGET}-display-mode
    PROPERTIES
      RUN_SERIAL TRUE
      TIMEOUT 60
      ENVIRONMENT
      "QT_QPA_PLATFORM=xcb;GSETTINGS_BACKEND=memory;GSETTINGS_SCHEMA_DIR=${CMAKE_CURRENT_BINARY_DIR}/unit/prefs-schemas-new;KIRAN_TEST_ALLOW_MODE_CHANGE=1;KIRAN_TEST_XEPHYR_DISPLAY=:70"
  )
else()
  message(WARNING "xvfb-run or xrandr not found: test-dynamic-background-display-mode "
                  "is not registered; real RandR resolution change is unverified")
endif()
