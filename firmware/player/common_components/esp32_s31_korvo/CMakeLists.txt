# ==============================================================================
# esp32_s31_korvo —— 板级支持包（BSP），厂家提供，本工程未修改
# ==============================================================================
# BSP 的作用：把"这块板子怎么接线"封装成函数，上层只写业务，不碰 GPIO 编号。
# 全部实现都在同目录的 esp32_s31_korvo.c（1184 行），一个文件覆盖所有外设：
#
#   include/bsp/display.h   bsp_display_start()           LCD(800x480 RGB) + 触摸(GT1151) + LVGL 适配
#   include/bsp/camera.h    bsp_camera_open/start/get_frame()   SC101 DVP，V4L2 风格接口
#   include/bsp/audio.h     bsp_audio_init()              ES8389 编解码，I2S 通路
#   include/bsp/sdcard.h    bsp_sdcard_mount/unmount()    SDMMC 4 线
#   include/bsp/button.h    bsp_iot_button_create()       板载按键
#   include/bsp/led.h       bsp_led_set_rgb()             WS2812 状态灯
#   include/bsp/esp32_s31_korvo.h  引脚定义、屏幕分辨率等宏（BSP_LCD_H_RES 等）
#   include/bsp/adc_calibration（priv_include 里的实现）   电池电压采样校准
#
# 上层用法统一是：main.c 里 #include "bsp/esp32_s31_korvo.h"，然后调 bsp_xxx()。
# 由于 INCLUDE_DIRS 是 "include"，所以头文件路径带 bsp/ 前缀。
# ==============================================================================

idf_component_register(
    SRCS "esp32_s31_korvo.c" "esp32_s31_adc_calibration.c"
    INCLUDE_DIRS "include"              # 对外：bsp/*.h
    PRIV_INCLUDE_DIRS "priv_include"    # 仅组件内部可见：bsp_adc_calibration.h
    # REQUIRES 列的是 BSP 自己要用到的 IDF 驱动与第三方组件：
    #   esp_adc / esp_driver_gpio / esp_driver_i2c / esp_driver_i2s  片上外设驱动
    #   esp_lcd / esp_lvgl_adapter        LCD 面板驱动 + LVGL 桥接
    #   button / espressif__esp_lcd_touch_gt1151 / led_strip   按键、触摸、灯珠
    #   esp_driver_cam / esp_cam_sensor / esp_sccb_intf / esp_video   摄像头链路
    #     esp_cam_sensor 来自工程内 components/（本地 2.4.0，见 dependencies.lock）
    #   esp_driver_sdmmc / fatfs / sdmmc  SD 卡与文件系统
    # 注意 espressif__ 前缀：managed_components 里的目录名会加上命名空间前缀，
    # CMake 里必须写这个名字，而 idf_component.yml 里写的是 espressif/xxx。
    REQUIRES esp_adc esp_driver_gpio esp_driver_i2c esp_driver_i2s esp_hw_support esp_lcd
             esp_lvgl_adapter button espressif__esp_lcd_touch_gt1151 led_strip
             esp_driver_cam esp_cam_sensor esp_sccb_intf esp_video
             esp_driver_sdmmc fatfs sdmmc)

# WHOLE_ARCHIVE：链接时把这个组件的整个静态库都塞进镜像，而不是"用到哪个符号才拿哪个"。
# 原因：BSP 里很多初始化是靠构造函数/注册表隐式生效的，被裁掉就会静默失效。
# 代价是固件会大一点，对 8 MB 的 app 分区无所谓。
idf_component_set_property(${COMPONENT_NAME} WHOLE_ARCHIVE TRUE)
