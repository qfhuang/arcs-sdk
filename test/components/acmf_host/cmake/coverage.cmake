cmake_minimum_required(VERSION 3.20)

if(DEFINED ACMF_COVERAGE_CLEAN_DIR)
    file(GLOB_RECURSE acmf_coverage_gcda_files
        LIST_DIRECTORIES FALSE
        "${ACMF_COVERAGE_CLEAN_DIR}/*.gcda"
    )
    list(LENGTH acmf_coverage_gcda_files acmf_coverage_gcda_count)
    if(acmf_coverage_gcda_files)
        file(REMOVE ${acmf_coverage_gcda_files})
    endif()
    message(STATUS
        "ACMF coverage removed ${acmf_coverage_gcda_count} stale .gcda file(s)")
    return()
endif()

option(ACMF_ENABLE_COVERAGE "Enable ACMF host-test coverage reporting" OFF)
set(ACMF_COVERAGE_SCRIPT "${CMAKE_CURRENT_LIST_FILE}")

function(acmf_add_coverage_target)
    if(NOT ACMF_ENABLE_COVERAGE)
        return()
    endif()

    set(coverage_dir "${CMAKE_BINARY_DIR}/coverage")
    set(gcovr_base_args
        --root "${CMAKE_CURRENT_SOURCE_DIR}/../../.."
        --object-directory "${CMAKE_BINARY_DIR}"
        --gcov-executable "${ACMF_COVERAGE_GCOV_COMMAND}"
        --exclude ".*/test/components/acmf_host/.*"
        --exclude ".*/modules/unity/.*"
    )
    set(core_filters
        --filter ".*/components/acmf/acmf\\.c$"
        --filter ".*/components/acmf/utils/audio_resample\\.c$"
    )
    set(adapter_tuner_filters
        --filter ".*/components/acmf/card/.*\\.c$"
        --filter ".*/components/acmf/acmf_bt\\.c$"
        --filter ".*/components/acmf/utils/tunner/tunner_audio_play\\.c$"
    )

    add_custom_target(coverage
        COMMAND "${CMAKE_COMMAND}"
                "-DACMF_COVERAGE_CLEAN_DIR=${CMAKE_BINARY_DIR}"
                -P "${ACMF_COVERAGE_SCRIPT}"
        COMMAND ${CMAKE_COMMAND} -E rm -rf "${coverage_dir}"
        COMMAND ${CMAKE_COMMAND} -E make_directory "${coverage_dir}"
        COMMAND ${CMAKE_CTEST_COMMAND}
                --test-dir "${CMAKE_BINARY_DIR}"
                --output-on-failure
        COMMAND "${Python3_EXECUTABLE}" -m gcovr
                ${gcovr_base_args}
                ${core_filters}
                ${adapter_tuner_filters}
                --html-details "${coverage_dir}/index.html"
                --cobertura "${coverage_dir}/coverage.xml"
                --cobertura-pretty
                --txt -
                --print-summary
        COMMAND "${Python3_EXECUTABLE}" -m gcovr
                ${gcovr_base_args}
                ${core_filters}
                --txt -
                --print-summary
                --fail-under-line 85
        COMMAND "${Python3_EXECUTABLE}" -m gcovr
                ${gcovr_base_args}
                ${adapter_tuner_filters}
                --txt -
                --print-summary
                --fail-under-line 75
        DEPENDS ${ARGN}
        USES_TERMINAL
        VERBATIM
        COMMENT "Run ACMF host tests and enforce coverage thresholds"
    )
endfunction()

if(NOT ACMF_ENABLE_COVERAGE)
    return()
endif()

if(NOT CMAKE_C_COMPILER_ID MATCHES "^(GNU|Clang|AppleClang)$")
    message(FATAL_ERROR
        "ACMF_ENABLE_COVERAGE requires GCC, Clang, or AppleClang")
endif()

