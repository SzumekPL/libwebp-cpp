include(CMakeFindDependencyMacro)
find_dependency(Threads) # libwebp locks its one-time setup
include("${CMAKE_CURRENT_LIST_DIR}/libwebp_cpp-targets.cmake")
