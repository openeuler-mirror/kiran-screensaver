# 后台任务公共值的独立单元测试
kiran_add_unit_test(
  test-background-types
  SOURCES test-background-types.cpp
  HEADERS ${PROJECT_SOURCE_DIR}/src/view/background-types.h)

# GUI 线程截图校验：默认 offscreen 覆盖失败/尺寸校验，另注册 Xvfb+xcb 用例覆盖真实抓图
kiran_add_unit_test(
  test-screen-capture
  SOURCES test-screen-capture.cpp ${PROJECT_SOURCE_DIR}/src/view/screen-capture.cpp
  HEADERS ${PROJECT_SOURCE_DIR}/src/view/screen-capture.h
          ${PROJECT_SOURCE_DIR}/src/view/background-types.h)

# 后台模糊处理器的单线程、固定上限及结果交付计数闭环
kiran_add_unit_test(
  test-background-processor
  SOURCES test-background-processor.cpp
          ${PROJECT_SOURCE_DIR}/src/view/background-processor.cpp
          ${PROJECT_SOURCE_DIR}/src/view/static-background.cpp
  HEADERS ${PROJECT_SOURCE_DIR}/src/view/background-processor.h
          ${PROJECT_SOURCE_DIR}/src/view/background-types.h)
set_tests_properties(test-background-processor PROPERTIES TIMEOUT 60)

# 动态背景协调器：周期配置、任务身份与逐屏编排，Fake 实现预检/提交/取消协议
kiran_add_unit_test(
  test-background-coordinator
  SOURCES test-background-coordinator.cpp
          ${PROJECT_SOURCE_DIR}/src/view/background-coordinator.cpp
          ${PROJECT_SOURCE_DIR}/src/view/background-processor.cpp
          ${PROJECT_SOURCE_DIR}/src/view/screen-capture.cpp
          ${PROJECT_SOURCE_DIR}/src/view/static-background.cpp
          ${PROJECT_SOURCE_DIR}/src/prefs.cpp
  HEADERS ${PROJECT_SOURCE_DIR}/src/view/background-coordinator.h
          ${PROJECT_SOURCE_DIR}/src/view/background-processor.h
          ${PROJECT_SOURCE_DIR}/src/view/screen-capture.h
          ${PROJECT_SOURCE_DIR}/src/view/static-background.h
          ${PROJECT_SOURCE_DIR}/src/view/background-types.h
          ${PROJECT_SOURCE_DIR}/src/prefs.h
  LIBRARIES Qt5::DBus ${GSETTINGS_QT_LIBRARIES}
  INCLUDE_DIRS ${GSETTINGS_QT_INCLUDE_DIRS})
set_tests_properties(
  test-background-coordinator
  PROPERTIES
    TIMEOUT 60
    ENVIRONMENT
    "QT_QPA_PLATFORM=offscreen;QT_SCALE_FACTOR=1;GSETTINGS_BACKEND=memory;GSETTINGS_SCHEMA_DIR=${CMAKE_CURRENT_BINARY_DIR}/prefs-schemas-new"
)

# Window 统一背景缩放/显示策略：真实 QWidget 渲染，offscreen 下用 grab 校验像素。
# DPR2 用例单独注册进程，因为 QT_SCALE_FACTOR 只在 QApplication 构造时生效。
kiran_add_unit_test(
  test-window-background
  SOURCES test-window-background.cpp
          ${PROJECT_SOURCE_DIR}/src/view/window.cpp
          ${PROJECT_SOURCE_DIR}/src/view/static-background.cpp
  HEADERS ${PROJECT_SOURCE_DIR}/src/view/window.h
          ${PROJECT_SOURCE_DIR}/src/view/static-background.h)
# 普通目标固定为 DPR1，避免继承宿主 QT_SCALE_FACTOR 导致用例语义漂移
set_tests_properties(test-window-background PROPERTIES
                     TIMEOUT 120
                     ENVIRONMENT "QT_QPA_PLATFORM=offscreen;QT_SCALE_FACTOR=1")

add_test(NAME test-window-background-dpr2
         COMMAND test-window-background testFixedImageUsesScreenDevicePixelRatio)
set_tests_properties(test-window-background-dpr2 PROPERTIES
                     TIMEOUT 60
                     ENVIRONMENT
                     "QT_QPA_PLATFORM=offscreen;QT_SCALE_FACTOR=2;KIRAN_TEST_EXPECT_DPR2=1")

