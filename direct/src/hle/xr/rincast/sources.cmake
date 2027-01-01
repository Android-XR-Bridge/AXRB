# The RinCast backend (runtime.h). Sets AXRB_RINCAST_SOURCES to its files as
# absolute paths, and AXRB_RINCAST_LIBRARIES to what they need; both for
# direct/CMakeLists.txt and for direct/tests/rincast.
set(AXRB_RINCAST_SOURCES)
foreach(_file IN ITEMS actions client clock compositor frame_plan framing link runtime tracking)
  list(APPEND AXRB_RINCAST_SOURCES "${CMAKE_CURRENT_LIST_DIR}/${_file}.cpp")
endforeach()
if(APPLE)
  list(APPEND AXRB_RINCAST_SOURCES "${CMAKE_CURRENT_LIST_DIR}/surfaces_iosurface.cpp")
  set(AXRB_RINCAST_LIBRARIES "-framework IOSurface" "-framework CoreFoundation")
else()
  list(APPEND AXRB_RINCAST_SOURCES "${CMAKE_CURRENT_LIST_DIR}/surfaces_test.cpp")
  if(WIN32)
    set(AXRB_RINCAST_LIBRARIES ws2_32)
  else()
    set(AXRB_RINCAST_LIBRARIES ${CMAKE_DL_LIBS})
  endif()
endif()