find_package(Python3 REQUIRED COMPONENTS Interpreter)
execute_process(
    COMMAND "${Python3_EXECUTABLE}" -m gcovr --version
    RESULT_VARIABLE gcovr_result
    OUTPUT_VARIABLE gcovr_version
    ERROR_VARIABLE gcovr_error
    OUTPUT_STRIP_TRAILING_WHITESPACE
    ERROR_STRIP_TRAILING_WHITESPACE
)
set(gcovr_install_hint
    "${Python3_EXECUTABLE} -m pip install gcovr==8.4")
if(NOT gcovr_result STREQUAL "0")
    message(FATAL_ERROR
        "ACMF_ENABLE_COVERAGE requires gcovr 8.4 in ${Python3_EXECUTABLE}'s environment.\n"
        "Install it with: ${gcovr_install_hint}\n${gcovr_error}")
endif()
string(REGEX MATCH "^gcovr[ \t]+([^ \r\n]+)" gcovr_version_match
    "${gcovr_version}")
set(gcovr_detected_version "${CMAKE_MATCH_1}")
if(NOT gcovr_version_match OR NOT gcovr_detected_version STREQUAL "8.4")
    message(FATAL_ERROR
        "ACMF_ENABLE_COVERAGE requires gcovr 8.4, but '${gcovr_version}' was reported.\n"
        "Install it with: ${gcovr_install_hint}")
endif()
message(STATUS "ACMF coverage uses gcovr ${gcovr_detected_version}")

function(acmf_read_gcov_major executable result_var major_var output_var)
    if(NOT IS_ABSOLUTE "${executable}" OR NOT EXISTS "${executable}")
        set(${result_var} "NOT_FOUND" PARENT_SCOPE)
        set(${major_var} "" PARENT_SCOPE)
        set(${output_var} "not found" PARENT_SCOPE)
        return()
    endif()
    execute_process(
        COMMAND "${executable}" --version
        RESULT_VARIABLE gcov_result
        OUTPUT_VARIABLE gcov_output
        ERROR_VARIABLE gcov_error
        OUTPUT_STRIP_TRAILING_WHITESPACE
        ERROR_STRIP_TRAILING_WHITESPACE
    )
    set(gcov_version_output "${gcov_output}${gcov_error}")
    string(REGEX MATCH "([0-9]+)\\.[0-9]+(\\.[0-9]+)?"
        gcov_version_match "${gcov_version_output}")
    set(${result_var} "${gcov_result}" PARENT_SCOPE)
    set(${major_var} "${CMAKE_MATCH_1}" PARENT_SCOPE)
    set(${output_var} "${gcov_version_output}" PARENT_SCOPE)
endfunction()

function(acmf_read_llvm_cov_major executable result_var major_var output_var)
    execute_process(
        COMMAND "${executable}" --version
        RESULT_VARIABLE llvm_cov_result
        OUTPUT_VARIABLE llvm_cov_output
        ERROR_VARIABLE llvm_cov_error
        OUTPUT_STRIP_TRAILING_WHITESPACE
        ERROR_STRIP_TRAILING_WHITESPACE
    )
    string(REGEX MATCH "[Vv]ersion[ \t]+([0-9]+)" llvm_cov_version_match
        "${llvm_cov_output}")
    set(${result_var} "${llvm_cov_result}" PARENT_SCOPE)
    set(${major_var} "${CMAKE_MATCH_1}" PARENT_SCOPE)
    set(${output_var} "${llvm_cov_output}${llvm_cov_error}" PARENT_SCOPE)
endfunction()

function(acmf_quote_gcovr_executable executable output_var)
    string(REPLACE "'" "'\"'\"'" quoted_executable "${executable}")
    set(${output_var} "'${quoted_executable}'" PARENT_SCOPE)
endfunction()

if(CMAKE_C_COMPILER_ID STREQUAL "AppleClang")
    set(acmf_gcov_executable "${CMAKE_CURRENT_LIST_DIR}/llvm-gcov.sh")