# 父 Effect 提前返回分支：防御性行为契约（自身 opacity 生效、兄弟控件不受影响），非 RED 用例
kiran_add_unit_test(
  test-graphics-glow-effect
  SOURCES test-graphics-glow-effect.cpp
          ${PROJECT_SOURCE_DIR}/src/screensaver/graphics-glow-effect.cpp
  HEADERS ${PROJECT_SOURCE_DIR}/src/screensaver/graphics-glow-effect.h
  INCLUDE_DIRS ${PROJECT_SOURCE_DIR}/src/screensaver)
set_tests_properties(test-graphics-glow-effect PROPERTIES
                     TIMEOUT 60
                     ENVIRONMENT "QT_QPA_PLATFORM=offscreen;QT_SCALE_FACTOR=1")

# 文字阴影：统一安装样式、真实像素暗化、父 Effect 淡出、文本刷新/裁剪及已有 Effect 保留
kiran_add_unit_test(
  test-text-shadow
  SOURCES test-text-shadow.cpp
          ${PROJECT_SOURCE_DIR}/src/screensaver/text-shadow.cpp
          ${PROJECT_SOURCE_DIR}/src/screensaver/graphics-glow-effect.cpp
          ${PROJECT_SOURCE_DIR}/src/screensaver/float-label.cpp
          ${PROJECT_SOURCE_DIR}/src/widgets/float-widget.cpp
  HEADERS ${PROJECT_SOURCE_DIR}/src/screensaver/text-shadow.h
          ${PROJECT_SOURCE_DIR}/src/screensaver/graphics-glow-effect.h
          ${PROJECT_SOURCE_DIR}/src/screensaver/float-label.h
          ${PROJECT_SOURCE_DIR}/src/widgets/float-widget.h
  INCLUDE_DIRS ${PROJECT_SOURCE_DIR}/src/screensaver
               ${PROJECT_SOURCE_DIR}/src/widgets)
set_tests_properties(test-text-shadow PROPERTIES
                     TIMEOUT 120
                     ENVIRONMENT "QT_QPA_PLATFORM=offscreen;QT_SCALE_FACTOR=1")

# DPR2 用例单独注册进程，因为 QT_SCALE_FACTOR 只在 QApplication 构造时生效
add_test(NAME test-text-shadow-dpr2
         COMMAND test-text-shadow testShadowNotClippedAtHighDpr)
set_tests_properties(test-text-shadow-dpr2 PROPERTIES
                     TIMEOUT 60
                     ENVIRONMENT
                     "QT_QPA_PLATFORM=offscreen;QT_SCALE_FACTOR=2;KIRAN_TEST_EXPECT_DPR2=1")

# 真实 xcb 抓手/内容用例需要 xvfb-run；缺失时显式告警，避免测试静默消失
option(KIRAN_REQUIRE_XCB_TESTS "Fail configure when xvfb-run is unavailable" OFF)
find_program(KIRAN_XVFB_RUN xvfb-run)
if(KIRAN_XVFB_RUN)
  # 单屏：基础抓图、过期快照；双屏：两块 QScreen 的内容归属
  add_test(NAME test-screen-capture-xcb
           COMMAND ${KIRAN_XVFB_RUN} -a -s "-screen 0 1280x800x24"
                   $<TARGET_FILE:test-screen-capture>)

  # 两块独立 X screen（非单根 RandR 多输出），同分辨率使尺寸校验无法提前识别抓错屏
  add_test(NAME test-screen-capture-xcb-dual
           COMMAND ${KIRAN_XVFB_RUN} -a -s "-screen 0 800x600x24 -screen 1 800x600x24"
                   $<TARGET_FILE:test-screen-capture>)

  # xvfb-run -a 的显示号选择在多测试并行时存在竞争，串行执行两个 xcb 用例
  set_tests_properties(
    test-screen-capture-xcb test-screen-capture-xcb-dual
    PROPERTIES RUN_SERIAL TRUE ENVIRONMENT "QT_QPA_PLATFORM=xcb")
elseif(KIRAN_REQUIRE_XCB_TESTS)
  message(FATAL_ERROR "xvfb-run not found but KIRAN_REQUIRE_XCB_TESTS is ON")
else()
  message(WARNING "xvfb-run not found: test-screen-capture-xcb and test-screen-capture-xcb-dual "
                  "are not registered; xcb capture content coverage requires xvfb-run")
endif()

