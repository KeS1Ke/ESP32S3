if(NOT EXISTS "${CMAKE_CURRENT_LIST_DIR}/web/remote.html")
    message(FATAL_ERROR "components/remote_control/web/remote.html missing: the control page is embedded by the component")
endif()

idf_component_register(SRCS "src/remote_control.c" "src/remote_protocol.cpp"
                       INCLUDE_DIRS "include"
                       PRIV_INCLUDE_DIRS "src"
                       REQUIRES esp_common
                       PRIV_REQUIRES resource_guard media voice_control camera json esp_http_server esp_netif esp_timer esp_hw_support freertos log
                       EMBED_TXTFILES "web/remote.html")

target_compile_options(${COMPONENT_LIB} PRIVATE
    "$<$<COMPILE_LANGUAGE:CXX>:-std=gnu++23;-fno-exceptions;-fno-rtti>")