elseif(CMAKE_C_COMPILER_ID STREQUAL "GNU")
    get_property(acmf_gcov_cache_type
        CACHE ACMF_GCOV_EXECUTABLE PROPERTY TYPE)
    if(acmf_gcov_cache_type STREQUAL "INTERNAL")
        unset(ACMF_GCOV_EXECUTABLE CACHE)
    endif()
    set(acmf_gcov_override "${ACMF_GCOV_EXECUTABLE}")
    set(ACMF_GCOV_EXECUTABLE "${acmf_gcov_override}" CACHE STRING
        "Explicit path to the gcov paired with the GNU C compiler" FORCE)
    get_filename_component(acmf_compiler_dir "${CMAKE_C_COMPILER}" DIRECTORY)
    get_filename_component(acmf_compiler_name "${CMAKE_C_COMPILER}" NAME)
    execute_process(
        COMMAND "${CMAKE_C_COMPILER}" -dumpmachine
        RESULT_VARIABLE acmf_target_result
        OUTPUT_VARIABLE acmf_compiler_target
        ERROR_VARIABLE acmf_target_error
        OUTPUT_STRIP_TRAILING_WHITESPACE
        ERROR_STRIP_TRAILING_WHITESPACE
    )
    execute_process(
        COMMAND "${CMAKE_C_COMPILER}" -dumpfullversion
        RESULT_VARIABLE acmf_version_result
        OUTPUT_VARIABLE acmf_compiler_version
        ERROR_VARIABLE acmf_version_error
        OUTPUT_STRIP_TRAILING_WHITESPACE
        ERROR_STRIP_TRAILING_WHITESPACE
    )
    if(NOT acmf_version_result STREQUAL "0" OR NOT acmf_compiler_version)
        execute_process(
            COMMAND "${CMAKE_C_COMPILER}" -dumpversion
            RESULT_VARIABLE acmf_version_result
            OUTPUT_VARIABLE acmf_compiler_version
            ERROR_VARIABLE acmf_version_error
            OUTPUT_STRIP_TRAILING_WHITESPACE
            ERROR_STRIP_TRAILING_WHITESPACE
        )
    endif()
    string(REGEX MATCH "^([0-9]+)" acmf_compiler_version_match
        "${acmf_compiler_version}")
    set(acmf_compiler_major "${CMAKE_MATCH_1}")
    if(NOT acmf_target_result STREQUAL "0" OR NOT acmf_compiler_target OR
       NOT acmf_version_result STREQUAL "0" OR NOT acmf_compiler_major)
        message(FATAL_ERROR
            "Could not query GNU compiler identity.\n"
            "Compiler: ${CMAKE_C_COMPILER}\n"
            "Target: ${acmf_compiler_target}${acmf_target_error}\n"
            "Version: ${acmf_compiler_version}${acmf_version_error}\n"
            "Set ACMF_GCOV_EXECUTABLE to the matching gcov path.")
    endif()
    execute_process(
        COMMAND "${CMAKE_C_COMPILER}" -print-prog-name=gcov
        RESULT_VARIABLE acmf_print_gcov_result
        OUTPUT_VARIABLE acmf_print_gcov
        ERROR_VARIABLE acmf_print_gcov_error
        OUTPUT_STRIP_TRAILING_WHITESPACE
        ERROR_STRIP_TRAILING_WHITESPACE
    )

    set(acmf_gcov_candidates)
    set(acmf_gcov_candidate_names)
    if(ACMF_GCOV_EXECUTABLE)
        list(APPEND acmf_gcov_candidates "${ACMF_GCOV_EXECUTABLE}")
    else()
        if(acmf_print_gcov_result STREQUAL "0" AND
           IS_ABSOLUTE "${acmf_print_gcov}")
            list(APPEND acmf_gcov_candidates "${acmf_print_gcov}")
        endif()
        if(acmf_compiler_name MATCHES "^(.*)gcc(-[0-9]+)?$")
            list(APPEND acmf_gcov_candidate_names
                "${CMAKE_MATCH_1}gcov${CMAKE_MATCH_2}")
        endif()
        list(APPEND acmf_gcov_candidate_names
            "${acmf_compiler_target}-gcov"
            "gcov-${acmf_compiler_major}"
        )
        if(acmf_print_gcov_result STREQUAL "0" AND acmf_print_gcov AND
           NOT IS_ABSOLUTE "${acmf_print_gcov}")
            list(APPEND acmf_gcov_candidate_names "${acmf_print_gcov}")
        endif()
        list(APPEND acmf_gcov_candidate_names gcov)
        list(REMOVE_DUPLICATES acmf_gcov_candidate_names)

        foreach(acmf_gcov_candidate_name IN LISTS acmf_gcov_candidate_names)
            get_filename_component(acmf_gcov_candidate
                "${acmf_gcov_candidate_name}" ABSOLUTE
                BASE_DIR "${acmf_compiler_dir}")
            list(APPEND acmf_gcov_candidates "${acmf_gcov_candidate}")
        endforeach()
        foreach(acmf_gcov_candidate_name IN LISTS acmf_gcov_candidate_names)
            get_filename_component(acmf_gcov_program_name
                "${acmf_gcov_candidate_name}" NAME)
            unset(acmf_gcov_path_program)
            unset(acmf_gcov_path_program CACHE)
            find_program(acmf_gcov_path_program
                NAMES "${acmf_gcov_program_name}")
            if(acmf_gcov_path_program)
                list(APPEND acmf_gcov_candidates "${acmf_gcov_path_program}")
            endif()
        endforeach()
        unset(acmf_gcov_path_program)
        unset(acmf_gcov_path_program CACHE)
        list(REMOVE_DUPLICATES acmf_gcov_candidates)
    endif()

    set(acmf_gcov_candidate_details)
    foreach(acmf_gcov_candidate IN LISTS acmf_gcov_candidates)
        acmf_read_gcov_major(
            "${acmf_gcov_candidate}"
            acmf_gcov_result
            acmf_gcov_major
            acmf_gcov_output
        )
        string(REGEX MATCH "^[^\r\n]*" acmf_gcov_output_line
            "${acmf_gcov_output}")
        if(acmf_gcov_result STREQUAL "0" AND
           acmf_gcov_major STREQUAL acmf_compiler_major)
            set(acmf_gcov_executable "${acmf_gcov_candidate}")
            break()
        endif()
        if(acmf_gcov_result STREQUAL "0")
            list(APPEND acmf_gcov_candidate_details
                "${acmf_gcov_candidate} [major ${acmf_gcov_major}: ${acmf_gcov_output_line}]")
        else()
            list(APPEND acmf_gcov_candidate_details
                "${acmf_gcov_candidate} [${acmf_gcov_output_line}]")
        endif()
    endforeach()
    if(NOT acmf_gcov_executable)
        string(JOIN "\n  " acmf_gcov_candidate_report
            ${acmf_gcov_candidate_details})
        message(FATAL_ERROR
            "Could not find gcov major ${acmf_compiler_major} for GNU compiler.\n"
            "Compiler: ${CMAKE_C_COMPILER}\n"
            "Compiler version: ${acmf_compiler_version}\n"
            "Target: ${acmf_compiler_target}\n"
            "-print-prog-name=gcov: ${acmf_print_gcov}${acmf_print_gcov_error}\n"
            "Candidates:\n  ${acmf_gcov_candidate_report}\n"
            "Set ACMF_GCOV_EXECUTABLE to the matching gcov path.")
    endif()
