if(CONFIG_ACMF OR CONFIG_ACMF_TUNNER_AUDIO_PLAY)

listenai_psram_library_named(audio_manager)

if(CONFIG_ACMF)

listenai_library_sources(
    acmf.c
    utils/audio_resample.c
)

if(CONFIG_ACMF_CARD_ADC)
    listenai_library_sources(card/card_adc.c)
endif()

if(CONFIG_ACMF_CARD_DAC)
    listenai_library_sources(card/card_dac.c)
endif()

if(CONFIG_ACMF_CARD_I2S)
    listenai_library_sources(card/card_i2s.c)
endif()

if(CONFIG_ACMF_CARD_BT)
    listenai_library_sources(card/card_bt.c)
endif()

if(CONFIG_ACMF_BT_PROFILE)
    listenai_library_sources(acmf_bt.c)
endif()

endif()

if(CONFIG_ACMF_TUNNER_AUDIO_PLAY)
    listenai_library_sources(utils/tunner/tunner_audio_play.c)
endif()

listenai_include_directories(
    ${CMAKE_CURRENT_SOURCE_DIR}
    ${CMAKE_CURRENT_SOURCE_DIR}/utils
    ${CMAKE_CURRENT_SOURCE_DIR}/utils/tunner
)

endif()
