# ARM64 Android binaries that run inside the guest. They are built with the
# NDK's clang and placed next to the runtime under guest/.

set(GUEST_OUT "${CMAKE_BINARY_DIR}/guest")
set(GUEST_CLANG "${NDK_BIN}/clang${NDK_EXE}")
set(GUEST_CLANGXX "${NDK_BIN}/clang++${NDK_EXE}")
set(GUEST_TARGET --target=aarch64-linux-android29)
file(MAKE_DIRECTORY "${GUEST_OUT}")

set(_guest_outputs)
# axrb_guest(<output> KIND exe|lib SOURCES ... [FLAGS ...])
function(axrb_guest name)
  cmake_parse_arguments(G "" "KIND" "SOURCES;FLAGS;DEPENDS" ${ARGN})
  set(out "${GUEST_OUT}/${name}")
  if(G_KIND STREQUAL "lib")
    get_filename_component(soname "${name}" NAME)
    set(kind_flags -fPIC -shared -Wl,-soname,${soname})
  else()
    set(kind_flags -fPIE -pie)
  endif()
  set(compiler "${GUEST_CLANGXX}")
  list(GET G_SOURCES 0 first_source)
  if(first_source MATCHES "\.c$")
    set(compiler "${GUEST_CLANG}")
  endif()
  add_custom_command(OUTPUT "${out}"
    COMMAND "${compiler}" ${GUEST_TARGET} -O2 -Wall ${kind_flags} ${G_SOURCES} ${G_FLAGS} -o "${out}"
    DEPENDS ${G_SOURCES} ${G_DEPENDS} "${CMAKE_CURRENT_SOURCE_DIR}/axrb_guest.h" VERBATIM)
  set(_guest_outputs ${_guest_outputs} "${out}" PARENT_SCOPE)
endfunction()

axrb_guest(hello KIND exe SOURCES "${CMAKE_CURRENT_SOURCE_DIR}/hello.c" FLAGS -static-libstdc++)
axrb_guest(selftest KIND exe SOURCES "${CMAKE_CURRENT_SOURCE_DIR}/selftest.cpp" FLAGS -static-libstdc++)

axrb_guest(axrb_app KIND exe SOURCES "${CMAKE_CURRENT_SOURCE_DIR}/axrb_app.c")

# NDK libraries provided in place of the system ones (guest /apex/com.axrb.direct/lib64).
file(MAKE_DIRECTORY "${GUEST_OUT}/lib64")
set(P "${CMAKE_CURRENT_SOURCE_DIR}/proxy")
axrb_guest(lib64/libandroid.so KIND lib SOURCES "${P}/libandroid.c" "${P}/native_activity.c")
axrb_guest(lib64/libEGL.so KIND lib SOURCES "${P}/libEGL.c")
axrb_guest(lib64/libGLESv1_CM.so KIND lib SOURCES "${P}/libGLES.c")
axrb_guest(lib64/libGLESv2.so KIND lib SOURCES "${P}/libGLES.c")
axrb_guest(lib64/libGLESv3.so KIND lib SOURCES "${P}/libGLES.c")
axrb_guest(lib64/libOpenSLES.so KIND lib SOURCES "${P}/libOpenSLES.c"
  DEPENDS "${P}/opensles_output.inc" FLAGS -laaudio -lm)
axrb_guest(lib64/libaaudio.so KIND lib SOURCES "${P}/libaaudio.c")
axrb_guest(lib64/libvulkan.so KIND lib SOURCES "${P}/libvulkan.cpp"
  FLAGS -std=c++17 -fno-exceptions -fno-rtti -nostdlib++ -fvisibility=default)

# The HLE runtime's android.app.NativeActivity natives (its libandroid.so is
# on the host; this links that one by soname).
axrb_guest(lib64/libaxrb_nativeactivity.so KIND lib SOURCES "${P}/native_activity.c" FLAGS -DAXRB_HLE -landroid -ldl)

# The HLE runtime's libc companion (guest half of libc.so, see src/hle). It
# runs only there, so its locks use the LSE atomics whatever the guest is told:
# one host instruction each, where an exclusive pair takes several.
axrb_guest(lib64/libaxrb_libc.so KIND lib SOURCES "${CMAKE_CURRENT_SOURCE_DIR}/libc/companion.c"
  "${CMAKE_CURRENT_SOURCE_DIR}/libc/setjmp.S"
  FLAGS -march=armv8-a+lse -ffreestanding -nostdlib -mno-outline-atomics -fno-stack-protector -fvisibility=hidden -lc)

