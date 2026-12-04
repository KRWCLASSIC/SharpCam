add_executable(cpp-colorbar main.cpp)
target_link_libraries(cpp-colorbar PRIVATE sharpcam)
target_include_directories(cpp-colorbar PRIVATE ${CMAKE_SOURCE_DIR}/src/Native/include)