# 动态模糊背景 Prefs 单元测试：每个场景在独立进程初始化 Prefs，隔离单例与 GLib schema 缓存。
# 测试所需 Schema 由构建期从真实生成 schema 和 fixtures 组装，不写入系统 schema 目录。
find_program(KIRAN_PREFS_GLIB_COMPILE_SCHEMAS glib-compile-schemas)
if(NOT KIRAN_PREFS_GLIB_COMPILE_SCHEMAS)
  message(FATAL_ERROR "glib-compile-schemas not found, required to build test-prefs-background fixtures")
endif()

set(KIRAN_PREFS_FIXTURE_DIR ${CMAKE_CURRENT_SOURCE_DIR}/fixtures)
set(KIRAN_PREFS_SCHEMA_NEW_DIR ${CMAKE_CURRENT_BINARY_DIR}/prefs-schemas-new)
set(KIRAN_PREFS_SCHEMA_OLD_DIR ${CMAKE_CURRENT_BINARY_DIR}/prefs-schemas-old)
set(KIRAN_PREFS_SCHEMA_INI_DIR ${CMAKE_CURRENT_BINARY_DIR}/prefs-schemas-ini)
set(KIRAN_PREFS_GENERATED_SCHEMA ${PROJECT_BINARY_DIR}/com.kylinsec.kiran.screensaver.gschema.xml)

# 新 Schema 夹具：真实生成 schema + 最小 power/appearance schema
add_custom_command(
  OUTPUT ${KIRAN_PREFS_SCHEMA_NEW_DIR}/gschemas.compiled
  COMMAND ${CMAKE_COMMAND} -E make_directory ${KIRAN_PREFS_SCHEMA_NEW_DIR}
  COMMAND ${CMAKE_COMMAND} -E copy_if_different ${KIRAN_PREFS_GENERATED_SCHEMA}
          ${KIRAN_PREFS_SCHEMA_NEW_DIR}/com.kylinsec.kiran.screensaver.gschema.xml
  COMMAND ${CMAKE_COMMAND} -E copy_if_different ${KIRAN_PREFS_FIXTURE_DIR}/prefs-power.gschema.xml
          ${KIRAN_PREFS_SCHEMA_NEW_DIR}/
  COMMAND ${CMAKE_COMMAND} -E copy_if_different ${KIRAN_PREFS_FIXTURE_DIR}/prefs-appearance.gschema.xml
          ${KIRAN_PREFS_SCHEMA_NEW_DIR}/
  COMMAND ${KIRAN_PREFS_GLIB_COMPILE_SCHEMAS} --strict ${KIRAN_PREFS_SCHEMA_NEW_DIR}
  DEPENDS ${KIRAN_PREFS_GENERATED_SCHEMA} ${KIRAN_PREFS_FIXTURE_DIR}/prefs-power.gschema.xml
          ${KIRAN_PREFS_FIXTURE_DIR}/prefs-appearance.gschema.xml
  COMMENT "Compiling new-schema fixtures for test-prefs-background"
  VERBATIM)

# 旧 Schema 夹具：缺 dynamic-background-* 键的 screensaver schema + power/appearance
add_custom_command(
  OUTPUT ${KIRAN_PREFS_SCHEMA_OLD_DIR}/gschemas.compiled
  COMMAND ${CMAKE_COMMAND} -E make_directory ${KIRAN_PREFS_SCHEMA_OLD_DIR}
  COMMAND ${CMAKE_COMMAND} -E copy_if_different ${KIRAN_PREFS_FIXTURE_DIR}/prefs-screensaver-old.gschema.xml
          ${KIRAN_PREFS_SCHEMA_OLD_DIR}/com.kylinsec.kiran.screensaver.gschema.xml
  COMMAND ${CMAKE_COMMAND} -E copy_if_different ${KIRAN_PREFS_FIXTURE_DIR}/prefs-power.gschema.xml
          ${KIRAN_PREFS_SCHEMA_OLD_DIR}/
  COMMAND ${CMAKE_COMMAND} -E copy_if_different ${KIRAN_PREFS_FIXTURE_DIR}/prefs-appearance.gschema.xml
          ${KIRAN_PREFS_SCHEMA_OLD_DIR}/
  COMMAND ${KIRAN_PREFS_GLIB_COMPILE_SCHEMAS} --strict ${KIRAN_PREFS_SCHEMA_OLD_DIR}
  DEPENDS ${KIRAN_PREFS_FIXTURE_DIR}/prefs-screensaver-old.gschema.xml
          ${KIRAN_PREFS_FIXTURE_DIR}/prefs-power.gschema.xml
          ${KIRAN_PREFS_FIXTURE_DIR}/prefs-appearance.gschema.xml
  COMMENT "Compiling old-schema fixtures for test-prefs-background"
  VERBATIM)

