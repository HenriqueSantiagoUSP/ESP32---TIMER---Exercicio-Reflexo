idf_component_register(SRCS "gptimer.c"
                    INCLUDE_DIRS "."
                    REQUIRES esp_hw_support esp_driver_gpio esp_driver_gptimer esp_timer)
