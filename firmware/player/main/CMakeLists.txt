idf_component_register(SRCS "main.c"
                            "ui/ui.c"
                            "audio/audio.c"
                    INCLUDE_DIRS "." "ui" "audio"
                    REQUIRES esp32_s31_korvo)