# INI 夹具：只含 power/appearance（screensaver schema 不可用），但保留至少一个 schema，
# 避免 glib 在完全没有 schema 时中止进程。
add_custom_command(
  OUTPUT ${KIRAN_PREFS_SCHEMA_INI_DIR}/gschemas.compiled
  COMMAND ${CMAKE_COMMAND} -E make_directory ${KIRAN_PREFS_SCHEMA_INI_DIR}
  COMMAND ${CMAKE_COMMAND} -E copy_if_different ${KIRAN_PREFS_FIXTURE_DIR}/prefs-power.gschema.xml
          ${KIRAN_PREFS_SCHEMA_INI_DIR}/
  COMMAND ${CMAKE_COMMAND} -E copy_if_different ${KIRAN_PREFS_FIXTURE_DIR}/prefs-appearance.gschema.xml
          ${KIRAN_PREFS_SCHEMA_INI_DIR}/
  COMMAND ${KIRAN_PREFS_GLIB_COMPILE_SCHEMAS} --strict ${KIRAN_PREFS_SCHEMA_INI_DIR}
  DEPENDS ${KIRAN_PREFS_FIXTURE_DIR}/prefs-power.gschema.xml
          ${KIRAN_PREFS_FIXTURE_DIR}/prefs-appearance.gschema.xml
  COMMENT "Compiling ini-fallback fixtures for test-prefs-background"
  VERBATIM)

add_custom_target(kiran-prefs-test-schemas
                  DEPENDS ${KIRAN_PREFS_SCHEMA_NEW_DIR}/gschemas.compiled
                          ${KIRAN_PREFS_SCHEMA_OLD_DIR}/gschemas.compiled
                          ${KIRAN_PREFS_SCHEMA_INI_DIR}/gschemas.compiled)

add_dependencies(test-background-coordinator kiran-prefs-test-schemas)

kiran_add_unit_test(
  test-prefs-background
  SOURCES test-prefs-background.cpp ${PROJECT_SOURCE_DIR}/src/prefs.cpp
  HEADERS ${PROJECT_SOURCE_DIR}/src/prefs.h
  LIBRARIES Qt5::DBus ${GSETTINGS_QT_LIBRARIES}
  INCLUDE_DIRS ${GSETTINGS_QT_INCLUDE_DIRS})

# 仅本测试目标替换 INI 路径：编译期宏在本目标内同时作用于 prefs.cpp 与测试代码，
# 生产构建不定义该宏，始终使用 config.h 的 SCREENSAVER_CONFIG_FILE。
set(KIRAN_PREFS_TEST_CONFIG_FILE ${CMAKE_CURRENT_BINARY_DIR}/prefs-test/kiran-screensaver.ini)
# 与 config.h.in 的 "/@CMAKE_INSTALL_SYSCONFDIR@/kiran-screensaver.ini" 保持同样的拼接方式
set(KIRAN_EXPECTED_CONFIG_FILE "/${CMAKE_INSTALL_SYSCONFDIR}/kiran-screensaver.ini")
target_compile_definitions(
  test-prefs-background
  PRIVATE KIRAN_TEST_SCREENSAVER_CONFIG_FILE="${KIRAN_PREFS_TEST_CONFIG_FILE}"
          KIRAN_EXPECTED_CONFIG_FILE="${KIRAN_EXPECTED_CONFIG_FILE}")

# 仅为该目标注入隔离用的 schema 目录，不修改通用 helper 及其他测试环境
set_tests_properties(
  test-prefs-background
  PROPERTIES
    ENVIRONMENT
    "QT_QPA_PLATFORM=offscreen;PREFS_TEST_SCHEMA_NEW=${KIRAN_PREFS_SCHEMA_NEW_DIR};PREFS_TEST_SCHEMA_OLD=${KIRAN_PREFS_SCHEMA_OLD_DIR};PREFS_TEST_SCHEMA_INI=${KIRAN_PREFS_SCHEMA_INI_DIR}"
)

add_dependencies(test-prefs-background kiran-prefs-test-schemas)

# 测试运行时会生成临时 INI，make clean 时一并清理（ADDITIONAL_CLEAN_FILES 需要 CMake >= 3.15）
if(NOT CMAKE_VERSION VERSION_LESS 3.15)
  set_property(TARGET test-prefs-background APPEND PROPERTY ADDITIONAL_CLEAN_FILES
                                                              "${KIRAN_PREFS_TEST_CONFIG_FILE}")
endif()
