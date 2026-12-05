add_executable(rbxl_cli main.cpp)
set_target_properties(rbxl_cli PROPERTIES OUTPUT_NAME rbxl)
target_link_libraries(rbxl_cli PRIVATE rbxl)
target_include_directories(rbxl_cli PRIVATE ${CMAKE_SOURCE_DIR}/src)

# `download-assets` needs HTTPS. libcurl is optional so the rest of the CLI
# still builds without it; the command then reports that it is unavailable.
find_package(CURL QUIET)
if(CURL_FOUND)
  target_sources(rbxl_cli PRIVATE download.cpp)
  target_link_libraries(rbxl_cli PRIVATE CURL::libcurl)
  target_compile_definitions(rbxl_cli PRIVATE RBXL_CLI_HAS_CURL=1)
else()
  message(STATUS "rbxl CLI: libcurl not found, download-unions disabled")
endif()
