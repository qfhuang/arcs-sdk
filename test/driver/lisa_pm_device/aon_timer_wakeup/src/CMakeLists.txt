listenai_library_named(app)

listenai_library_sources(test_aon_timer_wakeup.c)
listenai_include_directories(./)

target_link_libraries(app PRIVATE unity)
