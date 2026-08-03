if(DEFINED CONFIG_SDK_MODULE_LIBSRTP)
    get_filename_component(LIBSRTP_ROOT "${CMAKE_CURRENT_LIST_DIR}/.." ABSOLUTE)

    set(LIBSRTP_SOURCES
        ${LIBSRTP_ROOT}/srtp/srtp.c
        ${LIBSRTP_ROOT}/crypto/cipher/aes.c
        ${LIBSRTP_ROOT}/crypto/cipher/aes_icm.c
        ${LIBSRTP_ROOT}/crypto/cipher/cipher.c
        ${LIBSRTP_ROOT}/crypto/cipher/cipher_test_cases.c
        ${LIBSRTP_ROOT}/crypto/cipher/null_cipher.c
        ${LIBSRTP_ROOT}/crypto/hash/auth.c
        ${LIBSRTP_ROOT}/crypto/hash/auth_test_cases.c
        ${LIBSRTP_ROOT}/crypto/hash/hmac.c
        ${LIBSRTP_ROOT}/crypto/hash/null_auth.c
        ${LIBSRTP_ROOT}/crypto/hash/sha1.c
        ${LIBSRTP_ROOT}/crypto/kernel/alloc.c
        ${LIBSRTP_ROOT}/crypto/kernel/crypto_kernel.c
        ${LIBSRTP_ROOT}/crypto/kernel/err.c
        ${LIBSRTP_ROOT}/crypto/kernel/key.c
        ${LIBSRTP_ROOT}/crypto/math/datatypes.c
        ${LIBSRTP_ROOT}/crypto/replay/rdb.c
        ${LIBSRTP_ROOT}/crypto/replay/rdbx.c
    )

    file(MAKE_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/srtp2)
    configure_file(
        ${LIBSRTP_ROOT}/include/srtp.h
        ${CMAKE_CURRENT_BINARY_DIR}/srtp2/srtp.h
        COPYONLY
    )

    listenai_library_named(libsrtp)
    listenai_library_sources(${LIBSRTP_SOURCES})

    target_compile_definitions(libsrtp PRIVATE HAVE_CONFIG_H)
    target_compile_options(libsrtp PRIVATE -Wno-incompatible-pointer-types)
    target_include_directories(libsrtp
        PUBLIC
            ${CMAKE_CURRENT_BINARY_DIR}
            ${LIBSRTP_ROOT}/include
            ${LIBSRTP_ROOT}/crypto/include
        PRIVATE
            ${CMAKE_CURRENT_LIST_DIR}
    )

    listenai_include_directories(
        ${CMAKE_CURRENT_BINARY_DIR}
        ${LIBSRTP_ROOT}/include
        ${LIBSRTP_ROOT}/crypto/include
    )
endif()
