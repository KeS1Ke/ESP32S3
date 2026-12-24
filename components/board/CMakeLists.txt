idf_component_register(SRCS "src/board.c" "src/board_io.cpp" "src/board_lcd.c"
                            "src/board_touch.c" "src/board_accel.cpp" "src/board_keys.c" "src/board_sd.c"
                       INCLUDE_DIRS "include"
                       PRIV_INCLUDE_DIRS "src"
                       REQUIRES lvgl esp_driver_i2c esp_common
                       PRIV_REQUIRES esp_lcd esp_driver_spi esp_driver_gpio esp_timer freertos
                                     fatfs sdmmc esp_driver_sdspi)

target_compile_options(${COMPONENT_LIB} PRIVATE
    "$<$<COMPILE_LANGUAGE:CXX>:-std=gnu++23;-fno-exceptions;-fno-rtti>")
