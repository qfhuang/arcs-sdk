if (CONFIG_SDK_MODULE_LIBJPEG_TURBO)
    set(JPEG_TURBO_DIR ${CMAKE_CURRENT_SOURCE_DIR})
    
    # Set CMAKE_SYSTEM_PROCESSOR if not set (needed for cross-compilation)
    if(NOT CMAKE_SYSTEM_PROCESSOR)
        set(CMAKE_SYSTEM_PROCESSOR "riscv")
    endif()

    # GCC may report a false-positive stringop-overflow in the upstream
    # Huffman table optimizer when strict warnings are enabled. Keep this
    # third-party warning visible without failing the complete firmware build.
    add_compile_options(-Wno-error=stringop-overflow)
    
    # Configure libjpeg-turbo options for embedded system
    set(ENABLE_SHARED OFF CACHE BOOL "Build shared libraries" FORCE)
    set(ENABLE_STATIC ON CACHE BOOL "Build static libraries" FORCE)
    set(WITH_SIMD OFF CACHE BOOL "Include SIMD extensions" FORCE)
    set(WITH_JAVA OFF CACHE BOOL "Build Java wrapper" FORCE)
    set(WITH_TOOLS OFF CACHE BOOL "Build command-line tools" FORCE)
    set(WITH_TESTS OFF CACHE BOOL "Build regression tests" FORCE)

    if (CONFIG_SDK_MODULE_LIBJPEG_TURBO_BASELINE_TRIM)
        # Aggressive FLASH-saving trim opt-in. See Kconfig
        # SDK_MODULE_LIBJPEG_TURBO_BASELINE_TRIM for the full rationale.
        # TurboJPEG wrapper pulls in transupp + BMP/PPM I/O (for djpeg/cjpeg
        # CLI), ~tens of KB we don't need when only the plain libjpeg API
        # is used.
        set(WITH_TURBOJPEG OFF CACHE BOOL "Include TurboJPEG API library" FORCE)
        # MJPEG baseline uses Huffman coding — arithmetic coding is unused
        # and just costs FLASH (jaricom/jcarith/jdarith).
        set(WITH_ARITH_ENC OFF CACHE BOOL "Include arithmetic encoding support" FORCE)
        set(WITH_ARITH_DEC OFF CACHE BOOL "Include arithmetic decoding support" FORCE)
    else()
        # Full library: keep TurboJPEG wrapper + arithmetic coding so that
        # samples like jpeg_turbo_demo (uses tjCompress/tjDecompress) and
        # JPEG streams using non-Huffman entropy coding link/work.
        set(WITH_TURBOJPEG ON CACHE BOOL "Include TurboJPEG API library" FORCE)
        set(WITH_ARITH_ENC ON CACHE BOOL "Include arithmetic encoding support" FORCE)
        set(WITH_ARITH_DEC ON CACHE BOOL "Include arithmetic decoding support" FORCE)
    endif()
    
    # Use JPEG library version 8 API
    set(WITH_JPEG8 ON CACHE BOOL "Emulate libjpeg v8 API/ABI" FORCE)
    
    # Force inline must be enabled for correct Huffman decoding
    set(FORCE_INLINE ON CACHE BOOL "Force function inlining" FORCE)
    
    # Embedded platform specific configurations (MUST be set BEFORE include)
    # These override CMake's auto-detection which fails in cross-compilation
    
    # 1. INLINE: Force always_inline for critical functions (Huffman decode)
    set(INLINE "inline __attribute__((always_inline))" CACHE STRING "Inline method" FORCE)
    set(INLINE_WORKS TRUE CACHE BOOL "Inline works" FORCE)
    
    # 2. THREAD_LOCAL: Not supported on bare-metal RTOS
    #    Set HAVE_THREAD_LOCAL=1 to suppress warning (even though THREAD_LOCAL is empty)
    set(THREAD_LOCAL "" CACHE STRING "Thread-local storage" FORCE)
    set(HAVE_THREAD_LOCAL 1 CACHE BOOL "Thread-local storage available" FORCE)
    
    # 3. HIDDEN: Use GCC visibility attribute
    set(HIDDEN "__attribute__((visibility(\"hidden\")))" CACHE STRING "Hidden visibility" FORCE)
    
    # 4. RIGHT_SHIFT_IS_UNSIGNED: Assume normal arithmetic right shift
    #    RISC-V GCC uses arithmetic shift (sign-extension) for signed types
    set(RIGHT_SHIFT_IS_UNSIGNED 0 CACHE BOOL "Right shift behavior" FORCE)
    
    # 5. HAVE_BUILTIN_CTZL: GCC supports __builtin_ctzl for bit operations
    set(HAVE_BUILTIN_CTZL 1 CACHE BOOL "Has __builtin_ctzl" FORCE)
    
    # 6. SIZE_T: RISC-V 32-bit platform
    set(SIZE_T 4 CACHE STRING "sizeof(size_t)" FORCE)
    set(SIZEOF_SIZE_T 4 CACHE STRING "sizeof(size_t)" FORCE)
    
    # # 7. BUILD: Build date identifier
    # set(BUILD "20250118" CACHE STRING "Build date" FORCE)
    
    # [Perf] SDK default is -Os (size-optimized) which is too slow for
    # libjpeg-turbo's hot huffman/IDCT/upsample loops on a software decode
    # path. Override with -O3 -funroll-loops at THIS directory scope —
    # add_compile_options() at child scope appends to compile command AFTER
    # the parent's options, so our -O3 wins (last -O flag wins in GCC). The
    # SDK's `-Os` is added via cmake/common_compile_options.cmake at root
    # scope so it's earlier in the command line.
    #
    # AP core (Task 6, cross-core MJPEG decode offload) is the mirror-image
    # constraint: FLASH is the scarce resource there (partition down to tens
    # of KB after nano-specs trimming), not CPU — the whole point of moving
    # decode off CP is to spend AP cycles that were otherwise idle. -O3
    # -funroll-loops on the already-trimmed baseline decoder blew the AP
    # partition by tens of KB for a speed win nothing on that core needs at
    # 320x240@11fps. Keep the SDK's -Os default there; CP keeps -O3 below.
    if (NOT CONFIG_ARCS_AP_CORE)
        add_compile_options(-O3 -funroll-loops)
    endif()

    if (CONFIG_SDK_MODULE_LIBJPEG_TURBO_XXLDSP)
        add_compile_options(-march=rv32imafc_zba_zbb_zbc_zbs_xxldsp)
        include_directories(BEFORE $ENV{ARCS_BASE}/modules/nmsis/Core/Include)
        add_compile_definitions(USE_XXLDSP_RGB565=1 __DSP_PRESENT=1)
    endif()

    # [Build hygiene] Demote upstream-known false-positive warning so the
    # SDK's -Werror doesn't turn it into a hard build failure.
    #
    # GCC >= 11 emits -Wstringop-overflow for jchuff.c jpeg_gen_optimal_table:
    #   bits[codesize[i]]++  ← bits[] is UINT8[33] (MAX_CLEN+1=33)
    # The compiler cannot prove codesize[i] <= MAX_CLEN, but the JPEG spec
    # guarantees this bound. Keep the warning visible for diagnostic value
    # but don't fail CI on it. Pre-existing in upstream libjpeg-turbo and
    # also present in mainline.
    add_compile_options(-Wno-error=stringop-overflow)

    # Include the original CMakeLists.txt
    include(${CMAKE_CURRENT_SOURCE_DIR}/CMakeLists.txt.org)

