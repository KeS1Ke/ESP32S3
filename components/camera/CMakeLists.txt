# One backend per Kconfig choice. Self-contained; main/ui link it later.
set(CAMERA_SRCS "")
set(CAMERA_PRIV_REQUIRES esp_timer freertos board esp_psram heap log)

if(CONFIG_S3_MEDIA_CAMERA_DVP)
    list(APPEND CAMERA_SRCS "src/camera_dvp.cpp" "src/camera_sccb.cpp")
    list(APPEND CAMERA_PRIV_REQUIRES esp32-camera)
else()
    # CONFIG_S3_MEDIA_CAMERA_NONE (or unset during early config)
    list(APPEND CAMERA_SRCS "src/camera_stub.c")
endif()

idf_component_register(SRCS ${CAMERA_SRCS}
                       INCLUDE_DIRS "include"
                       PRIV_INCLUDE_DIRS "src"
                       REQUIRES esp_common
                       PRIV_REQUIRES ${CAMERA_PRIV_REQUIRES})

if(CONFIG_S3_MEDIA_CAMERA_DVP)
    target_compile_options(${COMPONENT_LIB} PRIVATE
        "$<$<COMPILE_LANGUAGE:CXX>:-std=gnu++23;-fno-exceptions;-fno-rtti>")
    foreach(sym SCCB_Probe SCCB_Read SCCB_Write SCCB_Read16 SCCB_Write16
                SCCB_Read_Addr16_Val16 SCCB_Write_Addr16_Val16)
        # --wrap creates synthetic references during linking; force the wrapper
        # archive member into the link even when no C object references it.
        target_link_libraries(${COMPONENT_LIB} INTERFACE
                              "-Wl,--wrap=${sym}" "-Wl,--undefined=__wrap_${sym}")
    endforeach()
endif()
