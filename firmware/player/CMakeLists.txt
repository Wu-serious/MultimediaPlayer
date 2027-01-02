# 工程根 CMakeLists.txt —— 只声明工程名 + 组件搜索路径
cmake_minimum_required(VERSION 3.5)

# BSP 放在 common_components/ 下，必须挂进来，否则报
# "Failed to resolve component 'esp32_s31_korvo'"
set(EXTRA_COMPONENT_DIRS
    ${CMAKE_CURRENT_LIST_DIR}/common_components
)

include($ENV{IDF_PATH}/tools/cmake/project.cmake)

# W08：ui_font_default.h 通过 LV_FONT_CUSTOM_INCLUDE 注入 LVGL 配置，
# 所有包含 lvgl.h 的组件都要能找到它（LVGL 自身也在其中），故设为全局包含目录
include_directories("${CMAKE_CURRENT_LIST_DIR}/main/ui")

# W07：IDF 6.1 bluedroid 的 bta_dm_act.c 在 -Werror 下触发
# -Wstringop-truncation 误报（与 bt_audio 官方例程一致，关闭该告警）
add_compile_options(-Wno-stringop-truncation)
# W15：切换 -Os 后 GCC 内联分析新增 format-truncation 告警（均为定长缓冲安全拷贝），仅豁免其为错误
add_compile_options(-Wno-error=format-truncation)

set(PROJECT_VER "0.7.0")
project(player)
