cmake_minimum_required(VERSION 3.19)

set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

find_package(listenai-cmake REQUIRED HINTS $ENV{ARCS_BASE})

project(arcs)

listenai_include_directories(
    ./
)

listenai_add_executable(${PROJECT_NAME})

# ARCS keeps the sample's original embedded image header. VenusA generates a
# separate header in the build directory for its larger, board-specific image.
if(BOARD STREQUAL "arcs_evb")
    set(DISPLAY_PORT_SOURCE src/display_port_arcs_evb.c)
    set(SAMPLE_JPEG_HEADER_NAME sample_jpeg.h)
elseif(BOARD STREQUAL "venusa_rd_evb")
    set(DISPLAY_PORT_SOURCE src/display_port_venusa_rd_evb.c)
    set(SAMPLE_JPEG_HEADER_NAME sample_jpeg_venusa.h)
    set(SAMPLE_JPEG_SOURCE ${CMAKE_CURRENT_SOURCE_DIR}/picture/NASA-clean_800x480.jpg)

    find_package(Python3 COMPONENTS Interpreter REQUIRED)

    set(SAMPLE_JPEG_GENERATED_DIR ${CMAKE_CURRENT_BINARY_DIR}/generated/jpeg_turbo_show)
    set(SAMPLE_JPEG_GENERATED_HEADER ${SAMPLE_JPEG_GENERATED_DIR}/${SAMPLE_JPEG_HEADER_NAME})
    set(SAMPLE_JPEG_GENERATOR ${CMAKE_CURRENT_SOURCE_DIR}/tools/bin2header.py)

    add_custom_command(
        OUTPUT ${SAMPLE_JPEG_GENERATED_HEADER}
        COMMAND ${CMAKE_COMMAND} -E make_directory ${SAMPLE_JPEG_GENERATED_DIR}
        COMMAND ${Python3_EXECUTABLE} ${SAMPLE_JPEG_GENERATOR}
                ${SAMPLE_JPEG_SOURCE} ${SAMPLE_JPEG_GENERATED_HEADER} sample_jpeg
        DEPENDS ${SAMPLE_JPEG_SOURCE} ${SAMPLE_JPEG_GENERATOR}
        COMMENT "Generating VenusA embedded JPEG header"
        VERBATIM
    )

    add_custom_target(jpeg_turbo_show_jpeg_header DEPENDS ${SAMPLE_JPEG_GENERATED_HEADER})
    add_dependencies(${PROJECT_NAME} jpeg_turbo_show_jpeg_header)
    target_include_directories(${PROJECT_NAME} PRIVATE ${SAMPLE_JPEG_GENERATED_DIR})
else()
    message(FATAL_ERROR "jpeg_turbo_show supports arcs_evb and venusa_rd_evb only")
endif()

target_compile_definitions(${PROJECT_NAME} PRIVATE
    SAMPLE_JPEG_HEADER=\"${SAMPLE_JPEG_HEADER_NAME}\"
)

target_sources(${PROJECT_NAME} PRIVATE
    src/main.c
    ${DISPLAY_PORT_SOURCE}
)
