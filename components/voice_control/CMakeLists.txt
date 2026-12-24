idf_component_register(SRCS "src/voice_control.c" "src/voice_session.cpp" "src/voice_pcm.c" "src/voice_policy.c" "src/voice_model.c"
                       INCLUDE_DIRS "include"
                       PRIV_INCLUDE_DIRS "src"
                       REQUIRES esp_common
                       PRIV_REQUIRES resource_guard esp_partition media esp_timer esp_psram freertos espressif__esp-sr)
target_compile_options(${COMPONENT_LIB} PRIVATE
    "$<$<COMPILE_LANGUAGE:CXX>:-std=gnu++23;-fno-exceptions;-fno-rtti>")
set_source_files_properties(src/voice_pcm.c PROPERTIES COMPILE_OPTIONS "-O2")
