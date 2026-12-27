cmake_minimum_required(VERSION 3.20)
set(header include/sol/optional_implementation.hpp)
file(SHA256 "${header}" digest)
if(digest STREQUAL "1cbf9dc4e5a065bccfe486f54be4ffca445851df4beee1fa4b3cc6c20605bfce")
    execute_process(
        COMMAND patch -f -p1 -i "${CMAKE_CURRENT_LIST_DIR}/fix-optional-ref-emplace-for-new-clang.patch"
        COMMAND_ERROR_IS_FATAL ANY
    )
    file(SHA256 "${header}" digest)
endif()
if(NOT digest STREQUAL "6119654c0850781449f59d6d3c19d5a646c4741091c343c45e91e4e0c4a8f894")
    message(FATAL_ERROR "Unexpected sol2 ${header} SHA256: ${digest}")
endif()
