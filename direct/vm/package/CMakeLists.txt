add_library(arun_package STATIC
  src/zip_reader.cc
  $<IF:$<BOOL:${WIN32}>,src/mapped_file.cc,src/mapped_file_posix.cc>
  src/inflate.cc
  src/inflate_zlib.cc
  src/dex_info.cc
)
target_include_directories(arun_package PUBLIC include)
target_link_libraries(arun_package PUBLIC arun_diagnostics PRIVATE axrb_zlib)
# bcrypt for SHA-256 package hashes. DEFLATE is implemented in inflate.cc:
# Windows ships no raw-DEFLATE decompressor and no host zlib (see that file).
# inflate_zlib.cc is for the HLE runtime, on its zlib (cmake/sources.cmake).
if(WIN32)
  target_link_libraries(arun_package PUBLIC bcrypt.lib)
endif()