if (CONFIG_SDK_MODULE_LIBJPEG_TURBO_BASELINE_TRIM)
    # --- FLASH trim: keep only 8-bit baseline JPEG decoder sources ---
    #
    # Gated on CONFIG_SDK_MODULE_LIBJPEG_TURBO_BASELINE_TRIM (Kconfig
    # default n) so existing samples that depend on encoder / 12-bit /
    # arithmetic paths keep linking unchanged. Opt-in via prj.conf.
    #
    # Upstream JPEG_SOURCES pulls the full 8/12/16-bit encoder + decoder +
    # lossless + ICC paths (~70 files) into jpeg-static. The ARCS SDK links
    # listenai libraries with --whole-archive, so --gc-sections cannot drop
    # unused objects. This project only needs baseline 8-bit MJPEG decode
    # (lsf_jpeg_server.c -> jpeg_read_header + jpeg_start_decompress +
    # jpeg_read_scanlines + JCS_RGB565 output). Physically removing the
    # unused .c files from the archive is the only way to shrink it.
    #
    # Kept (decoder + shared):
    #   jdapimin, jdapistd-8, jdatasrc, jdcoefct-8, jdcolor-8, jddctmgr-8,
    #   jdhuff, jdinput, jdmainct-8, jdmarker, jdmaster, jdphuff,
    #   jdpostct-8, jdsample-8, jerror, jcomapi,
    #   jidctint-8, jidctred-8, jmemmgr, jmemnobs, jutils-8
    # Dropped: all encoder (jc*), all 12/16-bit wrappers, lossless (*lossls,
    #   *lhuff, *diffct), ICC (jdicc/jcicc), jdatadst.
    #
    # Also dropped despite being decoder-adjacent, because this project never
    # sets cinfo->quantize_colors (grep confirms zero call sites outside the
    # IJG reference copy and the unrelated jpeg_turbo_show sample, which
    # explicitly forces it FALSE) and never requests colormapped output:
    #   - jpeg_nbits.c: its 64KB jpeg_nbits_table is only referenced by the
    #     Huffman ENCODER (jchuff.c / jcphuff.c), both already excluded above.
    #     Linking it into a decode-only build was dead weight.
    #   - jquant1-8.c / jquant2-8.c: jdmaster.c calls jinit_1pass_quantizer /
    #     jinit_2pass_quantizer unconditionally in source (gated at runtime
    #     by quantize_colors), same shape as the already-stubbed 12/16-bit
    #     paths below — stubbed instead of compiled for real.
    #   - jdtrans.c: only defines jpeg_read_coefficients (lossless
    #     transcoding entry point). Project-wide grep finds zero callers —
    #     unlike the quantizer, nothing internal calls it either, so it
    #     needs no stub, just isn't linked.
    #   - jdmerge-8.c (fused upsample+color-convert fast path): jdmaster.c's
    #     use_merged_upsample() short-circuits FALSE whenever
    #     cinfo->do_fancy_upsampling is TRUE (its very first check), and
    #     that field defaults TRUE in jdapimin.c. ap_vdec_handler.c never
    #     touches it, so jinit_merged_upsampler is provably unreachable for
    #     this project's decode path today — stubbed like the quantizer.
    #     CAUTION: if a future caller ever sets do_fancy_upsampling=FALSE
    #     (e.g. chasing more decode speed), this stub becomes reachable and
    #     wedges the AP core in an infinite loop. Re-add jdmerge-8.c to the
    #     keep list and drop the two merged-upsample stub lines below first.
    #   - jidctfst-8.c / jidctflt-8.c (alternate IDCT methods): jddctmgr.c's
    #     start_pass_idct() picks between islow/ifast/float via a switch on
    #     cinfo->dct_method, which JDCT_DEFAULT (jpeglib.h) resolves to
    #     JDCT_ISLOW and ap_vdec_handler.c never overrides. jidctint-8.c (the
    #     ISLOW table) stays; the ifast/float branches are provably dead —
    #     stubbed like the quantizer/merge cases above.
    #     CAUTION: same shape as do_fancy_upsampling above — if a future
    #     caller sets cinfo->dct_method to JDCT_IFAST or JDCT_FLOAT, this
    #     stub becomes reachable and wedges the AP core. Re-add the two
    #     files and drop the matching stub lines first.
    set(_JPEG_KEEP_PATTERNS
        "src/jdapimin\\.c$"
        "src/wrapper/jdapistd-8\\.c$"
        "src/jdatasrc\\.c$"
        "src/wrapper/jdcoefct-8\\.c$"
        "src/wrapper/jdcolor-8\\.c$"
        "src/wrapper/jddctmgr-8\\.c$"
        "src/jdhuff\\.c$"
        "src/jdinput\\.c$"
        "src/wrapper/jdmainct-8\\.c$"
        "src/jdmarker\\.c$"
        "src/jdmaster\\.c$"
        "src/jdphuff\\.c$"
        "src/wrapper/jdpostct-8\\.c$"
        "src/wrapper/jdsample-8\\.c$"
        "src/jerror\\.c$"
        "src/jcomapi\\.c$"
        "src/wrapper/jidctint-8\\.c$"
        "src/wrapper/jidctred-8\\.c$"
        "src/jmemmgr\\.c$"
        "src/jmemnobs\\.c$"
        "src/wrapper/jutils-8\\.c$"
    )

    # 这五个模块只有 AP 核用不到，CP 核必须保留 —— 2026-08-09 实测教训：
    # 一并裁掉会让 CP 在播放第一帧时死循环、整机静默无 fault。
    #   video_decoder_mjpeg.c:337,340 显式设置
    #       cinfo.do_fancy_upsampling = FALSE;  -> use_merged_upsample() 为真
    #                                           -> 调 jinit_merged_upsampler(jdmerge)
    #       cinfo.dct_method = JDCT_IFAST;      -> 调 jpeg_idct_ifast(jidctfst)
    #   （lisa_jpeg 的软回退与 wyy_platform_compat.c 也是同样的设置。）
    # AP 侧 ap_vdec_handler.c 只设 out_color_space=JCS_RGB565，其余全用默认值
    # （fancy=TRUE / JDCT_ISLOW / quantize_colors=FALSE），因此这些路径在 AP
    # 上确实不可达，裁掉安全，正好省出 AP flash。
    # 判断"stub 是否可达"必须查有没有代码覆盖 libjpeg 的默认值，只看
    # jdapimin.c 里的默认值会得出相反的错误结论。
    if (NOT CONFIG_ARCS_AP_CORE)
        list(APPEND _JPEG_KEEP_PATTERNS
            "src/wrapper/jdmerge-8\\.c$"
            "src/wrapper/jidctflt-8\\.c$"
            "src/wrapper/jidctfst-8\\.c$"
            "src/wrapper/jquant1-8\\.c$"
            "src/wrapper/jquant2-8\\.c$"
        )
    endif()

    get_target_property(_JPEG_SRCS jpeg-static SOURCES)
    set(_JPEG_TRIMMED "")
    foreach(_src IN LISTS _JPEG_SRCS)
        set(_keep FALSE)
        foreach(_pat IN LISTS _JPEG_KEEP_PATTERNS)
            if(_src MATCHES "${_pat}")
                set(_keep TRUE)
                break()
            endif()
        endforeach()
        if(_keep)
            list(APPEND _JPEG_TRIMMED "${_src}")
        endif()
    endforeach()
    # Stub unreachable init functions that the kept jdmaster.c / jdinput.c /
    # jdapistd.c still reference through never-taken branches (12/16-bit,
    # lossless, arithmetic, progressive secondary). The compiler cannot
    # DCE the calls because the precision/arith decisions happen at runtime,
    # but --whole-archive wouldn't help GC them anyway. The stubs are C-linkage
    # symbols with no prototype checking (we deliberately don't include
    # jpegint.h) — the linker resolves by name only. At runtime these paths
    # are excluded by the JPEG header check in lsf_jpeg_server.c: any
    # non-baseline-8-bit image bails with ERR_HDR before reaching these.
    set(_JPEG_STUB_FILE ${CMAKE_CURRENT_BINARY_DIR}/jstubs.c)
    file(WRITE ${_JPEG_STUB_FILE}
"/* AUTO-GENERATED by libjpeg-turbo/CMakeLists.txt.\n"
" * Stubs for features excluded at build time (non 8-bit, lossless, arith).\n"
" * Unreachable at runtime — baseline 8-bit MJPEG only. */\n"
"static void _jstub(void) { for (;;) { } }\n"
"#define JPEG_STUB(name) void name(void) { _jstub(); }\n"
"JPEG_STUB(jinit_lossless_decompressor)\n"
"JPEG_STUB(jinit_d_diff_controller)\n"
"JPEG_STUB(jinit_lhuff_decoder)\n"
"JPEG_STUB(jinit_arith_decoder)\n"

"JPEG_STUB(j12init_1pass_quantizer)\n"
"JPEG_STUB(j12init_2pass_quantizer)\n"
"JPEG_STUB(j12init_merged_upsampler)\n"
"JPEG_STUB(j12init_color_deconverter)\n"
"JPEG_STUB(j12init_upsampler)\n"
"JPEG_STUB(j12init_d_post_controller)\n"
"JPEG_STUB(j12init_lossless_decompressor)\n"
"JPEG_STUB(j12init_d_diff_controller)\n"
"JPEG_STUB(j12init_d_coef_controller)\n"
"JPEG_STUB(j12init_inverse_dct)\n"
"JPEG_STUB(j12init_d_main_controller)\n"
"JPEG_STUB(j16init_color_deconverter)\n"
"JPEG_STUB(j16init_upsampler)\n"
"JPEG_STUB(j16init_d_post_controller)\n"
"JPEG_STUB(j16init_lossless_decompressor)\n"
"JPEG_STUB(j16init_d_diff_controller)\n"
"JPEG_STUB(j16init_d_main_controller)\n"
)

    # AP 核额外裁掉的五个模块，其入口函数仍被保留的 jdmaster.c/jddctmgr.c
    # 通过运行期分支引用，需要 stub 让链接通过。CP 核保留了这些源文件，
    # 绝不能在 CP 上生成同名 stub —— 那既是重复定义，也正是 2026-08-09
    # 那次"CP 播放第一帧死循环"的成因（CP 会真的走进这些路径）。
    if (CONFIG_ARCS_AP_CORE)
        file(APPEND ${_JPEG_STUB_FILE}
"JPEG_STUB(jinit_1pass_quantizer)\n"
"JPEG_STUB(jinit_2pass_quantizer)\n"
"JPEG_STUB(jinit_merged_upsampler)\n"
"JPEG_STUB(jpeg_idct_ifast)\n"
"JPEG_STUB(jpeg_idct_float)\n"
        )
    endif()

    list(APPEND _JPEG_TRIMMED ${_JPEG_STUB_FILE})

    set_property(TARGET jpeg-static PROPERTY SOURCES ${_JPEG_TRIMMED})
    list(LENGTH _JPEG_SRCS _n_before)
    list(LENGTH _JPEG_TRIMMED _n_after)
    message(STATUS "libjpeg-turbo: trimmed jpeg-static sources ${_n_before} -> ${_n_after} (incl. jstubs.c)")
