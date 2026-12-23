idf_component_register(SRCS "main.c"
                            "ui/ui.c"
                            "audio/audio.c"
                            "storage/sd_store.c"
                            "wav/wav.c"
                    INCLUDE_DIRS "." "ui" "audio" "storage" "wav"
                    REQUIRES esp32_s31_korvo)