else()
    set(acmf_llvm_cov_override "${ACMF_LLVM_COV_EXECUTABLE}")
    set(ACMF_LLVM_COV_EXECUTABLE "${acmf_llvm_cov_override}" CACHE STRING
        "Explicit path to llvm-cov matching the Clang C compiler" FORCE)
    string(REGEX MATCH "^[0-9]+" acmf_clang_major
        "${CMAKE_C_COMPILER_VERSION}")
    if(NOT acmf_clang_major)
        message(FATAL_ERROR
            "Could not parse the Clang major version: ${CMAKE_C_COMPILER_VERSION}")
    endif()

    if(ACMF_LLVM_COV_EXECUTABLE)
        set(acmf_llvm_cov_executable "${ACMF_LLVM_COV_EXECUTABLE}")
    else()
        get_filename_component(acmf_compiler_dir "${CMAKE_C_COMPILER}" DIRECTORY)
        foreach(acmf_llvm_cov_candidate
                "${acmf_compiler_dir}/llvm-cov"
                "${acmf_compiler_dir}/llvm-cov-${acmf_clang_major}")
            if(EXISTS "${acmf_llvm_cov_candidate}")
                acmf_read_llvm_cov_major(
                    "${acmf_llvm_cov_candidate}"
                    acmf_candidate_result
                    acmf_candidate_major
                    acmf_candidate_output
                )
                if(acmf_candidate_result STREQUAL "0" AND
                   acmf_candidate_major STREQUAL acmf_clang_major)
                    set(acmf_llvm_cov_executable "${acmf_llvm_cov_candidate}")
                    break()
                endif()
            endif()
        endforeach()
        if(NOT acmf_llvm_cov_executable)
            unset(acmf_llvm_cov_program CACHE)
            find_program(acmf_llvm_cov_program
                NAMES "llvm-cov-${acmf_clang_major}")
            if(NOT acmf_llvm_cov_program)
                unset(acmf_llvm_cov_program CACHE)
                find_program(acmf_llvm_cov_program NAMES llvm-cov)
            endif()
            if(acmf_llvm_cov_program)
                set(acmf_llvm_cov_executable "${acmf_llvm_cov_program}")
            endif()
            unset(acmf_llvm_cov_program CACHE)
        endif()
    endif()

    if(NOT acmf_llvm_cov_executable OR
       NOT IS_ABSOLUTE "${acmf_llvm_cov_executable}" OR
       NOT EXISTS "${acmf_llvm_cov_executable}")
        message(FATAL_ERROR
            "Clang ${acmf_clang_major} requires a matching llvm-cov. "
            "Set ACMF_LLVM_COV_EXECUTABLE explicitly.")
    endif()
    acmf_read_llvm_cov_major(
        "${acmf_llvm_cov_executable}"
        acmf_llvm_cov_result
        acmf_llvm_cov_major
        acmf_llvm_cov_output
    )
    if(NOT acmf_llvm_cov_result STREQUAL "0" OR
       NOT acmf_llvm_cov_major STREQUAL acmf_clang_major)
        message(FATAL_ERROR
            "Clang ${CMAKE_C_COMPILER_VERSION} requires llvm-cov major "
            "${acmf_clang_major}, but '${acmf_llvm_cov_output}' was reported by "
            "${acmf_llvm_cov_executable}.")
    endif()

    set(acmf_wrapper_dir "${CMAKE_BINARY_DIR}/cmake")
    set(acmf_gcov_executable "${acmf_wrapper_dir}/acmf-llvm-gcov.sh")
    file(MAKE_DIRECTORY "${acmf_wrapper_dir}")
    set(acmf_llvm_cov_shell_path "${acmf_llvm_cov_executable}")
    string(REPLACE "\\" "\\\\" acmf_llvm_cov_shell_path
        "${acmf_llvm_cov_shell_path}")
    string(REPLACE "\"" "\\\"" acmf_llvm_cov_shell_path
        "${acmf_llvm_cov_shell_path}")
    string(REPLACE "$" "\\$" acmf_llvm_cov_shell_path
        "${acmf_llvm_cov_shell_path}")
    string(REPLACE "`" "\\`" acmf_llvm_cov_shell_path
        "${acmf_llvm_cov_shell_path}")
    file(WRITE "${acmf_gcov_executable}"
        "#!/bin/sh\nexec \"${acmf_llvm_cov_shell_path}\" gcov \"$@\"\n")
    file(CHMOD "${acmf_gcov_executable}" PERMISSIONS
        OWNER_READ OWNER_WRITE OWNER_EXECUTE
        GROUP_READ GROUP_EXECUTE
        WORLD_READ WORLD_EXECUTE
    )
endif()

acmf_quote_gcovr_executable(
    "${acmf_gcov_executable}" ACMF_COVERAGE_GCOV_COMMAND)
message(STATUS "ACMF coverage uses gcov command: ${acmf_gcov_executable}")

add_compile_options(-O0 -g --coverage)
add_link_options(--coverage)