endif()
    # --- end trim ---

    if (CONFIG_SDK_MODULE_LIBJPEG_TURBO_APRAM_HEAP)
        # [Mem] Replace upstream jmemnobs.c (which uses system malloc → routes
        # to PSRAM heap on AP, suffers cache miss on every line) with our
        # APRAM-backed bump allocator.
        #
        # Gated on Kconfig APRAM_HEAP (default n) because jmem_apram.c
        # requires the caller to invoke jmem_apram_set_buffer(buf, size)
        # before any libjpeg API call. Samples that don't know about this
        # contract (jpeg_turbo_demo, jpeg_turbo_show, …) get the upstream
        # jmemnobs.c which uses system malloc.
        set_source_files_properties(${JPEG_TURBO_DIR}/src/jmemnobs.c
            PROPERTIES HEADER_FILE_ONLY TRUE)
        foreach(_tgt IN ITEMS turbojpeg-static jpeg-static)
            if(TARGET ${_tgt})
                target_sources(${_tgt} PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/jmem_apram.c)
                target_include_directories(${_tgt} PRIVATE ${JPEG_TURBO_DIR}/src)
            endif()
        endforeach()
    endif()
    
    # Fix SIZEOF_SIZE_T for RISC-V 32-bit (CMake detection returns 8 incorrectly)
    # This must be done AFTER include() as check_type_size() overrides our setting
    file(READ ${CMAKE_CURRENT_BINARY_DIR}/jconfigint.h JCONFIGINT_CONTENT)
    string(REPLACE "#define SIZEOF_SIZE_T  8" "#define SIZEOF_SIZE_T  4" JCONFIGINT_CONTENT "${JCONFIGINT_CONTENT}")
    file(WRITE ${CMAKE_CURRENT_BINARY_DIR}/jconfigint.h "${JCONFIGINT_CONTENT}")

    # Export include directories
    listenai_include_directories(${JPEG_TURBO_DIR}/src/)
    # Export jconfig.h path (generated config headers)
    listenai_include_directories(${CMAKE_CURRENT_BINARY_DIR})
    
    if (CONFIG_SDK_MODULE_LIBJPEG_TURBO_BASELINE_TRIM)
        # Link plain jpeg-static — drops the turbojpeg wrapper + BMP/PPM I/O
        # that turbojpeg-static would otherwise pull in.
        listenai_link_libraries(jpeg-static)
    else()
        # Default: export turbojpeg-static (which transitively contains all
        # of jpeg-static's symbols + the TurboJPEG API wrapper). Linking
        # both jpeg-static and turbojpeg-static would cause duplicate
        # symbol errors.
        listenai_link_libraries(turbojpeg-static)
    endif()
endif()
