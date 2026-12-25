# 工程根 CMakeLists.txt —— 只声明工程名 + 组件搜索路径
cmake_minimum_required(VERSION 3.5)

# BSP 放在 common_components/ 下，必须挂进来，否则报
# "Failed to resolve component 'esp32_s31_korvo'"
set(EXTRA_COMPONENT_DIRS
    ${CMAKE_CURRENT_LIST_DIR}/common_components
)

include($ENV{IDF_PATH}/tools/cmake/project.cmake)

# W07：IDF 6.1 bluedroid 的 bta_dm_act.c 在 -Werror 下触发
# -Wstringop-truncation 误报（与 bt_audio 官方例程一致，关闭该告警）
add_compile_options(-Wno-stringop-truncation)

project(player)
