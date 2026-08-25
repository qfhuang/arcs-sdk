#if CONFIG_MEM_APRAM_SIZE > 0
    .thinker.snoring.apram.noinit (NOLOAD) : ALIGN(64) {
        . = ALIGN(64);
        __thinker_snoring_apram_start = .;
        KEEP(*(.thinker.snoring.apram.noinit))
        KEEP(*(.thinker.snoring.apram.noinit.*))
        . = ALIGN(64);
        __thinker_snoring_apram_end = .;
    } >APRAM
#endif
