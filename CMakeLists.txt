cmake_minimum_required(VERSION 3.16)
project(OpenFSDB VERSION 0.1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

find_package(ZLIB REQUIRED)

add_library(openfsdb
    src/decompression.cpp
    src/field_types.cpp
    src/tree_reader.cpp
    src/classic_vars.cpp
    src/event_vars.cpp
    src/mdf_vars.cpp
    src/xa5_vars.cpp
    src/value_reader.cpp
    src/document.cpp
)
target_include_directories(openfsdb PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<INSTALL_INTERFACE:include>
)
target_link_libraries(openfsdb PRIVATE ZLIB::ZLIB ${CMAKE_DL_LIBS})
target_compile_options(openfsdb PRIVATE -Wall -Wextra -Wpedantic)

add_executable(fsdbdump src/cli/fsdbdump.cpp)
target_link_libraries(fsdbdump PRIVATE openfsdb)
target_compile_options(fsdbdump PRIVATE -Wall -Wextra -Wpedantic)

include(GNUInstallDirs)
install(TARGETS openfsdb fsdbdump RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
        LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR})
install(DIRECTORY include/ DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})

include(CTest)
if(BUILD_TESTING)
    add_executable(openfsdb_smoke tests/smoke.cpp)
    target_link_libraries(openfsdb_smoke PRIVATE openfsdb)
    add_test(NAME openfsdb_smoke COMMAND openfsdb_smoke)
endif()
