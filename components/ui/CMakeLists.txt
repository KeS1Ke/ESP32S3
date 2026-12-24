idf_component_register(SRCS "src/ui_state.c" "src/ui_widgets.c" "src/ui_menu.c" "src/ui_home.c" "src/ui_modules.c"
                            "src/ui_gallery.c" "src/ui_audio.c" "src/ui_video.c" "src/ui_video_keys.c" "src/ui_camera.c" "src/ui_wifi.c" "src/ui_shell.c"
                       INCLUDE_DIRS "include"
                       PRIV_INCLUDE_DIRS "src"
                       REQUIRES settings_store
                       PRIV_REQUIRES remote_control voice_control lvgl board media camera wifi esp_timer freertos
                       EMBED_FILES "${CMAKE_SOURCE_DIR}/assets/school-320x240.rgb565"
                                   "${CMAKE_SOURCE_DIR}/assets/school-240x320.rgb565"
                                   "${CMAKE_SOURCE_DIR}/assets/icons/icon-settings.rgb565a8"
                                   "${CMAKE_SOURCE_DIR}/assets/icons/icon-gallery.rgb565a8"
                                   "${CMAKE_SOURCE_DIR}/assets/icons/icon-video.rgb565a8"
                                   "${CMAKE_SOURCE_DIR}/assets/icons/icon-audio.rgb565a8"
                                   "${CMAKE_SOURCE_DIR}/assets/icons/icon-camera.rgb565a8"
                                   "${CMAKE_SOURCE_DIR}/assets/icons/icon-modules.rgb565a8")

# sdkconfig.defaults selects -O2 globally. Keep LVGL's per-pixel renderer at
# -O2 in debug configurations as well.
idf_component_get_property(lvgl_lib lvgl__lvgl COMPONENT_LIB)
target_compile_options(${lvgl_lib} PRIVATE -O2)
