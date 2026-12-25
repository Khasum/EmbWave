# Only the desktop decoder needs protoc and a runtime.
find_package(Protobuf 3.15 QUIET)
if(NOT TARGET protobuf::protoc OR NOT TARGET protobuf::libprotobuf-lite)
    include(FetchContent)
    set(protobuf_BUILD_TESTS OFF CACHE BOOL "" FORCE)
    set(protobuf_INSTALL OFF CACHE BOOL "" FORCE)
    set(protobuf_BUILD_SHARED_LIBS OFF CACHE BOOL "" FORCE)
    set(protobuf_MSVC_STATIC_RUNTIME OFF CACHE BOOL "" FORCE)
    if(POLICY CMP0135)
        cmake_policy(SET CMP0135 NEW)
    endif()
    FetchContent_Declare(protobuf
        URL https://codeload.github.com/protocolbuffers/protobuf/tar.gz/refs/tags/v21.12
        URL_HASH SHA256=22fdaf641b31655d4b2297f9981fa5203b2866f8332d3c6333f6b0107bb320de)
    FetchContent_MakeAvailable(protobuf)
    if(MINGW AND CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
        # Protobuf diagnostics use __FILE__ in both the static runtime and
        # headers. Keep useful source locations without the builder's home path.
        target_compile_options(libprotobuf-lite PUBLIC
            "$<$<CONFIG:Release>:-ffile-prefix-map=${protobuf_SOURCE_DIR}=protobuf>")
    endif()
endif()

set(schema "${CMAKE_CURRENT_SOURCE_DIR}/protocol/snapshot.proto")
add_custom_command(
    OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/snapshot.pb.cc" "${CMAKE_CURRENT_BINARY_DIR}/snapshot.pb.h"
    # Some MinGW builds of protoc cannot address non-ASCII parent paths.
    COMMAND ${CMAKE_COMMAND} -E copy_if_different "${schema}" snapshot.proto
    COMMAND protobuf::protoc --cpp_out=. --proto_path=. snapshot.proto
    DEPENDS "${schema}" protobuf::protoc VERBATIM)
add_library(embwave_protocol STATIC "${CMAKE_CURRENT_BINARY_DIR}/snapshot.pb.cc")
target_include_directories(embwave_protocol PUBLIC "${CMAKE_CURRENT_BINARY_DIR}")
target_link_libraries(embwave_protocol PUBLIC protobuf::libprotobuf-lite)
