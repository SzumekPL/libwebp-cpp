cmake_minimum_required(VERSION 3.24)
project(libwebp_cpp LANGUAGES C CXX)

include(FetchContent)
include(GNUInstallDirs)
FetchContent_Declare(libwebp
    GIT_REPOSITORY https://github.com/webmproject/libwebp.git
    GIT_TAG        v1.6.0 # .github/upstream-check.sh reads and bumps this line
    GIT_SHALLOW    TRUE
    SOURCE_SUBDIR  none # only downloads; added below, where EXCLUDE_FROM_ALL can be given
)
FetchContent_MakeAvailable(libwebp)

# Static libraries only: no command-line tools, no extras, no mux library. WEBP_USE_THREAD stays ON: it puts
# libwebp's one-time setup behind a mutex, so the first calls may come from several threads (not on Windows).
set(BUILD_SHARED_LIBS OFF)
foreach(part ANIM_UTILS CWEBP DWEBP GIF2WEBP IMG2WEBP VWEBP WEBPINFO LIBWEBPMUX WEBPMUX EXTRAS)
    set(WEBP_BUILD_${part} OFF)
endforeach()
set(build_type "${CMAKE_BUILD_TYPE}")
# EXCLUDE_FROM_ALL also drops libwebp's own install rules (it has no option for that): ours below put
# libwebp where it cannot overwrite a system libwebp.
add_subdirectory(${libwebp_SOURCE_DIR} ${libwebp_BINARY_DIR} EXCLUDE_FROM_ALL)
if(NOT build_type) # libwebp changes an empty build type to Release, for the user's whole project
    unset(CMAKE_BUILD_TYPE CACHE)
endif()
# The same objects as one library of our own: libwebp already exports its targets, and CMake refuses to
# generate when a target is in two export sets.
find_package(Threads REQUIRED)
add_library(libwebp_cpp_c STATIC
    $<TARGET_OBJECTS:webpdecode> $<TARGET_OBJECTS:webpencode> $<TARGET_OBJECTS:webpdsp>
    $<TARGET_OBJECTS:webputils> $<TARGET_OBJECTS:sharpyuv> $<TARGET_OBJECTS:webpdemux>)
set_target_properties(libwebp_cpp_c PROPERTIES LINKER_LANGUAGE C)
target_link_libraries(libwebp_cpp_c PRIVATE Threads::Threads)
target_include_directories(libwebp_cpp_c PUBLIC
    $<BUILD_INTERFACE:${libwebp_SOURCE_DIR}/src>
    $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}/libwebp_cpp>)

# C++17 stand-ins for std::expected and std::span (header-only; the header picks std:: when it can).
# SOURCE_SUBDIR points nowhere on purpose: we only need their headers, not their CMake projects.
FetchContent_Declare(tl_expected
    GIT_REPOSITORY https://github.com/TartanLlama/expected.git
    GIT_TAG        v1.3.1
    GIT_SHALLOW    TRUE
    SOURCE_SUBDIR  none)
FetchContent_Declare(span_lite
    GIT_REPOSITORY https://github.com/martinmoene/span-lite.git
    GIT_TAG        v0.11.0
    GIT_SHALLOW    TRUE
    SOURCE_SUBDIR  none)
FetchContent_MakeAvailable(tl_expected span_lite)

add_library(libwebp_cpp INTERFACE)
add_library(libwebp_cpp::libwebp_cpp ALIAS libwebp_cpp) # same name as after find_package
target_include_directories(libwebp_cpp INTERFACE
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<BUILD_INTERFACE:${tl_expected_SOURCE_DIR}/include>
    $<BUILD_INTERFACE:${span_lite_SOURCE_DIR}/include>
    # libwebp_cpp/ first: our webp/*.h and stand-ins win over other copies in the same prefix
    $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}/libwebp_cpp>
    $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>)
target_link_libraries(libwebp_cpp INTERFACE libwebp_cpp_c)
target_compile_features(libwebp_cpp INTERFACE cxx_std_17)

# cmake --install, then find_package(libwebp_cpp CONFIG) + libwebp_cpp::libwebp_cpp.
install(FILES include/webp.hpp DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
# libwebp's headers and the stand-ins in a subdirectory, so they never overwrite another package's copy of
# the same files (a system libwebp installs webp/*.h too).
foreach(header decode demux encode mux_types types)
    install(FILES ${libwebp_SOURCE_DIR}/src/webp/${header}.h DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}/libwebp_cpp/webp)
endforeach()
install(FILES ${tl_expected_SOURCE_DIR}/include/tl/expected.hpp DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}/libwebp_cpp/tl)
install(FILES ${span_lite_SOURCE_DIR}/include/nonstd/span.hpp DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}/libwebp_cpp/nonstd)
install(TARGETS libwebp_cpp libwebp_cpp_c EXPORT libwebp_cpp-targets)
install(EXPORT libwebp_cpp-targets NAMESPACE libwebp_cpp:: DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/libwebp_cpp)
install(FILES cmake/libwebp_cpp-config.cmake DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/libwebp_cpp)

enable_testing()
add_executable(webp_test test/webp_test.cpp)
target_link_libraries(webp_test PRIVATE libwebp_cpp)
if(NOT MSVC AND NOT APPLE) # GNU ld and lld: the test makes C's allocations fail
    target_link_options(webp_test PRIVATE -Wl,--wrap=malloc,--wrap=calloc)
    target_compile_definitions(webp_test PRIVATE WRAP_MALLOC)
endif()
add_test(NAME webp_test COMMAND webp_test)
