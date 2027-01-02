idf_component_register(SRCS "main.c"
                            "ui/ui.c"
                            "ui/ui_fonts.c"
                            "ui/ui_lyrics.c"
    "ui/photo_cache.c"
                            "audio/audio.c"
                            "audio/gmf_backend.c"
                            "audio/mp3_meta.c"
                            "storage/sd_store.c"
                            "net/time_sync.c"
                            "net/wifi_mgr.c"
                            "net/resource_manifest.c"
                            "net/net_common.c"
                            "net/ota_update.c"
                            "net/download_mgr.c"
                            "net/online_music.c"
                            "qr/qrcodegen.c"
                            "wav/wav.c"
                            "bt/bt_ctrl.c"
                            "books/reader.c"
                            "voice/voice_probe.c"
                            "voice/voice.c"
                    INCLUDE_DIRS "." "ui" "audio" "storage" "net" "wav" "bt" "books" "qr" "voice"
                    REQUIRES esp32_s31_korvo
                             esp_mmap_assets
                             gmf_core gmf_io gmf_audio gmf_loader
                             esp_audio_codec esp_asrc nvs_flash
                             esp_wifi esp_netif esp_event lwip
                             esp_bt_audio
                             esp_timer espressif__esp_new_jpeg esp_driver_jpeg
                             esp_http_client app_update mbedtls espressif__cjson fatfs
                             espressif__esp-sr)

# W08：把 assets/ 下的字库、封面打包成 assets 分区镜像（mmap_assets 格式），
# 并生成 mmap_generate_assets.h 资源清单；FLASH_IN_PROJECT 让 flash 目标附带烧写该分区。
set(UI_ASSETS_DIR "${CMAKE_CURRENT_LIST_DIR}/../assets")
spiffs_create_partition_assets(assets "${UI_ASSETS_DIR}" FLASH_IN_PROJECT
    MMAP_FILE_SUPPORT_FORMAT ".bin"
    IMPORT_INC_PATH "${CMAKE_CURRENT_SOURCE_DIR}"
)
add_dependencies(${COMPONENT_LIB} assets_assets_bin)