# Rarely used functions of libc, libm and libz (libaxrb_extra.so): the NDK's
# static bionic and zlib objects that stand alone, and extra.c for the rest.
# The objects' other needs resolve to the runtime's libraries. extra.c comes
# first and wins where an object has the function too (setitimer, getitimer).
set(_bionic_libc
    __set_errno _def_time _rand48 arpa_inet base64 bionic_time_conversions c16rtomb c32rtomb
    fnmatch fpclassify ftok fts ftw get_device_api_level getdomainname getloadavg getopt_long getpgrp gets
    getsubopt glob hcreate hcreate_r hdestroy_r hsearch_r htonl htons iconv inet_lnaof inet_makeaddr
    inet_netof inotify_init insque langinfo lcong48 lfs64_support lsearch mbrtoc16 mbrtoc32 mkfifo
    mktemp mntent netdb netinet_ether netinet_in nl_types ns_name ns_netint ns_parse ns_print
    ns_samedomain ns_ttl nsap_addr nsdispatch ntohl ntohs preadv_pwritev psignal pthread_barrier
    bionic_futex pty random reboot recallocarray regcomp regerror regexec regfree remque res_comp
    res_debug s_scalbn scandir seed48 setpgrp signal strsignal strtol swab sys_msg sys_sem sys_shm
    sys_signalfd sys_time syscalls-arm64 sysinfo tdestroy termios tfind tmpfile tsearch umount utmp
    wchar_l wcpcpy wcpncpy wcsftime wcslcat wcsncasecmp wcswidth wmempcpy __cxa_guard)
set(_bionic_libm
    catrig catrigf catrigl ccoshl ccosl cephes_subrl cexpl csinhl csinl ctanhl ctanl e_scalb
    e_scalbf fenv-arm64 invtrig k_exp k_expf s_cargl s_ccosh s_ccoshf s_cexp s_cexpf s_cimag
    s_cimagf s_cimagl s_clog s_clogf s_clogl s_conj s_conjf s_conjl s_cpow s_cpowf s_cpowl s_cproj
    s_cprojf s_cprojl s_creal s_crealf s_creall s_csinh s_csinhf s_csqrt s_csqrtf s_csqrtl s_ctanh
    s_ctanhf significandl w_cabsl)
set(_ndk_zlib
    gzclose gzlib gzread gzwrite infback inffast inftrees zutil)
set(_ndk_static "${AXRB_NDK}/toolchains/llvm/prebuilt/${NDK_HOST}/sysroot/usr/lib/aarch64-linux-android")
set(_objects "${CMAKE_BINARY_DIR}/guest-objects")
set(_extra_objects)
set(_extract)
foreach(archive libc libm libz)
  set(_list ${_bionic_${archive}})
  if(archive STREQUAL "libz")
    set(_list ${_ndk_zlib})
  endif()
  file(MAKE_DIRECTORY "${_objects}/${archive}")
  list(TRANSFORM _list APPEND .o OUTPUT_VARIABLE _members)
  list(TRANSFORM _members PREPEND "${_objects}/${archive}/" OUTPUT_VARIABLE _files)
  list(APPEND _extra_objects ${_files})
  list(APPEND _extract COMMAND "${NDK_BIN}/llvm-ar${NDK_EXE}" x --output "${_objects}/${archive}" "${_ndk_static}/${archive}.a" ${_members})
endforeach()
list(JOIN _extra_objects "\n" _extra_list)
file(GENERATE OUTPUT "${_objects}/extra.rsp" CONTENT "${_extra_list}\n")
set(_extra "${GUEST_OUT}/lib64/libaxrb_extra.so")
set(_extra_c "${CMAKE_CURRENT_SOURCE_DIR}/libc/extra.c")
set(_extra_map "${CMAKE_CURRENT_SOURCE_DIR}/libc/extra.map")
add_custom_command(OUTPUT "${_extra}" ${_extract}
  COMMAND "${GUEST_CLANG}" --target=aarch64-linux-android35 -O2 -Wall -fPIC -shared -Wl,-soname,libaxrb_extra.so
    -Wl,--no-undefined -Wl,--allow-multiple-definition "-Wl,--version-script=${_extra_map}" "${_extra_c}" "@${_objects}/extra.rsp" -lm -lz -llog -o "${_extra}"
  DEPENDS "${_extra_c}" "${_extra_map}" "${CMAKE_CURRENT_LIST_FILE}" VERBATIM)
list(APPEND _guest_outputs "${_extra}")

add_custom_target(axrb_guest ALL DEPENDS ${_guest_outputs})

# Android's own scanf family, which tests/hle/scanf_test.cpp compares the
# runtime's with: bionic's stdio, its parsing of numbers, its UTF-8 and what those need.
set(_stdio
    c32rtomb dmisc dtoa gdtoa gdtoa_support gethex gmisc hd_init hexnan makebuf mblen mbrlen mbrtoc32
    mbstowcs mbtowc misc parsefloat refill rget setvbuf smisc stdio strtod strtodg strtof strtol strtold
    strtorQ strtord sum ulp ungetc vfscanf vsscanf wchar wctob wsetup)
list(TRANSFORM _stdio APPEND .o OUTPUT_VARIABLE _members)
list(TRANSFORM _members PREPEND "${_objects}/stdio/" OUTPUT_VARIABLE _files)
file(MAKE_DIRECTORY "${_objects}/stdio")
set(_bionic_stdio "${_objects}/libbionic_stdio.a")
add_custom_command(OUTPUT "${_bionic_stdio}"
  COMMAND "${NDK_BIN}/llvm-ar${NDK_EXE}" x --output "${_objects}/stdio" "${_ndk_static}/libc.a" ${_members}
  COMMAND "${NDK_BIN}/llvm-ar${NDK_EXE}" rcs "${_bionic_stdio}" ${_files}
  DEPENDS "${CMAKE_CURRENT_LIST_FILE}" VERBATIM)
add_custom_target(axrb_bionic_stdio ALL DEPENDS "${_bionic_stdio}")
