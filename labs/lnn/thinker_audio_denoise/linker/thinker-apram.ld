#if CONFIG_MEM_APRAM_SIZE > 0
    .thinker.audio_denoise.apram.noinit (NOLOAD) : ALIGN(64) {
        . = ALIGN(64);
        __thinker_audio_denoise_apram_start = .;
        KEEP(*(.thinker.audio_denoise.apram.noinit))
        KEEP(*(.thinker.audio_denoise.apram.noinit.*))
        . = ALIGN(64);
        __thinker_audio_denoise_apram_end = .;
    } >APRAM
#endif
