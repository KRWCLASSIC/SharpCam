set(SC_TEST_SOURCES main.cpp test_pixel.cpp test_uuid.cpp test_abi.cpp)
if(WIN32)
  list(APPEND SC_TEST_SOURCES
    test_shm.cpp
    test_acl.cpp
    test_windows_backends.cpp
    # the DirectShow filter is compiled into the test too, so it can be driven directly (it is not exported)
    ${CMAKE_SOURCE_DIR}/src/Native/backends/win_dshow/dshow_filter.cpp
    ${CMAKE_SOURCE_DIR}/src/Native/backends/win_common/frame_feeder.cpp)
endif()

add_executable(sharpcam_tests ${SC_TEST_SOURCES})
target_link_libraries(sharpcam_tests PRIVATE sharpcam_common sharpcam)
if(WIN32)
  target_include_directories(sharpcam_tests PRIVATE
    ${CMAKE_SOURCE_DIR}/src/Native/api
    ${CMAKE_SOURCE_DIR}/src/Native/backends/win_common
    ${CMAKE_SOURCE_DIR}/src/Native/backends/win_dshow)
  target_link_libraries(sharpcam_tests PRIVATE mfplat mf mfuuid ole32 uuid)
endif()
add_test(NAME sharpcam_tests COMMAND sharpcam_tests)
