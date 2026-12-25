idf_component_register(SRCS "main.c"
                            "ui/ui.c"
                            "audio/audio.c"
                            "audio/gmf_backend.c"
                            "storage/sd_store.c"
                            "wav/wav.c"
                            "bt/bt_ctrl.c"
                    INCLUDE_DIRS "." "ui" "audio" "storage" "wav" "bt"
                    REQUIRES esp32_s31_korvo
                             gmf_core gmf_io gmf_audio gmf_loader
                             esp_audio_codec esp_asrc nvs_flash
                             esp_bt_audio)
