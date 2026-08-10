if(CONFIG_WIFI)
    if(DEFINED CONFIG_FPU)
        if(EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/ilpf32)
            set(FLOAT_DIR ilpf32)
        else()
            set(FLOAT_DIR ilp32f)
        endif()
    else()
        set(FLOAT_DIR ilp32)
    endif()

    if(CONFIG_WIFI_LWIP_DIFF_CORE)
        listenai_compile_definitions(CFG_AMP_IPC=1)
    endif()

    # Default: the full library set, SoftAP included.
    set(WIFI_LIB_DIR ${CMAKE_CURRENT_SOURCE_DIR}/${FLOAT_DIR})
    set(WIFI_SUPPLICANT_LIBS
        ${WIFI_LIB_DIR}/libwpa_supplicant_ap.a
        ${WIFI_LIB_DIR}/libwpa_supplicant_sta.a
    )

    # STA only: a separate build of the same library set with the AP/APM,
    # beacon and TIM paths compiled out. libwpa_supplicant_ap.a has no
    # counterpart there and must not be linked. Fall back to the full set when
    # an SDK tree does not ship the trimmed libraries, so the option stays
    # harmless for older checkouts.
    if(CONFIG_WIFI_STA_ONLY)
        if(EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/sta/${FLOAT_DIR})
            set(WIFI_LIB_DIR ${CMAKE_CURRENT_SOURCE_DIR}/sta/${FLOAT_DIR})
            set(WIFI_SUPPLICANT_LIBS ${WIFI_LIB_DIR}/libwpa_supplicant_sta.a)
        else()
            message(WARNING
                "CONFIG_WIFI_STA_ONLY=y but ${CMAKE_CURRENT_SOURCE_DIR}/sta/${FLOAT_DIR} "
                "is missing, linking the full WiFi library set instead")
        endif()
    endif()

    listenai_link_libraries(
        ${WIFI_LIB_DIR}/libplf.a
        ${WIFI_LIB_DIR}/libmodule.a
        ${WIFI_LIB_DIR}/libmoduledp.a
        ${WIFI_LIB_DIR}/libumac.a
        ${WIFI_LIB_DIR}/libumacdp.a
        ${WIFI_LIB_DIR}/liblmac.a
        ${WIFI_LIB_DIR}/liblmacdp.a
        ${WIFI_SUPPLICANT_LIBS}
    )
endif() # CONFIG_WIFI

if(CONFIG_WIFI_TX_BUF_COPY)
    listenai_compile_definitions(TX_BUF_COPY=1)
endif()
