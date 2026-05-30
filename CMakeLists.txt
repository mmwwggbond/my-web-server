cmake_minimum_required(VERSION 3.8)
project(web)

if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE Debug)
endif()

aux_source_directory(${PROJECT_SOURCE_DIR} SRC)
set(EXECUTABLE_OUTPUT_PATH /home/mm/testsocket/server2)
set(CMAKE_CXX_STANDARD 14)
add_executable(server ${SRC})
target_link_libraries(server pthread mysqlclient)
