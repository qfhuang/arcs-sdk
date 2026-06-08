# rust_sample.cmake — CMake helper for compiling per-sample Rust crates and
# linking them into ARCS SDK executables. Counterpart of zig_sample.cmake.
#
# Usage (in a sample's CMakeLists.txt):
#   set(LISTENAI_RUST_APP ${CMAKE_CURRENT_SOURCE_DIR})  # dir holding Cargo.toml
#   listenai_add_executable(${PROJECT_NAME})
#   include($ENV{ARCS_BASE}/modules/rust/rust_sample.cmake)
#   listenai_maybe_enable_rust_target(${PROJECT_NAME})
#   target_sources(${PROJECT_NAME} PRIVATE src/main.c)
#
# Effect:
#   1. Adds the modules/rust subdirectory (once-guard) — produces the
#      `arcs-rust-glue` OBJECT library plus cargo discovery (CARGO_BIN,
#      ARCS_RUST_DIR cache vars, arcs_rust_check validation target).
#      NOTE: the `arcs` crate is rlib-only, so there is no `arcs-rust`
#      IMPORTED target. The sample's own staticlib build pulls in the
#      arcs rlib transitively via Cargo's path dependency.
#   2. Runs `cargo build` against the sample's own Cargo.toml to produce
#      lib<pkg>.a where <pkg> is the [package].name in the sample's Cargo.toml.
#   3. Creates IMPORTED target <TARGET>-rust-app pointing at lib<pkg>.a.
#   4. Links the sample's .a (whole-archive to preserve #[no_mangle]
#      extern "C" symbols from dead-code elimination) + arcs-rust-glue
#      (C shim from modules/rust/CMakeLists.txt) into ${TARGET}.

