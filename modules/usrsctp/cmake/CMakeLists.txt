if(DEFINED CONFIG_SDK_MODULE_USRSCTP)
    get_filename_component(USRSCTP_ROOT "${CMAKE_CURRENT_LIST_DIR}/.." ABSOLUTE)

    set(USRSCTP_SOURCES
        ${USRSCTP_ROOT}/usrsctplib/netinet/sctp_asconf.c
        ${USRSCTP_ROOT}/usrsctplib/netinet/sctp_auth.c
        ${USRSCTP_ROOT}/usrsctplib/netinet/sctp_bsd_addr.c
        ${USRSCTP_ROOT}/usrsctplib/netinet/sctp_callout.c
        ${USRSCTP_ROOT}/usrsctplib/netinet/sctp_cc_functions.c
        ${USRSCTP_ROOT}/usrsctplib/netinet/sctp_crc32.c
        ${USRSCTP_ROOT}/usrsctplib/netinet/sctp_indata.c
        ${USRSCTP_ROOT}/usrsctplib/netinet/sctp_input.c
        ${USRSCTP_ROOT}/usrsctplib/netinet/sctp_output.c
        ${USRSCTP_ROOT}/usrsctplib/netinet/sctp_pcb.c
        ${USRSCTP_ROOT}/usrsctplib/netinet/sctp_peeloff.c
        ${USRSCTP_ROOT}/usrsctplib/netinet/sctp_sha1.c
        ${USRSCTP_ROOT}/usrsctplib/netinet/sctp_ss_functions.c
        ${USRSCTP_ROOT}/usrsctplib/netinet/sctp_sysctl.c
        ${USRSCTP_ROOT}/usrsctplib/netinet/sctp_timer.c
        ${USRSCTP_ROOT}/usrsctplib/netinet/sctp_userspace.c
        ${USRSCTP_ROOT}/usrsctplib/netinet/sctp_usrreq.c
        ${USRSCTP_ROOT}/usrsctplib/netinet/sctputil.c
        ${USRSCTP_ROOT}/usrsctplib/netinet6/sctp6_usrreq.c
        ${USRSCTP_ROOT}/usrsctplib/user_environment.c
        ${USRSCTP_ROOT}/usrsctplib/user_mbuf.c
        ${USRSCTP_ROOT}/usrsctplib/user_recv_thread.c
        ${USRSCTP_ROOT}/usrsctplib/user_socket.c
    )

    listenai_library_named(usrsctp)
    listenai_library_sources(${USRSCTP_SOURCES})
    target_compile_definitions(usrsctp PRIVATE
        __Userspace__
        SCTP_SIMPLE_ALLOCATOR
        SCTP_PROCESS_LEVEL_LOCKS
        INET
        INET6
    )
    target_include_directories(usrsctp PUBLIC ${USRSCTP_ROOT}/usrsctplib)
    listenai_include_directories(${USRSCTP_ROOT}/usrsctplib)
endif()
