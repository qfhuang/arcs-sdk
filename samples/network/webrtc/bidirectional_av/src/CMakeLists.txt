listenai_library_named(app)

listenai_library_sources(
    main.c
    network.c
    platform_time.c
    camera.c
    audio.c
    video_chunk.c
    webrtc_session.c
    ca_certificate.c
)

listenai_include_directories(
    ./
)