function(listenai_maybe_enable_rust_target TARGET)
    if(NOT DEFINED LISTENAI_RUST_APP)
        return()
    endif()

    # ── Once-guard the shared adapter build (cargo discovery + glue) ──
    # The adapter file uses an internal ARCS_RUST_CMAKE_INCLUDED guard,
    # but we also gate add_subdirectory on the absence of arcs-rust-glue
    # so multi-sample top-level builds don't re-enter.
    if(NOT TARGET arcs-rust-glue)
        add_subdirectory($ENV{ARCS_BASE}/modules/rust modules-rust)
    endif()

    # ── Find cargo (match modules/rust/CMakeLists.txt HINTS) ──────────
    # CARGO_BIN is cached by the adapter include above, but re-resolve
    # defensively in case this helper is included before the adapter
    # (e.g. cached config-replay scenarios).
    if(NOT CARGO_BIN)
        find_program(CARGO_BIN cargo
            HINTS
                /usr/local/opt/rustup/bin       # macOS Intel Homebrew keg-only rustup
                /opt/homebrew/opt/rustup/bin    # macOS Apple Silicon Homebrew
                $ENV{HOME}/.cargo/bin           # rustup-init default
        )
        if(NOT CARGO_BIN)
            message(FATAL_ERROR
                "cargo not found.\n"
                "Install rustup via https://rustup.rs (or `brew install rustup` on macOS).")
        endif()
    endif()

    # ── Parse the sample's [package].name from its Cargo.toml ─────────
    set(SAMPLE_CARGO_TOML ${LISTENAI_RUST_APP}/Cargo.toml)
    if(NOT EXISTS ${SAMPLE_CARGO_TOML})
        message(FATAL_ERROR
            "LISTENAI_RUST_APP=${LISTENAI_RUST_APP} but no Cargo.toml there.")
    endif()
    file(READ ${SAMPLE_CARGO_TOML} _TOML_TEXT)
    if(_TOML_TEXT MATCHES "name[ \t]*=[ \t]*\"([^\"]+)\"")
        set(SAMPLE_PKG ${CMAKE_MATCH_1})
    else()
        message(FATAL_ERROR "Could not parse [package].name from ${SAMPLE_CARGO_TOML}")
    endif()
    # cargo replaces - with _ in artifact filenames
    string(REPLACE "-" "_" SAMPLE_LIB_BASE ${SAMPLE_PKG})

    # ── Pick the Rust target triple (match the SDK float ABI) ─────────
    # CONFIG_FPU builds the C SDK hard-float (rv32imafc / ilp32f), so Rust must
    # use the matching hard-float target or the final link fails on an ABI
    # mismatch. The sample's .cargo/config.toml `[build] target` must agree.
    if(CONFIG_FPU)
        set(RUST_TARGET riscv32imafc-unknown-none-elf)
    else()
        set(RUST_TARGET riscv32imac-unknown-none-elf)
    endif()

    # ── Pick profile + output dir (sample-local cargo-out/) ───────────
    set(SAMPLE_OUT_DIR ${CMAKE_CURRENT_BINARY_DIR}/cargo-out)
    if(CMAKE_BUILD_TYPE STREQUAL "Debug")
        set(SAMPLE_PROFILE     dev)
        set(SAMPLE_PROFILE_DIR debug)
    else()
        set(SAMPLE_PROFILE     release)
        set(SAMPLE_PROFILE_DIR release)
    endif()
    set(SAMPLE_LIB_OUT
        ${SAMPLE_OUT_DIR}/${RUST_TARGET}/${SAMPLE_PROFILE_DIR}/lib${SAMPLE_LIB_BASE}.a)

    # ── DEPENDS list: every .rs and Cargo.toml under LISTENAI_RUST_APP ─
    file(GLOB_RECURSE SAMPLE_RS CONFIGURE_DEPENDS
         ${LISTENAI_RUST_APP}/src/*.rs
         ${LISTENAI_RUST_APP}/Cargo.toml)

    # Cargo invocation: working dir is the sample dir (where its
    # Cargo.toml lives), CARGO_TARGET_DIR points at the sample-local
    # cargo-out/. The sample's staticlib bundles the arcs rlib via
    # cargo's path dep, so no extra build-step deps are needed.
    # Run cargo hermetically: the surrounding C-oriented CI environment may
    # export RUSTC_WRAPPER / RUSTFLAGS / RUSTC etc. (e.g. a ccache/sccache
    # wrapper or global rustflags) that perturb cargo — including its host
    # target-info probe (`rustc - --print=cfg`), which has been observed to
    # fail with a stray-stdin error on the CI runner even though the build is
    # correct everywhere else. Clear those so the sample build depends only on
    # the toolchain + the sample's own .cargo/config. `env -u` is a no-op when
    # the var is unset (i.e. on a clean local build).
    add_custom_command(
        OUTPUT  ${SAMPLE_LIB_OUT}
        COMMAND ${CMAKE_COMMAND} -E env
                CARGO_TARGET_DIR=${SAMPLE_OUT_DIR}
                env -u RUSTC_WRAPPER -u RUSTC_WORKSPACE_WRAPPER
                    -u CARGO_BUILD_RUSTC_WRAPPER -u RUSTC -u CARGO_BUILD_RUSTC
                    -u RUSTFLAGS -u CARGO_ENCODED_RUSTFLAGS -u CARGO_BUILD_RUSTFLAGS
                ${CARGO_BIN} build --profile ${SAMPLE_PROFILE} -p ${SAMPLE_PKG}
        WORKING_DIRECTORY ${LISTENAI_RUST_APP}
        DEPENDS ${SAMPLE_RS}
        COMMENT "Building Rust sample ${SAMPLE_PKG} (${SAMPLE_PROFILE})")

    set(SAMPLE_BUILD_TARGET ${TARGET}-rust-app-build)
    add_custom_target(${SAMPLE_BUILD_TARGET} DEPENDS ${SAMPLE_LIB_OUT})

    set(SAMPLE_IMPORTED ${TARGET}-rust-app)
    add_library(${SAMPLE_IMPORTED} STATIC IMPORTED)
    set_target_properties(${SAMPLE_IMPORTED} PROPERTIES
        IMPORTED_LOCATION ${SAMPLE_LIB_OUT})
    add_dependencies(${SAMPLE_IMPORTED} ${SAMPLE_BUILD_TARGET})

    # ── Link: sample's .a (whole-archive) + C shim ────────────────────
    # No `arcs-rust` target — the sample staticlib already contains
    # arcs's compiled code via the cargo rlib dependency path.
    # --whole-archive is required so #[no_mangle] extern "C" entry
    # points (defined via the arcs::entry! macro) survive linker DCE.
    target_link_libraries(${TARGET} PRIVATE arcs-rust-glue)
    target_link_options(${TARGET} PRIVATE
        -Wl,--whole-archive $<TARGET_FILE:${SAMPLE_IMPORTED}> -Wl,--no-whole-archive)
    add_dependencies(${TARGET} ${SAMPLE_IMPORTED})

    message(STATUS "Rust sample wired: ${TARGET} ← ${SAMPLE_PKG} (lib${SAMPLE_LIB_BASE}.a)")
endfunction()
