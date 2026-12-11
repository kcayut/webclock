set(ble esp32/components/muse_gadget_ble)
set(link xplat/mg_link_setup)
if(CMAKE_SCRIPT_MODE_FILE)
    file(GLOB_RECURSE sdk_sources "esp32/*.c" "esp32/*.cpp" "xplat/*.c")
else()
    file(GLOB_RECURSE sdk_sources CONFIGURE_DEPENDS "esp32/*.c" "esp32/*.cpp" "xplat/*.c")
endif()
list(FILTER sdk_sources EXCLUDE REGEX "/mg_link_setup[.]c$")
idf_component_register(
    SRCS "transport.c" "link_setup_esp32.c" ${sdk_sources}
    LDFRAGMENTS "muse_psram.lf"
    PRIV_INCLUDE_DIRS "." protocols ${ble} ${ble}/include ${ble}/haptics ${ble}/smp ${ble}/seal
        esp32/components/muse_vstream/include esp32/components/log_tee/include
        esp32/components/secure_random/include esp32/components/muse_restart/include esp32/components/muse
        esp32/components/noise_core/include esp32/components/noise_device_key_auth/include
        esp32/components/network_proxy/include esp32/components/minimp3/include esp32/main
        xplat/libsbc/include xplat/liblc3/include xplat/mg_device_session/include ${link}/include ${link}/src
    PRIV_REQUIRES bt nvs_flash mbedtls esp_partition esp_timer esp_app_format esp_hw_support esp_wifi
        esp_http_client esp-tls tcp_transport esp_netif json
)
idf_component_add_link_dependency(FROM src TO rlcd_muse_sdk)
set_source_files_properties(esp32/components/muse/muse_chat_session.cpp PROPERTIES
    COMPILE_DEFINITIONS "cJSON_InitHooks=muse_chat_json_hooks;LOG_LOCAL_LEVEL=ESP_LOG_NONE"
    COMPILE_OPTIONS "-include;${CMAKE_CURRENT_SOURCE_DIR}/chat_tls_gate.h")
if(NOT CMAKE_BUILD_EARLY_EXPANSION)
    string(TIMESTAMP muse_build_epoch "%s" UTC)
    math(EXPR muse_build_time_floor "${muse_build_epoch} - 86400")
    if(muse_build_time_floor LESS 1796083200)
        set(muse_build_time_floor 1796083200)
    endif()
    set_source_files_properties(esp32/components/noise_device_key_auth/noise_device_key_time.c PROPERTIES
        COMPILE_DEFINITIONS "NOISE_DEVICE_KEY_BUILD_TIME_FLOOR=${muse_build_time_floor}ULL;CONFIG_HOMEHUB_SNTP_SERVER=\"time.facebook.com\"")
endif()
# The ESP32 transport and portable setup core each have their own token-proof header.
set_source_files_properties(link_setup_esp32.c ${link}/src/mg_token_proof.c
    PROPERTIES COMPILE_OPTIONS "-iquote${CMAKE_CURRENT_LIST_DIR}/${link}/include")
file(GLOB lc3_sources "xplat/liblc3/src/*.c")
set_source_files_properties(${lc3_sources} PROPERTIES
    COMPILE_DEFINITIONS "LC3_PLUS=0;LC3_PLUS_HR=0;LC3_DT_MASK=8;LC3_SR_MASK=6"
    COMPILE_OPTIONS "-O2;-ffast-math;-Wno-unused-function;-Wno-unused-const-variable")
target_compile_definitions(${COMPONENT_LIB} PRIVATE
    CONFIG_MUSE_HATCH=1 CONFIG_MUSE_HATCH_COMPACT_BUFFERS=1 CONFIG_MUSE_LATEST_REPLY=1 NOISE_CORE_SECURE_RANDOM=1
    CONFIG_MUSE_GADGET_BLE_AUDIO=1 CONFIG_MUSE_GADGET_BLE_STANDALONE=1
    CONFIG_MUSE_GADGET_BLE_LC3=1 LC3_ENC_LTPF=0 LC3_DEC_LTPF=0
    CONFIG_MUSE_GADGET_BLE_CAPTURE_HOLD_INTERNAL_KB=0
    CONFIG_MUSE_GADGET_BLE_CAPTURE_GUARD_INTERNAL_KB=0
    CONFIG_MUSE_GADGET_BLE_PLAY_BUFFER=16384
    CONFIG_MUSE_STACKS_IN_PSRAM=1
    CONFIG_MUSE_GADGET_BLE_MANUFACTURER="WebClock"
    CONFIG_MUSE_GADGET_BLE_NUS_LOG_TAGS=""
    MGH_MGCOMMANDS_H="mgcommands.h" MGLS_CRYPTO_PSA
    SBC_MAX_CHANNELS=1 SBC_WITH_4SB=0 SBC_SMALL_CRC=1 SBC_FAST_DCT=1
)
target_link_options(${COMPONENT_LIB} INTERFACE "-Wl,--wrap=ble_gap_terminate" "-Wl,-u,__wrap_ble_gap_terminate")
