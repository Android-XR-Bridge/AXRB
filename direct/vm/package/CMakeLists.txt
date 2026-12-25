add_library(arun_package STATIC
  src/zip_reader.cc
  $<IF:$<BOOL:${WIN32}>,src/mapped_file.cc,src/mapped_file_posix.cc>
  src/inflate.cc
  src/dex_info.cc
)
target_include_directories(arun_package PUBLIC include)
# zlib (cmake/sources.cmake) for DEFLATE and CRC-32.
target_link_libraries(arun_package PUBLIC arun_diagnostics PRIVATE axrb_zlib)
# bcrypt for SHA-256 package hashes.
if(WIN32)
  target_link_libraries(arun_package PUBLIC bcrypt.lib)
endif()
