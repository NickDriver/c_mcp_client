#----------------------------------------------------------------
# Generated CMake target import file for configuration "Debug".
#----------------------------------------------------------------

# Commands may need to know the format version.
set(CMAKE_IMPORT_FILE_VERSION 1)

# Import target "mcp_client::mcp_client" for configuration "Debug"
set_property(TARGET mcp_client::mcp_client APPEND PROPERTY IMPORTED_CONFIGURATIONS DEBUG)
set_target_properties(mcp_client::mcp_client PROPERTIES
  IMPORTED_LINK_INTERFACE_LANGUAGES_DEBUG "C"
  IMPORTED_LOCATION_DEBUG "${_IMPORT_PREFIX}/lib/libmcp_client.a"
  )

list(APPEND _cmake_import_check_targets mcp_client::mcp_client )
list(APPEND _cmake_import_check_files_for_mcp_client::mcp_client "${_IMPORT_PREFIX}/lib/libmcp_client.a" )

# Commands beyond this point should not need to know the version.
set(CMAKE_IMPORT_FILE_VERSION)
