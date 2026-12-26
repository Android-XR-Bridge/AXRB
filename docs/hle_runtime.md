# Direct mode, HLE runtime (replacement design)

Status: in progress (started 2026-10-29). Replaces the ART-based direct mode
described in `direct_mode.md` once the test games run on it.

The runtime is a general one: ordinary Android apps run in a window, and what
belongs to headsets is a module (`hle/xr`) used for the apps that need it.
`windows_container.md` describes that division, the `axrb-container` command,
display, input and OpenGL ES. This page covers how code is run, and the games.

It describes the runtime on Windows, where all measurements here were made. The
same runtime builds for macOS, where games go to a headset through RinCast
instead of a PC's OpenXR runtime: `macos_build.md` has the build, the differences
and what is missing there.

## Why

Today's direct mode translates *all* of Android: linker64, bionic, the whole
framework and ART itself, which runs interpreted (`-Xint`, no boot image).
Only a small part of a frame is the game's own code; the rest is translated
system code. OpenXR goes through AXRB's arm64 runtime, the GPU-share layer, D3D11
shared textures and a socket to `axrb-host.exe`. Games also need OVRPort, because
Meta's libraries (Platform SDK loader, VrApi, the Oculus XR plugin's device check,
Meta XR Audio telemetry) fail off Quest hardware.

The HLE runtime translates only the game's own ARM libraries (`lib/arm64-v8a`,
including Meta's `libOVRPlugin.so`). Everything below them is host code in
`axrb-direct.exe`:

| Guest import | Provided by |
|---|---|
| `libc.so`, `libm.so`, `libdl.so`, `liblog.so`, `libz.so` | host functions (`direct/src/hle/libc_*.cpp`); file, socket, time and memory calls reuse the existing Linux system-call layer (`files.cpp`, `net.cpp`, `memory.cpp`, `threads.cpp`) |
| the dynamic linker | `hle/loader.cpp`: loads ELF64 AArch64 shared objects from the APK, resolves imports against host libraries and loaded guest libraries |
| Java (`classes*.dex`) | the desktop JVM (HotSpot, `jvm.dll`) in the same process. DEX is converted to JVM class files at install time; the Android framework is AXRB's own Java code (`direct/framework`, grown from Androitainer's framework) |
| `JNIEnv`/`JavaVM` for guest code | guest-visible function tables whose entries are host thunks into HotSpot's JNI (`hle/jvm.cpp`, `hle/jni_guest.cpp`) |
| `libvulkan.so` | host thunks straight to the Windows Vulkan loader (identity-mapped memory: structures pass unchanged) |
| `libopenxr_loader.so` (APK copy included; XR module) | host thunks to the PC's OpenXR runtime (`hle/xr/libopenxr.cpp`, `openxr_loader.dll`); no arm64 runtime, no socket, no GPU-share copy |
| an OpenXR loader under another name, or linked into the game (XR module) | the game's loader runs translated and finds `libaxrb_openxr_runtime.so`, the same host functions as an OpenXR runtime (see "Meta's libraries without OVRPort") |
| `libvrapi.so` (XR module) | VrApi, the interface of Quest games before OpenXR, on the PC's OpenXR runtime (`hle/xr/libvrapi.cpp`, `vrapi_*`) |
| libc, libm and libz functions none of the above has | `libaxrb_extra.so`, guest code the loader searches last: the NDK's static bionic and zlib objects and `direct/guest/libc/extra.c` |
| `libovrplatformloader.so` (XR module) | the Platform SDK implemented on the host (`hle/xr/libovrplatform.cpp`). The entitlement request always succeeds; nothing checks it against a Meta account |
| `libandroid.so`, `libaaudio.so`, `libOpenSLES.so`, `libmediandk.so`, `libEGL.so`, `libGLES*.so` | host implementations (existing WASAPI audio, Media Foundation codecs; OpenGL ES through the host's ANGLE, `hle/libgles.cpp`) |

This removes the need for OVRPort for games on OpenXR and on VrApi: nothing of Meta's that
checks for Quest hardware runs except OVRPlugin, which only sees the host
OpenXR runtime and the device identity AXRB reports.

## Host calls

Every exported host function gets a guest stub (`movz/movk x16, id; svc #1;
ret`, existing in `cpu.cpp`). Calls that never call back into guest code and
never end the thread run *inside* the translated code (Dynarmic's `CallSVC`
callback), without leaving `Jit::Run`. The others halt the JIT and run from
the run loop, where `call_guest` can re-enter.

The `svc #1` of a stub is translated as a direct host call where the function
runs inside translated code (`UserCallbacks::DirectSupervisorCall`,
`cpu.cpp`): the translated block calls `direct_host_call` with the function's
table entry, instead of the general supervisor callback that reads the number
from `x16` and looks everything up. `HostCall` reads and writes the guest's
registers where the translator keeps them (`HostCall::Registers`), and a
function made with `bind<>` is called through a plain function pointer, not
through `std::function`. The smallest host function in the microbenchmarks
(`ffs`) went from 4.0 to 3.2 ns a call, `sinf` from 30 to 7.6 and
`syscall(SYS_getppid)`, which also passes the gate below, from 33 to 24.
`AXRB_DIRECT_HOST_CALLS=0` sends every call through the supervisor callback
again; so do `AXRB_DIRECT_TRACE=hle` and `AXRB_DIRECT_CALL_STATS=1`, which count
and log there.

A function that runs inside translated code can still send single calls to the
run loop, in two ways (`cpu.h`):

- It throws `RetryInRunLoop` before it has changed anything. The call is
  undone and the stub runs again from the run loop: an exception and a second
  supervisor call.
- It has a gate (`set_host_call_gate`): a function asked before each call,
  with the call's registers and nothing else done. If it says no, the call goes
  to the run loop as it is; the host function has not started. A gate must be
  cheap, must not throw and decides on the registers alone.

`statfs`, `statvfs` and the two for a descriptor answer with the free space of the
drive that holds the app's data, but only for what is there: a missing path is
`ENOENT`, a closed descriptor `EBADF`, as on Android. Paths on parts of a device
that every app sees there and the runtime does not have (`/vendor`, `/system/bin`,
`/mnt`, ...; the list is in `statfs_error`, `hle/libc_sys.cpp`) still get an answer.
Java's `Os.statvfs` and `Os.fstatvfs` go by the same rule.

`syscall` has a gate (`syscall_gate`, `hle/libc_sys.cpp`). From `x0` (the
number) and `x2` (for `futex`, the operation) it keeps in translated code the
calls that never block and never deliver signals: `futex` with `FUTEX_WAKE` or
`FUTEX_WAKE_BITSET`, `process_vm_readv`/`writev`, `getpid`, `getppid`,
`gettid`, the four user and group ids, `clock_gettime`, `clock_getres`,
`gettimeofday`, `prctl`, `set_tid_address`, `set_robust_list` and
`sched_yield`. Every other call, every other futex operation included (waits,
requeues, wake-op, PI), runs from the run loop. `syscall_` keeps its own check
with `RetryInRunLoop`; with the gate set it is never taken.

What the gate changed in the counts:

- Calls per frame (the frame-rate log line, `AXRB_DIRECT_CALL_STATS=1`, and
  with them `compare.py`'s check of the work per frame) count the calls of
  functions that run inside translated code, each time the supervisor call
  arrives there. A call that is retried arrives
  twice and counts twice; a call its gate refuses counts once. A thread that
  makes blocking `syscall()` calls every frame therefore shows fewer calls per
  frame with the gate than a build without it shows for the same work, and a
  comparison of such builds can fail the calls check for that reason alone.
- `AXRB_DIRECT_TRACE=hle` logs a gated call once, from whichever side runs it.

The test is `syscall-gate` and `syscall-gate-digitalis` in the build
(`direct/tests/hle/syscall_gate_test.cpp`, an arm64 library run under each
translator): the calls of both kinds, futex wakes from translated code against
waits in the run loop, and signals around both. Its last line gives the number
of `syscall()` calls it made, which with
`AXRB_DIRECT_TRACE=hle AXRB_DIRECT_TRACE_ONLY=libc.so:syscall` is the number of
trace lines from that library (a call started twice would have two).

Of the builds measured in this document only `audit-dispatch` has the gate;
`audit-loader` and everything older replay such calls. What the replays came
to, from the calls per frame of the comparison of those two builds ("Measured:
`audit-loader` against `audit-dispatch`" below; medians, the same in all three
rounds to within 5 calls):

| Game | Thread | `audit-loader` | `audit-dispatch` | Difference |
|---|---|---|---|---|
| North Star | main | 973 | 913 | -60 (-6.2 %) |
| North Star | render (few windows) | 987.5 | 983 | -4.5 (-0.5 %) |
| Batman | main | 946 | 906 | -40 (-4.2 %) |
| Batman | render | 799 | 787 | -12 (-1.5 %) |
| Pinball | main | 8293 | 8288.5 | -4.5 (-0.05 %) |
| Pinball | render | 9139 | 9150.5 | +11.5 (+0.1 %) |

A replayed call counted twice, so the difference is the number of `syscall()`
calls per frame that were started in translated code, undone and run again:
about 60 on North Star's main thread, 40 and 12 on Batman's two threads, none
that shows in Pinball. This is by difference only. The runs did not set
`AXRB_DIRECT_CALL_STATS`, so there is no count per function, and nothing else
in the two builds is known to change the number of calls. The differences are
inside `compare.py`'s tolerance of 10 %, so the comparisons stand.

### Questions about files

`stat`, `access`, `open`, `java.io.File` and the like first turn the guest's
path into the host's (`vfs.cpp`) and then ask Windows about it. The HLE runtime
asks once: the mapping needs an answer only for directories that may exist just
because something is mounted below them (`/storage`), and the question goes to
`GetFileInformationByName`, which does not open the file (Windows 11 24H2 and
later; `GetFileAttributesEx` elsewhere, for links and on file systems without
it). `File.exists`, `isDirectory`, `length` and `lastModified` are one native
call each (`AxrbPaths.query`); links, paths over 260 characters and the length
of a directory, for which the two calls give different numbers, still go to the
JDK. Nothing is remembered between two questions. An app's `stat` takes 7.5
instead of 46 microseconds. `AXRB_DIRECT_QUICK_PATHS=0` asks as before, which is
what the ART-based mode does (`Vfs::set_quick`).

### The libc companion

Small functions that games call all the time run as guest code
(`direct/guest/libc/companion.c`): a translated call of a few instructions is
cheaper than any host call. It hands over to the host where that is faster:

| Function | In guest code up to |
|---|---|
| `memcpy`, `memmove`, `memset` | 128 bytes, without loops: overlapping 16-byte pieces from both ends, all loaded before any is stored |
| `memcmp`, `bcmp` | 32 bytes |
| `memchr` | 16 bytes |
| `strlen` | 128 bytes, a word at a time |
| `strcmp`, `strncmp`, `strchr`, `strcpy` | any length, a word at a time |

The word-at-a-time functions read past a string's end but never into the next
page. These limits used to be 256 bytes, so a build from before counts fewer
host calls per frame for the same work (North Star's main thread 926 against
1512 with the new companion), which `compare.py` reports as different work.
Compare two runtimes with the same companion beside both.

## Connecting to the same PC

Windows takes two seconds to refuse a TCP client where nobody listens, except
that AXRB asks for a quick answer on 127.0.0.1. `SocketWatch::connect`
(`platform/sockets_windows.cpp`) asks for it on every loopback address. Windows
gives the same answer when the listener's queue is full, where Linux lets the
client wait. The watch then finds the port in the system's list of listeners and
connects again, after 10 to 320 ms at first and once a second later, for as long
as Linux does (127 s). The guest sees one connect in progress, which a signal
interrupts, `SO_SNDTIMEO` limits, and `shutdown()` and `close()` end. A port
without a listener refuses at the next attempt.

`getaddrinfo("localhost")` returns 127.0.0.1 first, whatever the hints say, also
without a network. Android's hosts file has only that address for the name;
Windows puts `::1` first, where an app's server on 127.0.0.1 is not found.

The ART-based mode keeps the plain connect and the plain list, and
`AXRB_DIRECT_LINUX_LOOPBACK=0` gives both in the HLE runtime.
`tests/hle/local_connect_test.cpp` compares generated cases with what Linux does;
it runs there, too.

## Mappings

`mprotect` on a part of a mapping splits it. Afterwards neighbours that differ in
nothing are joined again, as Linux does, so that an app that changes a large area
page by page does not leave thousands of mappings behind (they are also what
`/proc/self/maps` shows). On Windows a change of up to 1 MiB goes straight to
`VirtualProtect`; only if a page of it was never touched are the pages asked for
one run at a time, because `VirtualQuery` looks at all committed pages behind the
address, however few are wanted. `AXRB_DIRECT_JOIN_MAPPINGS=0` turns this off.
Test: `address-space`, random calls against a model page by page.

### `scanf`

The scanf family is on the host (`hle/libc_format.cpp`) and reads what Android's
reads: `tests/hle/scanf_test.cpp` runs bionic's own, taken from the NDK, beside
it on made-up texts and files and compares results, values and the position in
the stream. Two differences remain: a `long double` gets the precision of a
`double`, and a number in a text in memory may be longer than bionic's 512
characters. Streams used to be read a line at a time, so numbers on the next
line were not found. `AXRB_DIRECT_SCANF=0` brings that back, together with
copying the rest of the text for each number.

`%lc`, `%ls` and `%l[` read UTF-8 and store `wchar_t`; `%mc`, `%ms` and `%m[` give
the app new memory with the text, to be freed by the app. Where a set matches
nothing, bionic's `%m[` stores the address of memory without a text in it, here
the app's pointer stays as it was. `%b`, `%w32d` and Android's names of old (`%D`
is `%ld`, `%O` is `%lo`, any other letter `%d`) work as there; only what ends the
app there, `%md` and `%w24d`, does not here.

The same test compares `mbrtowc`, `mbrlen`, `mbsnrtowcs`, `mbsrtowcs` and `mbstowcs`
(`hle/libc_wchar.cpp`). As on Android they refuse UTF-8 that is longer than it needs
to be, surrogates and what is above U+10FFFF, so also the emojis and zero characters
in the text of JNI's `GetStringUTFChars`. `swprintf` returns -1 for those that its
format or `%ls` holds.

It compares `strtol`, `wcstol` and their relatives as well, which are one parser
(`hle/libc_string.cpp`): since Android 16 the bases 0 and 2 take the prefix `0b`.

## Loader: `dlopen(NULL)`

`dlopen(NULL)` returns the handle of the main program (`hle/dl_api.h`): not
null, not `RTLD_DEFAULT` or `RTLD_NEXT`, and no library's. `dlsym` on it
searches the global group, as bionic does for the executable's handle. It used
to return 0 with no `dlerror` message. Rust's libloading (`Library::this()`)
takes that for a failure it cannot name and panics with `this should never
fail: DlOpenUnknown`. Meta's Haptics SDK (`libhaptics_sdk.so`, in Batman:
Arkham Shadow) does this on its `HapticsBackground` thread, so the thread died
at start and no haptic clip of the game played. With the handle the thread
logs `Background thread ready to receive messages`.

Not verified: that a clip reaches a controller. The runs here are headless, and
the null OpenXR runtime only notes `xrApplyHapticFeedback` in its log. The HLE
runtime now offers `XR_FB_haptic_pcm` and `XR_FB_haptic_amplitude_envelope`
itself (below). The SDK's telemetry still fails to
start (`com/oculus/os/UnifiedTelemetryLogger`), which it logs and survives.
Test: `dl-api` (`direct/tests/hle/dl_api_test.cpp`, over a fake loader).

## Loader: which library's function is found

The search order is that of bionic's linker (`hle/library_scope.h`):

| Asked for | Searched, in this order |
|---|---|
| `dlsym` on a library's handle | The library, then what it needs (`DT_NEEDED`), breadth first |
| An import | The library itself if it is `DT_SYMBOLIC`; Android's signal functions; the library whose `dlopen` loaded it and what that needs, breadth first |
| `dlsym(RTLD_DEFAULT)` | The libraries opened with `RTLD_GLOBAL` in load order, libc and libm first; then as for an import of the caller |
| `dlsym(RTLD_NEXT)` | The same, but only what follows the caller |

So a library sees the functions of the one that brought it along, and an app's
own `strlcpy` hides libc's in the app's libraries, where libc stands behind the
libraries that need it. The signal functions of Android's `libsigchain.so`
(`sigaction`, `sigaction64`, `signal`, `sigprocmask`, `sigprocmask64`) are the
exception: that library is linked with `-z global`, so imports find them before
the app's own. An app's library linked with `-z global` gets no such place here:
the known ones are hooks for a linker namespace of their own, and the runtime has
one for all.

Where Android finds nothing the runtime goes on: imports also see libraries
opened with `RTLD_GLOBAL`, `RTLD_DEFAULT` and `RTLD_NEXT` all loaded ones.

Before, the global group (the runtime's libc, libm, libdl, liblog and
libnativehelper) always came first, `dlsym` on a handle included, a library saw
only what it needs itself, and `RTLD_NEXT` from an app's library did not find
libc. `AXRB_DIRECT_LIBRARY_ORDER=0` brings that order back.

Each library is visited once, also where libraries need each other in a circle.
The loader used to follow every path from library to library: with 23 libraries
that need 8 others each, one `dlsym` took 0.1 s, with 50 it did not end, and
neither did loading two that need each other. `AXRB_DIRECT_QUICK_LIBRARIES=0`
brings that walk back, for the old order. Tests: `dl-api` compares the walks on
generated graphs, and `library-graph` (`direct/tests/hle/library_graph_test.cpp`)
loads generated libraries; Android's own linker passes the same test.

Arguments follow AAPCS64: `hle/abi.h` turns a C++ signature into reads of
x0-x7, v0-v7 and stack slots, including variadic calls (`printf`) and `va_list`.
`long double` is IEEE binary128 on AArch64 and is converted at the boundary.

## Local sockets and shutdown(2)

Local sockets are the runtime's own (`PipeFile`). They carry descriptors
(`SCM_RIGHTS`), too: `PipeBuffer` keeps the open files with their message until it
is received or the receiving socket is closed. Linux also finds a receiving socket
that was sent to itself and closed; here it stays open. Test:
`descriptor-passing`.

Winsock's `shutdown` wakes nobody, so the socket files remember which direction
was shut (`SocketFile::shutdown`, `net.cpp`; `PipeFile` for local sockets) and
wake the threads that wait on them. `poll`, `recv`, `send` and `accept` then give
what Linux gives. The host's receiving side is shut only when nothing is left to
read, because Winsock would throw the unread data away and reset the connection.
One difference remains: after the shutdown of a listener Linux refuses new
clients, here they enter its queue until it is closed. The ART-based mode keeps
the host's behaviour; `AXRB_DIRECT_LINUX_SHUTDOWN=0` gives the same in the HLE
runtime. Test: `socket-shutdown` (`direct/tests/hle/socket_shutdown_test.cpp`,
which passes on Linux, too).

## Threads and TLS

A guest thread is a host thread with its own Dynarmic Jit (unchanged).
`pthread_*` is host code; mutexes, condition variables and `pthread_once` are
futex words in the guest's own objects, so statically initialised objects work.

A library's constructor may start a thread and wait for it. The loader's lock is
held while constructors run, so the list of threads and TLS blocks, which every
new and ending thread needs, has a lock of its own (`Loader::tls_lock` in
`hle/loader.cpp`), as in bionic (`tls_modules.rwlock` beside `g_dl_mutex`). With
one lock for both, such a library hung in `dlopen`. If the thread itself calls
`dlopen`, `dlsym` or `dladdr` or throws a C++ exception while the constructor
waits, it hangs on Android too. Test: `loader-threads`
(`direct/tests/hle/loader_threads_test.cpp`; Android's own linker passes it too).

TPIDR_EL0 points at a bionic-compatible TLS slot array (slot 1 = thread, slot 5 =
stack guard) followed by static ELF TLS of the loaded libraries. JVM threads
that call native code become guest threads on first use, and stop being ones
when they end (HotSpot's ThreadEnd event): the destructors of their pthread keys
and `thread_local` objects run, then the Jit, the guest stack and the TLS are
freed. If there are destructors, that happens on a host thread of the runtime,
which the JVM does not know, as on Android. `Thread.join` returns when they are
done, or 50 ms later when they are not: they may wait for whoever joins.
`AXRB_DIRECT_RELEASE_THREADS=0` keeps all of it instead, for every thread that
ends.

`epoll` is Linux's here: an entry with `EPOLLET` is reported once for each edge
(`LinuxEpollFile`, `files.cpp`), so that event loops such as Boost.Asio's sleep.
A file that another thread closes is closed at once, also while a thread waits for
it in `epoll_wait`; `poll` and `select` keep it open until they return, as on Linux.
Edges of sockets come from the host's signals. Should one be missing, the wait
finds the event by looking, 100 ms after the last one and then less often; if
that goes on, the log says "a socket's signals are missing". An epoll with more
than 64 entries has a list of those that may be ready, and a wait asks only them;
the same look asks all, and "epoll events are missing" is the line then. A smaller
one without any `EPOLLET` or epoll among its entries polls them all instead, and
so does the ART-based mode, which ignores `EPOLLET`; `AXRB_DIRECT_LINUX_EPOLL=0`
does the same in the HLE runtime.
`tests/hle/epoll_random_test.cpp` compares it with a model of Linux's, which
the same program checks on Linux.

## Shared memory

Mappings with `MAP_SHARED` of the same file, memfd or `ASharedMemory` show each
other's writes, and so do `read` and `write` on a descriptor: JIT compilers map
their code once writable and once executable, ring buffers map the same pages
twice in a row, LMDB reads through a mapping and writes with `pwrite`.

The first touch of a shared mapping maps a view of the file itself
(`AddressSpace::view_locked`). On Windows the guest's arena is reserved through a
placeholder for this (Windows 10 1803 or later). Shortening a file takes its
views away for a moment, because Windows refuses it otherwise. This goes for the
guest's calls; Java code that shortens a file which native code has mapped gets an
`IOException`.

On Windows other threads can use a page the moment it is there, so it must
appear with its content. A private mapping that is only read is a view of the
file too. One that is written gets memory that was filled elsewhere and then
takes the place of the absent pages (`pages::publish`); so does what `mremap`
moves to addresses in use. Mappings of up to 64 MiB that `mmap` reads itself, at
addresses nobody knows yet, are filled in place.

`IC IVAU` on a writable view also discards the translations of the executable
view of the same bytes: `CTR_EL0` tells the guest that the instruction cache is
physically tagged and indexed, and there one address is enough.

What is not there: `mremap` with an old size of 0 on memory without a file gives
new memory; descriptors do not go through sockets (`SCM_RIGHTS`); a
process-shared mutex, condition or semaphore of `pthread.h` that is used through
two mappings of the same bytes wakes only waiters at the same address (the
`futex` system call goes by the place in the file, `AddressSpace::futex_key`);
and where the host's pages are larger than 4 KiB (Apple Silicon) shared mappings
remain copies.
`AXRB_DIRECT_SHARED_FILES=0` makes them copies everywhere, and a page can then be
seen before its content.

Tests: `shared-files` (the memory layer against a model), `first-touch` (threads
that touch the same new pages) and `shared-memory` (arm64 code; the same source is
a Linux program).

## OpenXR extensions the runtime answers itself

Some extensions Quest games expect are offered to the game even when the PC's
OpenXR runtime lacks them (the table is `xrframe::kEmulatedExtensions` in
`hle/xr/xr_frame.h`). An extension the PC runtime has is passed through.

| Extension | Without the PC runtime's help |
|---|---|
| `XR_FB_foveation`, `XR_FB_foveation_configuration`, `XR_FB_swapchain_update_state`, `XR_FB_space_warp`, `XR_META_recommended_layer_resolution` | as before |
| `XR_FB_haptic_amplitude_envelope`, `XR_FB_haptic_pcm` | played as a row of `XrHapticVibration`s of 20 ms, each with the strength of its part of the effect (`hle/xr/haptic_player.h`). The waveform inside a step is lost |
| `XR_FB_hand_tracking_aim` | aim pose and pinches computed from the joints; needs the PC's `XR_EXT_hand_tracking` |
| `XR_FB_color_space` | Rec. 709 and unmanaged; choosing one changes no colours |
| `XR_FB_display_refresh_rate` | one rate, the one frames are paced at |
| `XR_EXT_performance_settings` | hints are checked and ignored |
| `XR_FB_hand_tracking_mesh`, `XR_FB_hand_tracking_capsules`, `XR_EXT_hand_tracking_data_source` | AXRB's own hand shape around the tracked joints (`hle/xr/hand_shape.h`); needs the PC's `XR_EXT_hand_tracking`. A hand model rigged to Meta's mesh does not fit it exactly |
| `XR_EXT_hand_tracking` | listed, but the system reports no support and creating a tracker fails with `XR_ERROR_FEATURE_UNSUPPORTED` |
| `XR_KHR_android_surface_swapchain`, `XR_FB_android_surface_swapchain_create`, `XR_FB_swapchain_update_state_android_surface` | a swapchain whose pictures come from an Android `Surface`: video, the `Canvas`, OpenGL ES or Vulkan |
| `XR_KHR_composition_layer_cylinder`, `_equirect`, `_equirect2`, `_cube`, `_color_scale_bias`, `XR_FB_composition_layer_alpha_blend`, `_image_layout`, `_settings`, `_secure_content` | see "Layers" |
| `XR_KHR_opengl_es_enable` | see "OpenGL ES" |
| `XR_FB_passthrough` and its companions, `XR_FB_spatial_entity*`, `XR_FB_scene`, `XR_FB_scene_capture`, `XR_META_spatial_entity_discovery` | see "Mixed reality" |

The property structures of Meta's extensions that a game chains to
`xrGetSystemProperties` and that the PC runtime does not know are answered with
"not supported" (`kSystemReports` in `hle/xr/meta_extensions.h`). They used to
keep whatever the game's memory held.

With `AXRB_XR_BACKEND=rincast` (the default on macOS) there is no PC runtime: the
OpenXR runtime for RinCast in `hle/xr/rincast` takes its place under the same
table. It needs RinCast's streamer for macOS; on Windows it is there for tests
(`direct/tests/rincast`).

Groups can be withheld to see what a game does without them:

- `AXRB_XR_ABSENT_FEATURES=0`: `XR_EXT_hand_tracking` is not listed when the PC
  runtime lacks it.
- `AXRB_XR_LAYERS=0`: no layer kinds or `Surface` swapchains of AXRB's own.
- `AXRB_XR_MIXED_REALITY=0`: no passthrough, anchors or scene of AXRB's own.
- `AXRB_XR_SPACEWARP=0`: `XR_FB_space_warp` is not offered.
- `AXRB_XR_RECOMMENDED_RESOLUTION=0`: `XR_META_recommended_layer_resolution`
  is not offered. By default it is: OVRPlugin asks every frame what resolution
  the runtime recommends for the eye layer and logs an error each time the
  extension is missing. A PC runtime that has the extension answers itself;
  otherwise the answer is "no recommendation", which leaves the game's
  resolution as it is.

## Sockets as on Linux

Where Windows' sockets, or the local ones the runtime makes itself, did something
else than Linux, the correction depends on `linux_sockets` (`src/linux_sockets.h`).
The HLE runtime sets it, the ART-based mode keeps what it has always done, and
`AXRB_DIRECT_LINUX_SOCKETS=0` gives the same in the HLE runtime, to compare. The
tests also run on Linux itself, where they have to pass, too.

Writing to a socket or pipe that the other side has closed gives `EPIPE`. The
`SIGPIPE` that comes with it does not end an app: the main thread and Java's start
with it blocked, as ART does it, and other threads take that over.

## Meta's libraries without OVRPort

What OVRPort is used for, and what does it here:

| Need | In the HLE runtime |
|---|---|
| the Khronos or Meta OpenXR loader in the APK | replaced by file name (`libopenxr_loader.so`, `libopenxr_forwardloader.so`), also when loaded by path |
| a loader with another name or linked into the game | works as on Android: it asks the runtime broker content provider, loads the library named there and calls `xrNegotiateLoaderRuntimeInterface`. The provider is `com.axrb.xr.OpenXrRuntimeBroker`; the library is `libaxrb_openxr_runtime.so` |
| Platform SDK loader | replaced (`libovrplatformloader.so`) |
| Quest device checks | the Quest 3 profile |
| Meta's OpenXR extensions | the table above |
| VrApi | `libvrapi.so` on OpenXR, see "VrApi" |
| games on OpenGL ES | `XR_KHR_opengl_es_enable` through ANGLE, see "OpenGL ES" |
| video and other layers | see "Layers" |
| passthrough, anchors, the scan of the room | see "Mixed reality" |
| permission questions, the headset's keyboard, system dialogs | permissions of the manifest are granted; text fields and dialogs open a window on the desktop |

Written from public documents only: the Khronos OpenXR specification, reference
pages and headers (`third_party/openxr-headers`), and Meta's developer
documentation. No Meta binary and no OVRPort code was looked into.

VrApi comes from Meta's reference pages for SDK 1.16, 1.23 and v14, which the
Internet Archive keeps.

### Layers

A layer kind the PC's runtime has is passed through. The others are drawn by
AXRB into a projection layer or a quad of its own at the place where the game
put them in the order of layers (`hle/xr/layers.cpp`): cylinder, equirect (both
versions), cube, colour scale and bias, custom blend factors, flipped images.
They are drawn at the eyes' recommended resolution, which is the limit of
their sharpness.

Video: `MediaPlayer`, `MediaCodec` (Java and NDK) and `AMediaExtractor` decode
through Media Foundation into the `Surface` of such a swapchain, a
`SurfaceTexture` or an `ImageReader`, each picture at its time
(`hle/media/*`). Hardware buffers go to Vulkan and OpenGL ES.

Not there: DRM-protected video (`MediaDrm` reports that no scheme is
supported), encoders, HLS and DASH in `MediaPlayer` (players that parse them
themselves, as ExoPlayer does, only need `MediaCodec`), metadata tags, and the
rotation a file asks for. A changed playback speed changes the pitch. Formats
depend on the codecs Windows has installed (HEVC and AV1 come from the Store).
Windows is asked for all its decoders at once (`hle/media/decoder_list.h`);
`AXRB_DIRECT_CODEC_LIST=0` asks for each type, which takes 0.3 s.

### Textures with Vulkan

PC GPUs read neither ASTC nor ETC2 and EAC. Such textures become BC ones
(`vk_texture.cpp`, `runtime/vulkan/texture`). For ETC2 and EAC a compute shader
does it, in front of the app's command buffer (`gpu_etc2.h`). It is compiled in
the background at the first such texture, and then has to make the CPU's blocks
out of a small picture in every format. Until it has, and where it cannot be
used, the CPU does it and the app waits at the submit.

- The log says "ETC2/EAC mode: GPU (CPU fallback)", or "ETC2/EAC mode: CPU" and
  why.
- `AXRB_DIRECT_GPU_ETC2=0` leaves ETC2 and EAC to the CPU.
- As on a headset, the GPU reads the app's upload buffer some time after the
  submit. An app that overwrites it without waiting gets a mixed texture.

### OpenGL ES

ANGLE runs on the Vulkan device the PC's OpenXR runtime asks for, and the
swapchain's images are imported into it (`hle/angle_vulkan.cpp`,
`hle/xr/gles_session.cpp`). AXRB does not ship ANGLE (`windows_container.md`,
"OpenGL ES"): **without its two DLLs, games on OpenGL ES do not start.** Depth
layers are not passed on, and multiview rendering is not multisampled.

PC GPUs do not read ETC2 and EAC. In every app on OpenGL ES, headset or not,
such textures (ETC1 too) go to a compute shader: ANGLE is told that the GPU
reads them, and its images and uploads go through `vk_texture.cpp`. The app is
not kept waiting while they are decoded. How they are stored is a setting of the
container (`--textures`, also an option of `axrb-direct`):

- `exact` (the default): uncompressed, without loss, in as much memory as ANGLE
  takes.
- `small`: as BC, as with Vulkan. A texture takes a quarter to an eighth of the
  memory, and its colours differ a little. For apps that fill the graphics
  memory.
- `off`: ANGLE decodes them, on the app's thread.

On macOS, where ANGLE draws with Metal, the setting has no effect.

For tests, `AXRB_DIRECT_GLES_ETC2` with one of these values (or `0` for `off`)
goes before the setting, and `AXRB_DIRECT_GPU_ETC2=0` is `off` too.

The log says "ETC2 and EAC textures are decoded by the GPU" or "stored as BC".
"Decoded by ANGLE in this run" means that the driver has not built the shader
yet, as after an update, or that the GPU got a test picture wrong. The shader is
built five seconds after the start, for the next one. NVIDIA's driver keeps
shaders for each of several apps that run at once, so a second one may be
without it the first time.

A GPU that reads the formats itself does so. ASTC textures are always decoded by
ANGLE.

### VrApi

Vulkan and OpenGL ES, swapchains, all layer types, controllers, hands,
haptics, boundary and performance calls. Differences from a headset:

- A projected layer counts as the eyes' picture if it covers more than a
  tangent of 1.1; smaller ones become a quad for each eye. The offset of cube
  layers is ignored.
- Apps for versions before 1.19 see the profile of an Oculus Go. No such game
  was available to test it.
- `vrapi_ShowSystemUI` with the question whether to quit ends the app without
  asking.
- The hand skeleton and mesh are AXRB's own.
- Functions of later SDKs without a public reference return 0. The log names
  them.

### ASTC textures with Vulkan

PC GPUs do not read ASTC. A compute shader turns such textures into BC3
(`runtime/vulkan/texture/gpu_astc.h`). A driver that does not have this shader
in its cache compiles it for about a second, so the HLE runtime has that done
on a thread instead of in the app's `vkCreateDevice`. Until it is ready, or if
it cannot be made, the CPU does the same work. The log says `ASTC shader ready
after ... ms in the background`. `AXRB_DIRECT_BACKGROUND_ASTC_SHADER=0` has it
compiled in `vkCreateDevice`, as in the ART-based mode, in the emulator and on
macOS.

### Mixed reality

A PC headset seldom shows its surroundings to programs. Passthrough layers
then show the runtime's own see-through mode if it has one
(`XR_ENVIRONMENT_BLEND_MODE_ALPHA_BLEND`), otherwise a plain colour
(`AXRB_XR_PASSTHROUGH_COLOR=rrggbb`). It is offered to games whose manifest
asks for it; `AXRB_XR_PASSTHROUGH=1` offers it to all.

Anchors are kept per app in `axrb-anchors.txt` in the app's data directory.
The scanned room is an empty one: floor, ceiling, four walls and their mesh,
as large as the play area and at least 3 x 3 m (`AXRB_XR_ROOM=WxDxH` in metres).
Meta's public pages do not say how the axes of a plane point; AXRB has +Z
into the room and +Y up on walls. **This is an assumption** and could turn
things a game hangs on a wall.

Not there: environment depth and raycasts, furniture, the boundary's
visibility, sharing anchors with other people, and body, face and eye tracking
beyond what the PC's runtime has.

### Graphics pipelines compiled in the background

At a game's first start, and again after every update of the graphics driver,
the driver has none of its shaders. Unreal then creates its pipelines on the
render thread, one after the other: the game crawls for a minute or more where
all it needs is a few of them. `vk_pipelines.h` keeps that off the game's
threads:

- `vkCreateGraphicsPipelines` first asks the driver with
  `VK_PIPELINE_CREATE_FAIL_ON_PIPELINE_COMPILE_REQUIRED_BIT`. What the driver
  has goes to the game as it is, so a later start is as before.
- For what it does not have, the game gets a stand-in handle at once. The
  description is copied and compiled on a thread of the runtime.
- `vkCmdBindPipeline` with a stand-in takes the finished pipeline; it waits
  for one that is being compiled, and compiles one that no thread has begun
  with. Nothing is drawn differently or left out.

It needs `pipelineCreationCacheControl`, which is turned on at
`vkCreateDevice` without the game seeing it; a device without it compiles as
before. A pipeline with a flag, a structure or a dynamic state that is not
known to the copy is compiled in the game's own call, and the log names the
first few reasons. Shader modules, layouts, render passes, samplers and caches
the game destroys meanwhile live until the pipelines that need them are done.
The first compile error on a thread of the runtime ends it for that device:
the log says so, and later pipelines are made in the game's own call.

Half of the processors compile, six at most. `AXRB_DIRECT_BACKGROUND_PIPELINES=<n>`
sets another number, `0` turns it off. The log line `... pipelines compiled in
the background` has the counts and how long the game waited. Compute pipelines
are made as before. The ART-based mode does not have it.

### Text and dialogs

A headset app has no window on the desktop. A text field that asks for the
keyboard opens "Type here" (`display_show_keyboard`), which takes the PC's
keys. Any other dialog is asked in a Windows dialog with its texts and a button
for each view that can be clicked (`DesktopQuestion.java`, `question.cpp`).
The answer clicks the view. Both appear on the desktop, not in the headset:
use the headset's desktop view.

### Java

`direct/framework/java` has the classes games and their plugins use most:
databases (over Windows' SQLite), JSON, `android.system.Os`, services and
broadcasts within the app, `ParcelFileDescriptor`, signing certificates as in
the APK, media, and code loaded at run time as DEX (converted when it is first
loaded and cached). Android's remaining public API is generated
(`direct/framework/tools/ApiStubs.java`): such members exist and do nothing,
except that a matching pair of `setX` and `getX` keeps its value. The first use
of each is logged as `not implemented, did nothing`: **look for this line first
when a game misses something.**

A database with write-ahead logging has up to three more connections, as on
Android, so that a read does not wait for another thread's transaction: it sees
what was committed last. They are opened when two threads want the database at
the same time. If one of them fails, or the app does what belongs to a single
connection (SQL functions of its own, attached files, `SAVEPOINT` outside a
transaction, a PRAGMA that changes what queries return), that database goes back
to one connection for good and the log says `One connection for all threads that
use <path>` and why. `AXRB_DIRECT_SQLITE_READERS=0` does so for all databases.

What the runtime makes up when it is read (`/proc`, `/sys`) Java reads from
files of the host, `axrb-<process>_proc_...` in its temporary directory. Windows
deletes them when the process ends, in whatever way; elsewhere the next session
does. `File.createTempFile()` uses the app's cache directory, as on Android.

HotSpot compiles methods of any size here (`-XX:-DontCompileHugeMethods`, set in
`hle/jvm.cpp`). By default it leaves those over 8,000 bytes to its interpreter
for good, and conversion makes some methods longer than javac does. Java options
in `_JAVA_OPTIONS` override the runtime's:
`_JAVA_OPTIONS=-XX:+DontCompileHugeMethods` brings the limit back.

`WebView` exists, but every page fails to load as without a network. Services
that ask for a process of their own run in the app's. Android's other apps and
Google Play services do not exist.

`Runtime.maxMemory()` says what it would on Android, the app's memory class:
512 MB, or 1024 MB with `android:largeHeap`. Apps size their caches by it. It is
not a limit here: the heap may grow to a quarter of the PC's memory, and once it
is larger than the memory class, `maxMemory()` says how large it is.

HotSpot compiles a method that holds a lock only if the exception table proves
that the lock is released whatever happens. Any other stays in its interpreter
for good, 10 to 400 times slower. `LockedMethods.java` in `direct/converter`
corrects what dex2jar leaves open there, and with it array accesses and `%`
whose exceptions the app catches. `AXRB_DIRECT_DEX_LOCKS=0` converts without it;
`axrb-container` converts an app again when this or the converter changes. To
see what HotSpot refuses and why, set
`_JAVA_OPTIONS="-XX:+PrintCompilation -Xlog:monitormismatch=info"` and look for
`COMPILE SKIPPED`. `direct/tests/converter/test_locks.py` compares random
programs with javac's code (`--seeds 20` for more of them), and
`locks/Handlers.java` beside it compares the exception handlers of any converted
app with those of its DEX file.

Tools: `direct/converter/tools/FrameworkGaps.java` lists what a converted app
refers to and the framework lacks; `direct/framework/tools/VerifyClasses.java`
loads every class of `framework.jar`.

Several threads convert the classes of an app. If they cannot, dex2jar does it
alone, one DEX file after another, and the converter says so in one line (for a
container in its `convert.log`). `AXRB_DIRECT_PARALLEL_DEX=0` leaves it to
dex2jar at once. The converter's `--check <app.apk>...` does both and compares
every class: do this after a change to `DexConverter.java` or a new dex2jar.

The microphone is the PC's default one for apps with the permission;
`AXRB_MICROPHONE=0` is silence and `tone` a test tone.

`SharedPreferences.apply()` changes the values at once and leaves the file to a
background thread, which begins without delay. An app or AXRB ending the process
waits for it, also with native `exit()`, `abort()` and fatal signals (there
until no file gets finished for 5 s). `Runtime.halt()`, a crash in the Java VM
or in one of the runtime's own functions and a kill from outside do not wait.
`AXRB_DIRECT_ASYNC_PREFERENCES=0` writes the file before `apply()` returns.

### Files that are watched

`inotify` and `android.os.FileObserver` report changes (`src/file_watch.cpp`).
What the app does with system calls is told at once and with the events Linux
has for it, in Linux's order. Everything else that changes the files - Java's
file classes, SQLite, another process, the user in Explorer - comes from Windows
(`src/platform/dir_watch_windows.cpp`), which knows less:

- Nothing about files that are only opened, read or closed unchanged.
- Written data is reported when the file is closed or flushed, not with each
  write. `IN_CLOSE_WRITE` follows as soon as nobody has the file open any more,
  readers included.
- A file that a program elsewhere moves in from outside the app's storage and
  that is empty counts as a new one.

A file that is renamed while the app has it open is reported under both names.
Without a watch none of this runs, and no thread exists for it.
`AXRB_DIRECT_FILE_WATCHES=0` turns it off: the calls succeed and never report
anything, as they do on macOS and Linux hosts and in the other runtimes.

An `AudioTrack` opens, starts and closes its sound stream on its own thread
(`src/hle/media/pcm_track.cpp`), because that takes 40 ms or more in all. Only
the first track of each rate and channel count opens before the constructor
returns, so that the app is told what the device refuses. If a later one cannot
open, it plays silently, the log says so, and the next one is told again.
`AXRB_DIRECT_TRACK_THREAD=0` makes the app's thread wait for all of it.

### What is missing

- What only Meta's servers or a real headset can answer: attestation,
  leaderboards, achievements, matchmaking, purchases, friends.
- Hand tracking where the PC's runtime has none.
- The Java Platform SDK (`com.meta.horizon.platform`).
- Split APKs, cameras, MIDI, OpenMAX AL, mounting OBB files, starting other
  programs, SQLite functions in Java that aggregate.
- On Windows the launcher starts the HLE runtime only when it is built for it
  (`windows_container.md`, "The launcher"); by default it still starts the
  ART-based direct mode and asks for a patched APK. On macOS the launcher starts
  the HLE runtime through `axrb-container` (`macos_build.md`, "The launcher").

Tests: `meta-extensions` and `xr-frame` in ctest, and

```
python direct/tests/xr/test_xr.py
```

which runs arm64 guest code against the null runtime: library names,
negotiation, extensions, haptics, hands, Platform SDK messages, every layer
kind by its pixels, video, OpenGL ES, VrApi with both graphics interfaces,
mixed reality, text entry and dialogs, and an app that
carries its own Khronos loader under another name (skipped without the loader's
AAR, `AXRB_OPENXR_LOADER_AAR`).

## Loader: `JNI_OnLoad`

`System.loadLibrary` judges what `JNI_OnLoad` returns as ART does
(`LoadNativeLibrary` in `java_vm_ext.cc`; `bind_library` in `hle/jvm.cpp`): only
the JNI versions 1.2, 1.4 and 1.6 are good. After any other value it throws
`UnsatisfiedLinkError`, and again for every later attempt; `JNI_OnLoad` runs only
once. Before, only a negative value counted, and the second attempt went through.
`AXRB_DIRECT_ONLOAD_CHECK=0` brings that back for an app that needs it; the log
names the library when it matters ("JNI_OnLoad failed").

Loads from Java wait for each other, `JNI_OnLoad` included, but the loader's own
lock is free meanwhile. A `JNI_OnLoad` that starts a thread and waits for it
used to hang, as every new thread needs that lock.

Two differences from Android are on purpose. An exception that `JNI_OnLoad`
leaves behind with a good version is logged and ignored; ART throws it from
`System.loadLibrary`, but here it mostly means that the framework lacks a class or
method, which the app may do without. And `NativeActivity` runs its library's
`JNI_OnLoad`, which Android's does not, but ignores its failure. Test:
`test_failed_jni_onload` of the container tests; the same calls on Android 16's
own ART give the same texts.

## Native library cache

The HLE loader maps extracted copies of the APK's arm64 libraries, kept per
version of the libraries (`hle/native_libs.h`):

```
<data>\hle-cache\<package>\lib-<fingerprint>\<library>
<data>\hle-cache\<package>\lib-<fingerprint>.complete
```

The fingerprint is the one the translation profile is named after (names,
sizes and CRC-32s of the libraries), so an updated app never meets files of
another version: neither a library that kept its size nor one the update
removed. A library is written beside the folder and renamed into it, and the
`.complete` file is written last. Without it everything is extracted again;
with it a start reads only that file and the sizes of the libraries. Folders of
other versions, and the unversioned `lib` folder of earlier builds, are left
alone: nothing removes them.

## Loader: a `dlopen` that fails

A failed `dlopen` leaves nothing behind (`Linker::undo` in `hle/loader.cpp`), as
in bionic (`find_library` and `soinfo_unload` in `linker.cpp`): all libraries
loaded for it are forgotten and unmapped, those from before stay, no constructor
has run, and the next attempt starts afresh. They used to stay registered, so a
second `dlopen`, or `System.loadLibrary` of a good library with the same file
name, returned one that was never linked. A file whose segments are cut off is
refused; Android also refuses one that lacks only its section headers, which the
loader does not read. A strong import that nobody has is no failure here: it is
bound to a stub and logged ("not provided"). Tests: `failed-load`
(`direct/tests/hle/failed_load_test.cpp`; Android's own linker passes it too)
and `test_failed_libraries` of the container tests.

## Translator

Upstream Dynarmic (0BSD) with AXRB's own patches (`direct/patches`), all AXRB's
own work. In place: in-JIT host calls (above), the fast paths below, strict
exclusive stores and inline LSE atomics. Written but off unless asked for:
per-site indirect-branch caches and blocks that continue behind an
unconditional `B` ("Translator options that are off" below). Not done: keeping
hot guest registers in host registers across blocks (removing the stores that a
later block repeats would save 0.7 to 1.3 % of the main threads' instructions).

### Fast paths (`direct/patches/dynarmic-z-fast-paths.patch`)

Historical figures, noted while the first of these paths were written:
main-thread CPU time per frame went from 4.4 to 3.4 ms in North Star, 3.9 to
3.0 ms in Batman: Arkham Shadow and 5.9 to 5.2 ms in Pinball FX VR (game
thread; its render thread 5.7 to 5.2 ms). No report backs them, and the builds,
settings, machine and number of runs behind them are not recorded, so by the
rule under "Comparing two builds or settings" they are a record of what was
seen, not a speed claim. What paired runs measured since is in the "Measured"
sections below.

- Register values are forwarded inside a block across widths: a 64-bit read of
  a register a 32-bit instruction wrote is the zero-extended value, not a load
  from the guest state (likewise S/D/Q vector registers).
- `cbz`/`cbnz`/`tbz`/`tbnz` end a block with a test and one conditional jump
  (they made a byte, stored it in the stack frame and compared it there).
- Exclusive and acquire loads are ordinary loads (a locked `xadd` of zero cost
  about 20 cycles each); `DMB` is a locked `or` instead of `mfence`. With the
  global monitor, the HLE runtime's default ("Exclusive stores" below), an
  exclusive load also records its address's reservation epoch (two more plain
  loads and stores, no lock).
- The HLE runtime's heap does not tag pointers, so translated code does not
  clear address tags (`set_top_byte_ignore(false)`; a tagged address faults and
  takes the memory callbacks, which clear the tag). With guest memory at host
  addresses no base register is needed either: two more registers for the
  allocator. `AXRB_DIRECT_TBI=1` restores the masking.
- `[base + constant]` is the load's or store's own addressing mode, and
  `base + index * {2, 4, 8}` one `lea`.
- NaN results follow the host (`AXRB_DIRECT_FAST_FP`, default 1): ARM's choice
  of NaN cost a test and a branch after every floating-point operation, a fifth
  of the time of Burst-compiled vector code. Arithmetic results are unchanged.
  `=0` is exact, `=2` also takes the host's reciprocal estimates.
- Guest calls and returns are host calls and returns (`guest_call_stack`,
  `AXRB_DIRECT_CALL_STACK`, on in the HLE runtime): `BL`/`BLR` push the guest
  return address and `call`; `RET` compares its target with the top entry and
  executes `ret`, which the processor predicts like native code. The entries
  live below the JIT's frame (`rbp` is the frame pointer now; host calls
  reserve their home space below the entries). A return that matches no call
  (longjmp, an unwinding exception) looks at the next entries and otherwise is
  an ordinary indirect branch; leaving the JIT, a full stack and a write to
  FPCR empty the stack. Two cases were wrong and are fixed (in `audit-dispatch`,
  not in the Dynarmic tree as it was for the audit build):
  - The code cache is emptied when it fills up, which happens inside a block
    lookup that compiles. The entries of the guest calls in progress then held
    host return addresses into code that was gone or replaced, and their
    returns would have gone there. `ClearCache` now sets a flag
    (`guest_call_stack_stale`) that the code behind every lookup tests: if it
    is set, the guest call stack is dropped down to its bottom entry before the
    lookup's result is used, and the pending returns become ordinary indirect
    branches. Only permanent code runs between the emptying and the drop.
  - The bottom entry, which no call pushed, has the guest address ~0 and had
    the host return address 0: a guest `RET` to ~0 matched it and returned to
    host address 0. Its host return address is now permanent code that pushes
    the entry again and dispatches the return like any branch, which ends in
    the exception for no code at ~0, as `BR` and `BLR` to ~0 do.

  Test: `jitfuzz.exe indirect-evict` ("Other tools" below).
- The indirect-branch dispatch tests for a halt, so a loop made of indirect
  branches alone can be interrupted. So does the return dispatch that is used
  when the guest call stack is off (`AXRB_DIRECT_CALL_STACK=0`, and the ART
  path): only links to earlier addresses tested, so a loop closed by a return
  to an address no call of the loop pushed could not be interrupted.
- `block_side_exits` (`AXRB_DIRECT_BLOCK_EXITS=<n>`, default 0): a block
  continues behind up to n conditional branches forwards, which become side
  exits. No gain was measured on a Zen 5 (it forwards stored values to loads
  without latency, so reloading guest registers at a block's start is nearly
  free there); kept for processors where that is not so.
- Translated code is laid out for the processor's instruction fetch, which is
  what limits Unity's main threads. What a block rarely runs (memory fallbacks,
  slow paths, exits that are not linked yet) goes to a cold region, the second
  half of the code cache. Links between blocks are one plain jump, and a block
  that is translated right after the one that jumps to it follows it without
  any. A block that is only a jump gets a nop in front of it: in the place of the
  jump of the block before it, both would be at one address, and when what it
  jumps to went away, the block before it was sent there again, although the
  guest had changed the second jump since (`dynarmic-zz-lone-jump.patch`; it
  holds for the ART-based mode too; test: `jit-lone-jump` in the build,
  `direct/tests/jit_lone_jump.cpp`).
  The guest state register points 0x80 into the state, so X0 to X30 are
  within a signed byte of it and their loads and stores are 4 bytes long.
- The routines a block calls when a memory access of its own faults (one per
  size, direction and pair of host registers, about 6000 in all) are made when
  a block first needs one (`memory_fallbacks_on_demand`,
  `A64EmitX64::Fallback`), in the cold region, and made again after the code
  cache was emptied. Without the option, which only the HLE runtime sets, all
  are made with the translator: 7 ms and 1.4 MB for every guest thread. With
  it, the cache (1 GiB) is emptied 4 MiB earlier, so that a block that needs
  many new ones finds room for them. The HLE runtime also has the decoder's
  lookup table built without copies (`A64::PrepareDecoder`), about 60 ms less
  once per process; the table is the same. `AXRB_DIRECT_FAST_THREAD_START=0`
  turns off both. Tests in the build: `jit-fallbacks`
  (`direct/tests/jit_fallbacks.cpp`) runs random accesses once on memory and
  once on addresses without any, where every one of them goes through these
  routines, and compares the results (`axrb-jit-fallbacks-test PROGRAMS SEED`
  for more of them); `jit-decoder` compares the two tables entry by entry.
- A thread that ends leaves its translator, with the code it translated, to a
  new one (`new_guest_thread`, `end_guest_thread`, `cpu.cpp`): an app that
  makes a thread per task translates the task once and not in every thread.
  - Translated code holds the addresses of its translator and of its thread, so
    the new `GuestThread` is made where the old one was. It is a new object;
    of the translator, `recycle_jit` (`jit_recycle.h`) clears everything but
    the code.
  - While no thread has it, a translator hears of changed code like that of a
    thread that sleeps (`invalidate_code`), and acts on it before it runs
    again. More than 64 changed ranges become one around all of them. It also
    hears of memory that `mremap` puts over code, and it forgets everything
    when an app flushes the cache at an address where no code can run: that is
    how a JIT engine with a second, writable view of its code does it.
  - Not kept: the translator of a thread that met a fault or an address with no
    code, that ran a signal handler, or that translated more than 2 MiB of
    code; and any other than Dynarmic's.
  - A new thread gets the last one kept from a thread with the same start
    function, or else the oldest. Up to 8 are kept;
    `AXRB_DIRECT_KEEP_TRANSLATORS=<n>` sets another number, 0 turns it off. One
    holds 0.3 to 1.2 MB of memory after a small task, and 22 MB of commit charge.
  - Code that changes without any of this (no cache flush, `munmap`,
    `mprotect`, `mmap` or `mremap`) is not noticed, as in any thread that ran
    it before. A new thread used to see it.
  - `AXRB_DIRECT_TRACE=threads` logs which translators are kept and taken over.

  Tests in the build: `jit-recycle` (`jitfuzz recycle`, "Other tools" below)
  and `thread-reuse` (`direct/tests/hle/thread_reuse_test.cpp`): threads that
  come and go while code changes in every way, that leave registers, signals
  and reservations behind, and that end in a handler or after a fault.
- Condition flags that every path behind a block sets again before reading them
  are not stored (`omit_dead_flags`, `frontend/A64/nzcv_liveness.cpp`): a
  compare and branch is a compare and a branch. The code behind the block is
  looked at when the block is translated, and anything it does not know counts
  as a reader. The words looked at are recorded by page
  (`A64EmitX64::dependents`), so that a change to them retranslates the block.
  They are not in the map of the blocks' own ranges: Unreal has functions in
  which thousands of blocks share an exit, and there every new block copied the
  set of all others (Pinball FX VR started 24 s later). What a debugger or a
  signal handler sees in PSTATE can be older than the last instruction that set
  flags. `AXRB_DIRECT_DEAD_FLAGS=1` stores them all; the ART-based mode always
  does.
- What a translator notes about its code (its blocks, the links to each block,
  the memory accesses that may fault) is in compact tables (`compact_tables`,
  `backend/x64/compact_tables.h`): offsets into the code cache instead of
  addresses, in chunks of up to 64 KiB, so that a table that grows moves next to
  nothing and stops nobody. Accesses are kept in the order of their addresses,
  in which they are emitted, and only looked up after a fault. The hash maps
  they replace took 900 MB for the main thread of Pinball FX VR after a minute,
  over three times its translated code, and doubling one of them took up to
  0.1 s. `AXRB_DIRECT_COMPACT_TABLES=0` uses the hash maps again, as the
  ART-based mode and the emulator runtime's ARM service always do.
  `AXRB_DIRECT_COMPACT_TABLES=check` fills both and compares them at every
  lookup, link and invalidation: it prints how much it has compared (`dynarmic:
  compact tables and hash maps: ...`) and ends the program at the first
  difference. Tests: `jit-tables` in the build (`direct/tests/jit_tables.cpp`),
  and `jitfuzz` with `--new-env FUZZ_TABLES=1` or `=check`.
- Translated code that is thrown away because the program changed it is
  forgotten in full (`forget_dead_links`). Its jumps to other blocks used to
  stay in those tables until the code cache was emptied, and each was rewritten
  whenever its target was thrown away or translated again. An engine that gets
  the same memory for its code again and again (PCRE2: compile a pattern, match,
  free) or patches the same call waited longer each time: after 3,000 patterns
  5 to 10 times as long as at the start. Now a bit for each byte of thrown away
  code tells which jumps can be dropped, when their target goes; only programs
  that change code have these bits. On arm64 a block takes its jumps with it when
  it goes. The option also corrects a fault: a block that starts in the place of
  the jump of the block before it, and is a jump itself, had both in the same
  place. After it was patched, a change of the code it used to jump to sent the
  block before it there again. `AXRB_DIRECT_DEAD_LINKS=1` keeps the old way, as
  the ART-based mode does. Test: `jit-dead-links` in the build
  (`direct/tests/jit_dead_links.cpp`).
- A 32-bit value is not zero-extended again when the host instruction that made
  it has done so (`IsZeroExtendedInGpr`).
- Scalar and vector code keeps values in XMM registers: 32- and 64-bit
  floating-point loads and stores go straight to and from them, AVX's
  three-operand forms replace copies, `FMLA` picks the FMA form whose
  overwritten operand is no longer needed, and upper bits that are known to be
  zero, or that nobody reads, are not cleared again. `Identity` nodes left by
  the IR passes are removed first: they hid most of these cases.
- A load whose result nobody uses, into `XZR` or into a register that is
  overwritten in the same block, is made all the same (`keep_unused_loads`).
  Upstream Dynarmic leaves it out, and with it the fault of a null check that is
  written that way, as .NET's compilers do: `ldr wzr, [x0]`. Fewer than one load
  in a thousand of the three games is of this kind. The ART-based mode leaves
  them out. Tests: `jit-unused-loads` and, in guest code, `unused-loads` (both
  `direct/tests/jit_unused_loads.cpp`). The handler still runs behind the
  translated block, not at the load.
- `FRECPE` of single precision (scalar and vector) is computed in place: the
  exact ARM estimate, not the host's. Zeroes, subnormals, infinities, NaNs and
  results that would be subnormal go to the old routine.
- Instructions that were a C++ call per value or vector are computed in place
  (`inline_slow_forms`): `FRINTA`, `FCVTAS` and `FCVTAU` (needs AVX2), the
  estimates `FRECPE` and `FRSQRTE` of vectors in which a lane is zero, infinite
  or negative (a normalized `(x, y, z, 0)`), `UQXTN`, `UQSHRN` and `UQRSHRN` to
  8 and 16 bits, and `UMAXV`, `UMINV`, `SMAXV` and `SMINV`. Image, audio and
  video code uses them. The half of rounding to nearest with ties away from zero
  is added to the number's bits as an integer, which is exact and sets no status
  bits; the result is then truncated. Results are the same bits as before.
  `AXRB_DIRECT_INLINE_FORMS=0` turns it off; the ART-based mode does not use it.
  Test: `jit-forms` (`direct/tests/jit_forms.cpp`), against a model written from
  Arm's manual, with every mode of FPCR; `axrb-jit-forms-test.exe all` takes all
  2^32 inputs of the 32-bit forms, `time` measures.
- `LD2`, `LD3`, `LD4`, `ST2` and `ST4` of multiple structures (interleaved
  pixels, sound and vertices) access memory in whole vectors and shuffle,
  instead of one access per element (`whole_structure_accesses`). If such an
  access faults, the memory callbacks get its elements one by one, in order, as
  they did before: the address and code a `SIGSEGV` handler sees, the registers
  and what was stored are the same. `ST3` still stores element by element.
  `AXRB_DIRECT_STRUCTURES=0` turns it off; the ART-based mode does not use it.
  Tests: `jit-structures` (`direct/tests/jit_structures.cpp`: every form at
  every offset around protected pages; `axrb-jit-structures-test.exe time`
  measures), `structure-faults` (guest code with a `SIGSEGV` handler) and
  jitfuzz's class `structures` with `--new-env FUZZ_STRUCTURES=1`.
- Every instruction of ARMv8.0 that user space may execute is translated.
  Upstream Dynarmic lacks `SQDMLAL`, `SQDMLSL`, `SQRSHL` and `UQRSHL`, and
  `SQDMULL`, `SQRSHRN`, `SQRSHRUN` and `UQRSHRN` of scalars, which ended an app
  with an illegal instruction; compilers emit them for NEON intrinsics of audio
  and video code. They are translated with `all_saturating_instructions`, which
  the ART-based mode does not set. Tests: `jit-saturating` and, in guest code,
  `saturating-instructions` (both `direct/tests/jit_saturating.cpp`).
- Fused multiply-adds take the fast path with host NaNs too
  (`AXRB_DIRECT_FAST_FP`, above): the sign and payload of a NaN result can
  differ from ARM's, as for the other operations.
- `LDXR`; one `ADD`, `SUB`, `AND`, `BIC`, `ORR`, `ORN`, `EOR` or `EON`; `STXR`;
  `CBNZ` back is translated as the LSE instruction that does the same
  (`exclusive_loops_as_atomics`): one locked host instruction instead of two
  and the reservation. IL2CPP's write barrier and most reference counts are
  such loops. "Exclusive loops" below. `AXRB_DIRECT_ATOMIC_LOOPS=0` turns it
  off.

### Translator options that are off

Both are off unless the variable is set, in the launcher and the tools as
well, and they stay off: the one comparison made, both together in Batman,
shows no clear difference in any metric ("The two options, on against off"
below). Neither has been measured on its own, in another game or with another
count. `audit-dispatch` is the first measured build that contains their code;
`audit-loader` and older do not. They apply to Dynarmic only.

`AXRB_DIRECT_SITE_DISPATCH=1` (`indirect_branch_site_cache`; only a first
character `1` turns it on). Every indirect branch (`BR`, `BLR`) keeps the
target it last went to and that target's translation in memory of its own, and
jumps there itself (with the guest call stack, calls) while the target stays
the same.

- For: a few instructions and an indirect jump the processor predicts for that
  branch alone, in place of the lookup in the dispatch table all branches
  share.
- Against: a branch whose target changes pays the failed comparison, the
  common lookup and the write of the new target each time, which is more than
  the lookup alone; a virtual call that alternates between targets is that
  case. Every indirect branch carries its own memory and more host code.
- Tests: jitfuzz with `--new-env FUZZ_SITES=1`, with and without
  `--new-env FUZZ_CALLS=1`, and `jitfuzz.exe indirect`, which includes the
  cases of `jitfuzz.exe indirect-evict` (a code cache emptied under guest
  calls, branches to ~0; "Other tools" below);
  `jitfuzz.exe indirect-bench [ITERATIONS]` is a microbenchmark, not a
  frame-time figure.

`AXRB_DIRECT_BLOCK_JUMPS=<n>` (`A64::TranslationOptions::block_follow_jumps`;
unset, 0 or not a number: off; at most 64). A block continues at the target of
an unconditional `B` up to n times, when the target is forwards, at most 256
bytes away and on the page of the `B`. Never backwards (no loop inside a
block), never `BL`, not while single-stepping and not past the block's
instruction limit (`AXRB_DIRECT_BLOCK_SIZE`, 64).

- For: the instructions behind the jump use the values the block already
  holds instead of reading the guest state again, and the link between two
  blocks goes away.
- Against: the code behind a jump is translated into every block that jumps
  to it, and again as a block of its own when something else branches there:
  more host code and more time translating. A block's range runs to its last
  instruction and includes the bytes jumped over, so a write to those
  invalidates the block too. Blocks get longer, and a halt takes effect at a
  block's end.
- The translator reads the variable itself, once per process, for every
  embedder that leaves the count at 0; `cpu.cpp` leaves it at 0. It therefore
  also applies to the ART-based mode and to any test that links Dynarmic, which
  is why the tests below remove it from their environment.
- Tests: `jit-block-jumps` and `jit-block-jumps-cycles` in the build (target
  `axrb-jit-block-jumps-test`, `direct/tests/jit_block_jumps.cpp`). The
  translator alone (which `B` is followed, the block's range, values carried
  across the jump), then random programs of forward branches and programs that
  rewrite their own code, run in child processes with the option off and on
  and with side exits off and on: final states, tick counts, exception
  addresses and single-stepped runs must be identical, and the option must have
  merged blocks. The second test sets `JUMPS_CYCLES=1`, which runs all of it
  with cycle counting (AXRB Direct runs without).
  `ctest --test-dir build/direct -C Release -R jit-block-jumps`.

### Exclusive stores (`LDXR`/`STXR` and their variants)

Two ways to decide whether an exclusive store succeeds (`cpu.cpp`):

- Strict, the global monitor: every exclusive store by another thread to the
  address fails the pending one, also when the value is the loaded one again
  (ABA).
- Unsafe (`Unsafe_IgnoreGlobalMonitor`): a host compare-and-swap against the
  value the paired exclusive load saw. Atomic and cheaper, but it succeeds when
  other threads changed the value and restored it in between. Code relies on
  that store failing: a lock-free free list pops with
  `ldaxr x0, [head]; ldr x1, [x0]; stlxr w2, x1, [head]`, and with the head
  popped and pushed back in between, `x1` is a node that is no longer the next
  one. Unity's allocator has this sequence.

Defaults: strict in the HLE runtime, unsafe in the ART-based mode (unchanged
there). `configure_hle_cpu` sets the HLE default together with the guest call
stack; neither depends on Top Byte Ignore, and `AXRB_DIRECT_TBI=1` changes the
address masking and nothing else.

`AXRB_DIRECT_STRICT_EXCLUSIVE=0` is the opt-out (unsafe in the HLE runtime, to
measure what the monitor costs; a game may then corrupt its lock-free
structures), `=1` turns the monitor on in the ART-based mode. Only the first
character is read; anything else is the default. The log says which is in use, once: `exclusive stores: global
monitor` or `compare-and-swap only (ABA unnoticed)`.

Reservation epochs: upstream's monitor takes one lock around every exclusive
load and store and ends the other threads' reservations by visiting every
thread's slot at each store. Here there is no lock all threads share. Each
address hashes to one of 4096 slots, a 64-bit counter in a cache line of its
own, whose lowest bit says that a store is in progress:

- An exclusive load records the counter (without that bit) and then reads the
  value. It writes nothing shared; what it records is in a cache line of its
  own thread.
- An exclusive store sets the bit with one compare-and-swap that requires the
  counter to be the recorded one. Any other value fails the store: another
  store has passed, or is passing. With the slot held it stores the value with
  the compare-and-swap against the loaded one (plain stores and LSE atomics do
  not take the slot), and releases the slot: the next counter if it stored,
  which ends everybody else's reservation of the address, the recorded one if
  not.

Nobody waits for a slot: a store that finds it held fails, which the
architecture allows, and the guest's loop comes back. The counters never return
to a value, so a value changed and restored by exclusive stores is noticed
(ABA). Two addresses that share a slot only make a store fail that could have
succeeded. The x64 backend uses this for A64 with the monitor on, in the
translated code and in the callbacks (`ExclusiveMonitor::ReadAndMark` and
`DoExclusiveOperation` do the same steps, so a pair may load inline and store
through a callback, as after a fault at an address without memory, which runs
the callback with the slot held). A32 and the unsafe mode are as upstream;
their stores through the callbacks take the lock and advance the slot too.

Limitations of strict:

- Plain stores: a store that is not exclusive ends no reservation. Another
  value written that way fails the pending store, because the value is compared
  as well, but a plain store of another value followed by one of the loaded
  value (plain ABA) goes unnoticed. An ARM processor fails that store.
- LSE atomics: likewise. An LSE atomic is a host atomic instruction the monitor
  does not see, so an A-B-A sequence of LSE atomics on a word goes unnoticed by
  an exclusive pair on it. See `AXRB_DIRECT_HLE_LSE` and "Exclusive loops"
  below.
- Aliases: a reservation is on a guest virtual address. A store through another
  mapping of the same memory is not associated with it. Not tested, nor is an
  address that differs in its tag only.
- Cost: a pair is two locked instructions instead of one, and a few plain
  ones. `exclusive-bench` ("Other tools" below), 12 logical processors, ns per
  `ldaxr`/`add`/`stlxr` increment, threads on a counter each: 8.5 to 16 from 1
  to 12 threads (unsafe: 4.4 to 10; with the lock this replaced: 48 with one
  thread, 1700 with 8, 3200 with 12). All threads on one counter, which no
  program does for long: 1100 with 8 threads (unsafe 255, the lock 6600); two
  cache lines travel between the threads instead of one. The effect on a
  game's frame time has not been measured in paired runs.
- Slots: 4096 cache lines (256 KiB). Addresses that share one fail each
  other's stores when they are stored to at the same time, and a thread that
  is descheduled between taking a slot and releasing it (a few instructions,
  or a callback after a fault) fails every store to the slot's addresses until
  it runs again; the guests' loops spin meanwhile, as they would on a lock.

Tests: jitfuzz `exclusive` and `exclusive-stress` ("Other tools" below).

### Flushed code

`IC IVAU` flushes one 64-byte line, for every thread. Each thread has a queue of
ranges whose translations it discards before it runs guest code again; one that
sleeps takes nothing from it. Lines that follow one another are joined into one
range, and a queue of 1024 ranges is shortened to half by joining the ones with
the smallest gaps (`direct/src/code_ranges.h`): more may be discarded than was
flushed, never less. `AXRB_DIRECT_JOIN_FLUSHES=0` keeps every line an entry of its
own. Test: `code-ranges`.

### Inline LSE atomics

The ARMv8.1 atomics are translated; upstream Dynarmic leaves them to the
interpreter (`fallback.cpp`), which meant leaving the translated code for
every one.

- `CAS`, `SWP` and `LD<op>` (`LDADD`, `LDCLR`, `LDEOR`, `LDSET`, `LDSMAX`,
  `LDSMIN`, `LDUMAX`, `LDUMIN`), in all four sizes (8 to 64 bits) and all
  acquire/release variants, are one host atomic instruction on guest memory
  when fastmem is in use (x64 backend): `lock cmpxchg` for `CAS`, `xchg` for
  `SWP`, `lock xadd` for `LDADD`, and for the others a load and a
  `lock cmpxchg` that is repeated while another thread changed the value. The
  acquire/release variants are the same code: a locked instruction is a full
  barrier.
- `CASP` (register pairs) is still interpreted.
- Without fastmem, or when the host instruction faults (a tagged address while
  tags are not cleared, an unmapped or protected page), the operation runs in
  `UserCallbacks::MemoryAtomicCompareSwap*` / the fetch-and-operate callback
  (`cpu.cpp`), atomically as well. A real fault raised from there reports the
  pc of the block, not of the instruction: the precise instruction is not
  known in a memory callback (as for loads and stores).

The guest is not told about them by default. Code built with
`-moutline-atomics` (the NDK's default) asks once per library whether the CPU
has LSE (`getauxval(AT_HWCAP)`) and then runs every atomic operation either as
one LSE instruction or as an exclusive pair; unasked, it takes the pairs, which
under the strict monitor are the expensive ones. `AXRB_DIRECT_HLE_LSE=1`
(exactly `1`) advertises LSE in `AT_HWCAP`, `ID_AA64ISAR0_EL1` and
`/proc/cpuinfo`, in the HLE runtime on Dynarmic only (`AXRB_DIRECT_TRANSLATOR`
unset or `dynarmic`); the ART-based mode and Digitalis never advertise it. The
log then has `advertising the LSE atomics to the guest`.

Why it is opt-in:

- Mixed code. Libraries that use exclusive pairs whatever the CPU says (inline
  atomics, `-mno-outline-atomics`) then share words with
  libraries that use LSE atomics, and a pair does not notice an A-B-A sequence
  of LSE atomics on its word (above). No test covers that mix.
- `CASP` is interpreted, so code that uses it leaves the translated code each
  time.
- No game has been measured or played through with it; a gain in frame time is
  expected from the cost of the pairs, not shown.

Tests: jitfuzz's class `lse` and `lse-stress` ("Other tools" below). Their
effect on frame time was not measured on its own; they are part of the audit
build measured below.

### Exclusive loops

A compiler without LSE writes an atomic read-modify-write as

    L: ldxr x9, [x8] ; orr x9, x9, x10 ; stxr w11, x9, [x8] ; cbnz w11, L

In the profiles of the unchanged build, 5.6 % of the samples of North Star's
main thread and 10.8 % of Batman's lay at the locked instructions of exclusive
pairs; one such loop, IL2CPP's write barrier, had 2.3 % and 3.8 %. The
translator recognises the loop (`TranslatorVisitor::ExclusiveLoop`) and
translates it as `LDADD`, `LDCLR`, `LDEOR` or `LDSET`, whatever the registers
hold afterwards included (the status register is 0). Anything that is not
exactly this, an operand the loop itself changes, a shifted operand, another
instruction in between, stays a pair.

What it gives up: such a store does not end the reservations of other guest
threads, as with the LSE instructions ("Inline LSE atomics" above). Another
thread's pair then compares values only, so it does not notice arithmetic that
was undone in the meantime (A-B-A) on its word. Code whose correctness depends
on that is a lock-free list whose head is popped with a pair; list heads are
changed by loops with a load or store of the node in between, which are not
recognised, and by exchanges, which are left alone for this reason.

The libc companion uses LSE instructions itself (`-march=armv8-a+lse`): its
mutexes and read-write locks compare values, and nobody else touches those
words except the runtime's own host functions, which use host atomics.

Tests: jitfuzz with `--env FUZZ_ONLY=atomic --new-env FUZZ_LOOPS=1`, and
`lse-stress` with `FUZZ_LOOPS=1` (recognised loops, unrecognised ones and LSE
instructions on the same counter).

### Measured: the audit build

Paired runs with `compare.py`, label `audit2-ab`; the reports are
`out/hle/compare/{northstar,manta,pinball}-audit2-ab/report.json`.

These runs predate strict exclusive stores: both builds are older than the
HLE runtime's default of the global monitor, so the figures say nothing about
the current default, and no paired comparison of strict against unsafe is
recorded here.

- A, "before": `out/hle/exe/audit-before/axrb-direct.exe`, SHA-256
  `0ff18928cac02024b973753b65decd62faa8b9b2b38f2ac323a55081c912c2e3`.
- B, "audit-integ2": `out/hle/exe/audit-integ2/axrb-direct.exe`, SHA-256
  `3c3042bdc9f867f70d0a3c9ef38b20e30122f8c116e994f0bb86625eea1665d0`.
- Headless (null OpenXR runtime, `--hz 20000`), translation ahead of execution
  off, three paired rounds per game, each game left in the scene it starts in:
  North Star 60 s, Batman 70 s (2 windows skipped each), Pinball 95 s (5
  skipped). All three comparisons are valid; calls per frame agree within
  1.3 % and the XR images are the same on both sides in every round.

Medians of A and B; the change is the median of the three per-round ratios
B/A, with its 95 % interval:

| Game | Metric | A | B | Change | Interval | Verdict |
|---|---|---|---|---|---|---|
| North Star | `main_ms` | 3.08 | 2.99 | -1.3 % | 0.950 to 1.019 | no clear difference |
| North Star | `process_ms` | 10.61 | 10.54 | +2.5 % | 0.964 to 1.077 | no clear difference |
| North Star | fps | 274.8 | 277.0 | +0.4 % | 0.973 to 1.023 | no clear difference |
| Batman | `main_ms` | 2.80 | 2.73 | -2.5 % | 0.914 to 1.015 | no clear difference |
| Batman | `process_ms` | 6.73 | 6.25 | -4.5 % | 0.899 to 0.986 | no clear difference |
| Batman | fps | 296.5 | 307.1 | +3.6 % | 1.008 to 1.055 | no clear difference |
| Pinball | `main_ms` | 4.92 | 4.75 | -3.3 % | 0.949 to 0.993 | no clear difference |
| Pinball | `process_ms` | 16.66 | 16.22 | -2.7 % | 0.945 to 1.007 | no clear difference |
| Pinball | fps | 177.9 | 180.2 | +1.6 % | 1.008 to 1.035 | no clear difference |

The result is no clear gain: every metric of every game is
`no clear difference`. Most changes point B's way by a few percent, but none
exceeds the noise between runs of one side (2.5 to 11 %), and in North Star
the rounds do not agree in direction. These runs support no multiple of any
kind.

What they do not cover:

- Start scenes only, with a fixed pose; no gameplay, no loading, no headset.
- North Star's render thread was among the five busiest threads in round 3
  only, so its work per frame was checked on the main thread in rounds 1 and 2.
- The halt test at returns with the guest call stack off (above) was added
  after `audit-integ2` was built: neither side has it, and the current build
  has not been compared against either.
- Strict exclusive stores and reservation epochs, for the same reason.

### Measured: `audit-before` against `audit-loader`

Label `audit-loader-ab`. A here is `audit-before`, an older build than the A
of the next section, and the two sets of figures do not chain. Three reports
stand:

- `out/hle/compare/northstar-audit-loader-ab/report.json`
- `out/hle/compare/manta-audit-loader-ab-rerun/report.json`
- `out/hle/compare/pinball-audit-loader-ab/report.json`

`out/hle/compare/manta-audit-loader-ab/report.json` is invalid and counts for
nothing: in round 3 the run of A produced no XR frames (the game did not get
that far in 70 s; the log does not say why), so no window was common to all
runs. All six runs were made again under the label `audit-loader-ab-rerun`;
Batman's figures below are from that.

- A, "before": `out/hle/exe/audit-before/axrb-direct.exe`, SHA-256
  `0ff18928cac02024b973753b65decd62faa8b9b2b38f2ac323a55081c912c2e3` (the A of
  the audit build above).
- B, "audit-loader": `out/hle/exe/audit-loader/axrb-direct.exe`, SHA-256
  `7cac2bc40522e2f166603f12e8cd9db417ad4dff38e50e5709983d6a931ceda6`. It has
  everything up to the `dlopen(NULL)` handle: the audit build's changes, strict
  exclusive stores with reservation epochs (the HLE default), the profiler's
  sampling rate. It has neither `syscall`'s gate nor the two translator options
  that are off.
- Same setup as the audit build: headless, `--hz 20000`, translation ahead of
  execution off, default settings on both sides, three paired rounds, start
  scenes. North Star 60 s, Batman 70 s (2 windows skipped each), Pinball 95 s
  (5 skipped); 8, 9 and 11 windows per run compared. Calls per frame agree
  within 0.4 % in every round and the XR images are the same on both sides. No
  run logged a guest exception.

| Game | Metric | A | B | Change | Interval | Noise | Verdict |
|---|---|---|---|---|---|---|---|
| North Star | `main_ms` | 2.895 | 2.88 | -0.5 % | 0.974 to 1.024 | 1.2 % | no clear difference |
| North Star | `process_ms` | 10.225 | 9.60 | -5.3 % | 0.903 to 0.988 | 7.0 % | no clear difference |
| North Star | fps | 287.95 | 290.55 | +0.9 % | 0.990 to 1.020 | 1.4 % | no clear difference |
| Batman | `main_ms` | 2.59 | 2.77 | +7.0 % | 1.041 to 1.098 | 4.3 % | B worse |
| Batman | `process_ms` | 6.04 | 6.20 | +2.7 % | 0.974 to 1.060 | 8.0 % | no clear difference |
| Batman | fps | 314.7 | 299.8 | -4.7 % | 0.944 to 0.957 | 2.8 % | B worse |
| Pinball | `main_ms` | 4.50 | 4.54 | +1.5 % | 0.985 to 1.029 | 2.6 % | no clear difference |
| Pinball | `process_ms` | 15.64 | 15.05 | -2.2 % | 0.935 to 1.007 | 4.8 % | no clear difference |
| Pinball | fps | 189.2 | 189.1 | -0.2 % | 0.992 to 1.007 | 2.6 % | no clear difference |

The result: no gain in any game, and Batman is slower on B. Its main thread
takes 7 % more CPU time per frame and it makes 4.7 % fewer frames, in all three
rounds. North Star and Pinball show no clear difference in any metric.

What these runs do and do not say:

- B differs from A in everything listed above at once, so they do not say which
  change costs Batman its 7 %. Strict exclusive stores are the first suspect and
  nothing more: `manta-audit-strict-ab` (A against the build with strict stores
  and without the `dlopen(NULL)` handle, `audit-strict`) is invalid, as is
  `manta-manta-haptic-cost` (`audit-strict` against `audit-loader`). In one
  round of each, the `audit-strict` side did other work per frame: about 6000
  calls on the main thread where the other runs have about 950, which the
  second report names as a loop of guest exceptions ("One run" below; the
  first was made before that check). No valid report isolates either change in
  Batman.
- In Batman the sides do not do the same work outside the two threads the
  check looks at. On A the Haptics SDK's background thread panics at start
  (`DlOpenUnknown`); on B it runs. Calls per frame of the main and render
  threads agree, and `process_ms` shows no clear difference, but the comparison
  cannot tell what that thread adds.
- North Star's render thread was among the five busiest threads in few
  windows, so its work per frame was checked on the main thread only.
- Start scenes with a fixed pose; no gameplay, no loading, no headset. One
  machine.
- The current tree is newer than B (`syscall`'s gate, the fixes to the guest
  call stack, the two options). It is compared against B in the next section,
  not against A.

### Measured: `audit-loader` against `audit-dispatch`

What the changes since `audit-loader` add, at default settings; label
`dispatch-default`. Three reports stand:

- `out/hle/compare/northstar-dispatch-default/report.json`
- `out/hle/compare/manta-dispatch-default/report.json`
- `out/hle/compare/pinball-dispatch-default-rerun/report.json`

`out/hle/compare/pinball-dispatch-default/report.json` is invalid and counts
for nothing. In round 1 the run of A was in another scene: it never made the
2566x786 swapchain every other Pinball run has, its main thread made 2126
calls per frame where the others make about 8290, its render thread 487
instead of about 9130, and it ran at 909.5 fps with 0.63 ms of main-thread time
per frame against about 190 fps and 4.5 ms. As a single run it passed (XR
frames, enough windows, no exception loop); the comparison's checks of the
images and of the calls per frame refused it. Why the game stayed in that
scene is not known. All six runs were made again under the label
`dispatch-default-rerun`, which is valid without warnings; Pinball's figures
below are from that.

- A, "audit-loader": `out/hle/exe/audit-loader/axrb-direct.exe`, SHA-256
  `7cac2bc40522e2f166603f12e8cd9db417ad4dff38e50e5709983d6a931ceda6` (the B of
  the section above). This is not `audit-before`: the baseline of the two
  earlier comparisons is a different, older build, and nothing here is
  measured against it.
- B, "audit-dispatch": `out/hle/exe/audit-dispatch/axrb-direct.exe`, SHA-256
  `9c1ed3b4a628cebe63f60619b38d14a06d3d7e77d87152953d05ce586c97c27e`. On top of
  A it has `syscall`'s gate ("Host calls" above), the two fixes to the guest
  call stack (a cache emptied under guest calls, returns to ~0) and the code of
  the two translator options, which are off.
- Same setup as before: headless, `--hz 20000`, translation ahead of execution
  off, default settings on both sides (only `AXRB_NULLXR_LOG=1`), three paired
  rounds, start scenes. North Star 60 s, Batman 70 s (2 windows skipped each),
  Pinball 95 s (5 skipped); 8, 9 and 10 windows per run compared. The XR images
  are the same on both sides in every round. Calls per frame differ by up to
  6.3 % on the main threads of North Star and Batman, always B below A, which
  is the replayed `syscall()` calls A counts twice (the table under "Host
  calls"); in Pinball they agree within 0.3 %.

| Game | Metric | A | B | Change | Interval | Noise | Verdict |
|---|---|---|---|---|---|---|---|
| North Star | `main_ms` | 2.93 | 2.77 | -6.8 % | 0.910 to 0.968 | 3.9 % | B better |
| North Star | `process_ms` | 10.205 | 9.28 | -9.1 % | 0.851 to 0.952 | 6.3 % | B better |
| North Star | fps | 285.0 | 302.05 | +6.6 % | 1.048 to 1.086 | 3.8 % | B better |
| Batman | `main_ms` | 2.82 | 2.54 | -9.3 % | 0.885 to 0.931 | 8.5 % | B better |
| Batman | `process_ms` | 6.41 | 5.19 | -16.6 % | 0.794 to 0.858 | 6.9 % | B better |
| Batman | fps | 298.2 | 320.5 | +7.5 % | 1.065 to 1.084 | 4.0 % | B better |
| Pinball | `main_ms` | 4.425 | 4.515 | 0.0 % | 0.974 to 1.023 | 5.3 % | no clear difference |
| Pinball | `process_ms` | 15.21 | 15.23 | +0.1 % | 0.986 to 1.039 | 1.7 % | no clear difference |
| Pinball | fps | 188.65 | 191.65 | +1.3 % | 1.005 to 1.019 | 4.0 % | no clear difference |

The result: B is better than A in North Star and Batman in every metric, in
all three rounds, and no different in Pinball. Per frame the process uses 9 %
less CPU time in North Star and 17 % less in Batman, and the two games make
6.6 % and 7.5 % more frames.

What these runs do and do not say:

- They are increments over `audit-loader`, not over `audit-before`. The
  section above has Batman's main thread 7 % slower on `audit-loader` than on
  `audit-before`, so part of Batman's gain here may only take that back.
  Ratios from two comparisons with different rounds are not multiplied, and no
  comparison of `audit-before` (or of the ART-based mode) with
  `audit-dispatch` is recorded in this document.
- B differs from A in several things at once, so they do not prove which one
  helps. The gate is the candidate, and the pattern fits it: the two games
  whose threads replayed `syscall()` calls every frame gained, and Pinball,
  which shows no replays, did not. The fixes to the guest call stack add one
  test of a flag behind each block lookup.
- North Star's render thread was among the five busiest threads in few
  windows (1 to 4 per run), so its work per frame was checked on the main
  thread only; the report warns of that.
- Start scenes with a fixed pose; no gameplay, no loading, no headset. One
  machine.

#### The two options, on against off

Label `dispatch-options`,
`out/hle/compare/manta-dispatch-options/report.json`: Batman, both sides
`audit-dispatch`, B with `AXRB_DIRECT_SITE_DISPATCH=1` and
`AXRB_DIRECT_BLOCK_JUMPS=4`. Same setup; valid without warnings, 9 windows per
run, calls per frame within 0.5 %, the same XR images.

| Metric | A (off) | B (on) | Change | Interval | Noise | Verdict |
|---|---|---|---|---|---|---|
| `main_ms` | 2.62 | 2.56 | 0.0 % | 0.959 to 1.031 | 4.6 % | no clear difference |
| `process_ms` | 5.29 | 5.26 | -0.4 % | 0.951 to 1.036 | 2.5 % | no clear difference |
| fps | 317.8 | 319.2 | +0.7 % | 0.998 to 1.012 | 0.7 % | no clear difference |

No clear uplift: every interval includes 1 and no change exceeds the noise.
The options stay off. The run covers both options together, one game and one
count of followed jumps; it does not say what either does alone, in North Star
or Pinball, or to the time a game takes to start (more host code to
translate), and it shows no harm either.

What did not matter on this processor, measured: the number of loads and stores
of guest registers as such. What did: instructions per guest instruction, locked
instructions, NaN checks and returns.

### Measured: `perf-base` against `final`

What the performance pass of 2026-12-22 adds, at default settings: direct host
calls and the companion ("Host calls" above), and the code layout, dead flags,
floating-point, `FRECPE` and exclusive-loop paths ("Fast paths"). Reports that
stand (label `final2-oldlibc`):

- `out/hle/compare/northstar-final2-oldlibc/report.json`
- `out/hle/compare/manta-final2-oldlibc/report.json`
- `out/hle/compare/pinball-final2-oldlibc/report.json`

A is `out/hle/exe/perf-base/axrb-direct.exe`, SHA-256
`b039f1eada7772250b8a6b8a5fd6b697acfb31c2619916c8c6777bdfb0acff37` (the tree
of 2026-12-21). B is `out/hle/exe/final/axrb-direct.exe`, SHA-256
`348a14446e4510cac3805019476a93530364c6a48dac121d7906f07a6b7b73ff`, which also
has the container work done meanwhile (`windows_container.md`). Ryzen 5 9600X,
RTX 5070 Ti, Windows 11; null OpenXR runtime at 20000 Hz, three rounds in
alternating order, the checks and statistics of `compare.py`. Each run waited
until other programs used less than 1.8 cores; they used 0.4 to 2.1 during the
runs. Both sides have the old companion, so that the calls per frame can be
compared: they are within 1 %, and the XR images are the same.

| Game | Metric | A | B | Change | Interval (B/A) | Noise |
|---|---|---|---|---|---|---|
| North Star | fps | 310.6 | 460.3 | +47.0 % | 1.442 to 1.494 | 10.3 % |
| | `main_ms` | 2.63 | 1.61 | -38.8 % | 0.596 to 0.662 | 14.3 % |
| | `process_ms` | 9.21 | 5.98 | -32.2 % | 0.628 to 0.713 | 8.0 % |
| Batman | fps | 309.3 | 482.3 | +56.1 % | 1.547 to 1.579 | 1.2 % |
| | `main_ms` | 2.63 | 1.55 | -41.2 % | 0.562 to 0.609 | 3.8 % |
| | `process_ms` | 5.56 | 3.47 | -37.6 % | 0.601 to 0.652 | 4.3 % |
| Pinball | fps | 186.0 | 279.5 | +49.8 % | 1.472 to 1.564 | 4.0 % |
| | `main_ms` | 4.58 | 2.90 | -35.7 % | 0.602 to 0.662 | 6.5 % |
| | `process_ms` | 15.27 | 9.95 | -33.3 % | 0.617 to 0.677 | 6.9 % |

As shipped, with the new companion in B (label `final2`; the reports are marked
invalid because of the companion's calls, "The libc companion" above): fps
+48.3 %, +53.9 % and +57.6 %, `main_ms` -37.5 %, -41.9 % and -39.0 %, in the
same order. The first frame-rate line comes after 10.8 s instead of 11.4
(North Star), 13.7 instead of 14.3 (Batman) and 17.2 instead of 17.0 (Pinball).

Which part brings how much, from builds of the stages run in turn in North Star
(three rounds, other programs using 1 to 3.5 cores, which slows the old build
more than the new one; no report was kept, so an indication rather than a
measurement by the rules below; `main_ms` relative to `perf-base`): code
layout 0.64, dead flags as well 0.55, direct host calls and the floating-point
paths as well 0.50, `FRECPE` and exclusive loops as well 0.49. The new
companion made no difference to frame times beyond the noise.

Limits: start scenes with a fixed pose, no gameplay and no headset, one
machine. The frame rates are not what a headset shows; the CPU time per frame is
what carries over ("Headless numbers and headset numbers" below).

### Changing Dynarmic (`third_party/dynarmic`, `direct/patches`)

`third_party/` is not in the repository; what is committed are the patches in
`direct/patches`. `scripts/build/direct_deps.ps1` fetches the pinned Dynarmic and
brings `third_party/dynarmic` to the pinned sources plus all
`dynarmic-*.patch`, in name order except that `dynarmic-arm64-host.patch`, the
backend for Apple Silicon, comes last. `scripts/build/direct_deps.sh` does the
same on macOS and Linux, but never carries changes over to new patches: it
leaves a tree that has any alone. Both first apply the patches to the pinned
sources in a scratch index, so a patch that does not apply fails before any file
is touched. They then compare the working tree with that result and only write
when what the tree holds is accounted for. `direct_deps.ps1`:

| The tree holds | What happens |
|---|---|
| the pinned sources plus the patches | nothing |
| the pinned sources | the patches are applied |
| what an earlier patch set made and nothing else (the tree recorded in `.axrb-patches`) | updated to the current patches |
| changes of its own, patches unchanged | left alone, with a warning that lists the files; `-Strict` fails instead |
| changes of its own, and the patches changed since | the changes are saved to `out/deps/dynarmic-local-<UTC time>.patch` and tried on top of the new patches in an index. If they apply, the tree is updated and keeps them (with a warning); if not, the script fails and the tree is unchanged. `-Strict` refuses before anything is written |
| something else, with no record of the patches it was made from | the script fails; the tree is unchanged |

Changes made in `third_party/dynarmic` are never discarded, except with
`-ResetDynarmic`: that makes the tree the pinned sources plus the patches again,
after saving what it held to `out/deps/dynarmic-local-<UTC time>.patch` (a patch
to the pinned sources). An earlier version of this document said the tree is
rebuilt from the pinned sources whenever the set of patches changes; it is not.

Working on the translator:

1. Edit `third_party/dynarmic` and build. `scripts/build/direct_deps.ps1`
   without `-Strict` warns that the tree differs and keeps it.
2. Test (`direct/tests/jitfuzz`, below) and measure (below).
3. `python direct/tools/hle/make_dynarmic_patch.py` rewrites
   `direct/patches/dynarmic-z-fast-paths.patch` as the difference between the
   tree and the pinned sources with the earlier patches, then checks that the
   pinned sources plus all patches reproduce the tree (exit code 1 if not). It
   looks at files under `src/` only: a change elsewhere in the tree does not get
   into the patch. The patches that apply after that one stay as they are; to
   change what they hold, name them: `make_dynarmic_patch.py zz-lone-jump`, and
   `arm64-host` for the arm64 backend. `direct/tests/jit_arm64/run.sh` tests that
   backend in QEMU.
4. `scripts/build/direct_deps.ps1 -Strict` passes only if the tree is exactly the
   pinned sources plus `direct/patches`, and records the patch set and its tree
   in `.axrb-patches`. Run it before committing `direct/patches`.

`powershell -NoProfile -ExecutionPolicy Bypass -File tests/integration/test_direct_deps.ps1`
tests these cases against a throwaway repository in the temp directory.

### Translated code kept between starts (experimental)

A game translates the same few hundred thousand blocks at every start (Pinball
FX VR 850,000 until its first frame). With `direct/src/code_store.cpp` they are
kept in a file and copied from it at the next start. HLE runtime with Dynarmic
on x64 Windows only: the arm64 translator, the ART-based direct mode and the
emulator's ARM service do not have a store, and `UserConfig::block_store` is
null there.

It is experimental, and off unless it is asked for: `--code-cache on`, stored for
an app with `axrb-container set com.example.app --code-cache on`
(`windows_container.md`) or given to `axrb-direct`. Off, there is no file,
folder or thread of it, a file from before is neither read nor changed,
libraries lie where the system puts them, and the translator makes the same code
as without this feature. The rest of this section is about a run that has it on.

- `AXRB_DIRECT_CODE_CACHE` is for tests and wins over the setting: `0` is off,
  `1` is on, and `check` is on with every block taken from the file translated
  as well and compared; the first difference ends the process. Empty is as if it
  were not set, anything else is off. `AXRB_DIRECT_HOST_FEATURES=<mask>`, also
  for tests, has the translator use only these features of the processor
  (hexadecimal, the bits of Dynarmic's `HostFeature`).
- The file is `<data>\code-cache\<package>\<fingerprint>.axrbcode`, beside the
  folders that are mounted for the app and not in one of them. The fingerprint
  is made of the names, sizes and CRC-32s of the APK's arm64 libraries. Files
  of other versions of the app are deleted at the start, and another build of
  AXRB starts the file anew. The folder goes with the container, when the app's
  data is cleared, and when `axrb-container set` turns the setting off. After a
  single run with it (`run --code-cache on`) or with the variable the file stays
  until then; nothing makes it grow meanwhile.
- Its size is 380 bytes per block, 340 MiB for Pinball, and at most 512 MiB.
  Nothing is written when less than 1 GiB is free on the drive. Nine of ten
  blocks in it are used again at a later start, so there is little to drop. (As
  a compressed file it takes half the space, but the start is slower.)
- What a game reads of the file counts as its working set (400 to 500 MiB more
  while Pinball loads), but Windows can take those pages away without writing
  them. When a game has hardly needed new blocks for ten seconds, the store
  gives them back itself (70 to 85 MiB more are left after a minute).

**Writing.** A thread that has translated a block copies it, with notes of every
address in it, into a queue (at most 64 MiB; what does not fit is not kept).
One thread below normal priority checks the blocks and appends them in pieces
of 512 KiB, or after a second. What was written is mapped and used at once, so
that threads of one run take blocks from each other as well. The end of an app
does not wait for the thread: what is not written by then is translated and
written at the next start.

**What an address in a block becomes** (`stored_block.h` in our Dynarmic). The
emitter notes each when it writes it, by what it is: an offset in the program,
in the code buffer's fixed part or in its constants; a link to another block; a
place that is patched when an access faults; a pointer to the translator's own
objects. A block with something nobody noted is not kept, for instance one that
calls a host function by a pointer made at run time. The writer decodes the code
once more and refuses a block with an immediate or displacement that looks like
an address of the host and has no note.

**Reading.** At the start a thread maps the file and builds the index
(0.2 s for Pinball's); until it has come to a block, that block is translated.
A thread that needs a block copies it out of the mapping, and uses the copy if

- the file's header names this very build (a hash of the program's code), and
  the same processor model, features and translator options
  (`Jit::BlockStoreKey`, which does not compile when an option is missing in it).
  `compact_tables` and `memory_fallbacks_on_demand` are not among them: they
  change what is noted about a block and where it lies, not the block;
- its checksum is right, and every offset and size in it is within bounds;
- all instructions the translation was made from are in memory now, in a
  mapping of a file that is executable, no longer writable and not shared (which
  another mapping could write to). Code a game generates, or a library it has
  patched, is translated as before and never written: the writer compares a
  block's instructions with the library's file.

From there on the block is one the translator made itself: it is linked,
patched when an access faults, and thrown away by `mprotect`, `munmap`, an
instruction cache flush or a full code buffer in the same way.

Blocks have guest addresses in them, so the loader puts each library at an
address that depends on its path alone, in 4 GiB at 253 GiB that are kept free
for that. If Windows has put something there, as it does in one of about 200
starts, the run has no store and starts as slowly as without it.

**Protection.** The file holds x64 code that runs as it is. The app's file
system has no path that leads to it: there is no store if the folder lies in a
directory mounted for the app, also by another name (`Vfs::reaches`), and the
test tries the ways around that. The checksums find damage, not intent: a
program with the user's rights can change the file, as it can change `app.jar`
or AXRB itself. The same goes for an app that sets out to break AXRB, with or
without the file (`docs/windows_container.md`: a container is not a sandbox).

**When a block is wrong after all.** It would do its harm at every start, so the
file is not trusted for longer than it works:

- The file says what became of the run that used it last (`Session` in
  `code_store_file.h`). It is marked as running before the first block is taken,
  and as good when the app ends in order or has run for three minutes. A crash
  marks it as bad, also later than that. If the last run did not end well, the
  next one starts another file; if two in a row did not, the next goes without,
  until one ends well. A game that crashes by itself therefore loses its file,
  and one that is killed in its first minutes too.
- While the game runs, the store's thread translates blocks of the file again,
  below normal priority, and compares: 200 per second while the game loads
  (0.3 % of one processor), then 1,000 (1.5 %) until all were looked at. One
  difference, and the file is not used any more: all threads discard their
  translations, the game goes on with fresh ones, and the next start makes
  another file. If one block in a thousand is wrong, that is found within
  seconds, and a single one among Pinball's 900,000 within 15 minutes. Shorter
  sessions find it by chance: each begins at a random place.

Each of these says so in one line of the log (`code cache: ...`).

**Several at once, damage, what is in the way.** One instance of an app has the
file, for itself; another one started meanwhile goes without. While it is open
no other program can change, cut or delete it. If something else has it open
(a virus scanner), the store waits up to a second, and goes without then; so it
does if the file or its folder cannot be made, read, written or emptied. Pages
that cannot be read (a disk that is gone) count as blocks that are not there. A
piece that was not written completely fails its checksum and is overwritten at
the next start. A file with another header is replaced.

**Threads.** Windows gives each new thread the next processor as its preferred
one. The store's thread is made with a processor of its own choice, which takes
no turn: the game's threads have the same processors as without the store.
(When it took one, the game's main thread moved to a processor whose core was
taken, and got 30 % of its time instead of 62 % on a busy machine.)

Tests: `direct/tests/code_store_file.cpp` (the format, every bit and every
length), `direct/tests/hle/test_code_store.py` (a guest program killed while it
writes, crashing, started several times at once, with damaged files, with wrong
blocks that have the right checksum, with fewer processor features, with each
kind of the translator's tables, as a copy of `axrb-direct.exe` that Windows puts
at another address, with files that others hold or that cannot be read any more,
with another library of the same name), `run.py --store` and
`jitfuzz stored-damage` in `direct/tests/jitfuzz`.

Limitations:

- A first start gains only what threads take from each other, and writes the
  file while the game loads.
- Code of the Java part of an app is not concerned: that is the JVM's.
- `compare.py` starts every run without the file, so it measures first starts.

### Code an app generates

A JavaScript engine, LuaJIT or Mono makes its code area writable before every
new function and executable again behind it. Every translation of the area was
discarded each time, in every thread. `direct/src/code_areas.cpp` keeps the
instruction words that translations of such an area were made from, compares
them with the memory when the area becomes executable again, and discards only
translations of words that changed. The comparison does not rely on the app's
cache flushes.

- On in the HLE runtime with Dynarmic. `AXRB_DIRECT_CODE_AREAS=0` discards
  everything at every change of the protection, as Digitalis and the other two
  runtimes do. The first area logs `the app generates code` once.
- Only for private memory without a file that is writable or executable, not
  both. An area that is mapped writable and executable needs the app's flushes
  and is discarded as a whole when its protection changes; so is everything
  that is unmapped, moved or mapped over.
- Up to 1024 pages with translated code are compared at one change; with more,
  the area is discarded as a whole. It keeps 4 KiB and a little for each such
  page, 34 MiB at most.
- While an area is not executable its old translations stay, so a program that
  runs code there, which crashes on Android, may see old code.

Tests: `code-areas` (`direct/tests/hle/code_areas_test.cpp`, the bookkeeping
with simulated translators) and `generated-code`
(`direct/tests/hle/generated_code_test.cpp`, ARM64 functions that are written,
patched and removed while other threads call them, against an interpreter; also
as `generated-code-off` and `generated-code-warm`).

### Translation ahead of execution (experimental, off)

`direct/src/jit_warm.cpp` (described for the ART path in `direct_mode.md`) can
run in the HLE runtime: translator threads compile blocks into the translators
of guest threads while those run. It is off unless asked for, and neither the
launcher nor the tools below ask for it.

- On: `axrb-direct --hle-jit-warm ...` or `AXRB_DIRECT_HLE_JIT_WARM=1`. The
  variable set to anything else turns it off even with the option;
  `AXRB_DIRECT_JIT_WARM=0` turns it off as well.
- What is compiled ahead: a block two threads of the same name (digits ignored)
  executed, for the others of that name; and the blocks recorded in earlier
  runs, in the order they were first needed.
- The profile is `<data>\jit-profiles\<package>-<fingerprint>.hle.axrbjit`
  (`.hle.digitalis.axrbjit` with Digitalis). The fingerprint is made of the
  names, sizes and CRC-32s of the APK's arm64 libraries, so another version of
  the game starts a new profile. If the libraries cannot be identified, a
  warning is logged and there is no profile, only the sharing between threads
  of one run.
- `AXRB_DIRECT_JIT_THREADS=<n>` sets the number of translator threads (default:
  one per four logical processors, at most three; below normal priority).
  Statistics are logged as `I/jit` every 30 seconds, or every
  `AXRB_DIRECT_JIT_REPORT=<seconds>`, then also per thread name.

Limitations:

- Only settled code is recorded or compiled ahead: file-backed mappings that are
  executable and no longer writable (the HLE loader keeps a library's code
  writable until it is relocated). Code a game generates or patches is
  translated when it runs, as without the option.
- A first run has no profile; only the sharing between threads applies.
- The translator threads use processor time of their own. It is part of
  `process_ms` below, not of `main_ms`.
- Its effect on the HLE runtime has not been measured. What it is meant to
  shorten are stalls while a game starts and loads; the comparisons below leave
  out the first measurement windows and so do not show that. Judge it from the
  `I/jit` lines (blocks translated while running and the milliseconds that
  took) and the first windows of `direct.log`, with and without the option, and
  check that the steady-state numbers do not get worse:
  `python direct/tools/hle/compare.py northstar --label warm --b-env AXRB_DIRECT_HLE_JIT_WARM=1 --skip 2`.
  Every run of a comparison starts from a copy of `out/hle/data/<game>`, so
  both sides see the profile that directory holds and no run adds to it.

## Measuring

Paths are relative to the repository. `python` stands for a Python 3.9 or
later (on Windows the `python.exe` on the path can be the Microsoft Store
placeholder, which runs nothing: use `py -3` then); `bench.sh` runs in Git
Bash and finds a Python itself. Results go to `out/hle`.

### The headless OpenXR runtime (`direct/tools/nullxr`)

A fixed headset and two controllers, Vulkan swapchains whose images nobody
shows. Games run their whole XR loop against it without SteamVR or a headset.
It is not a conformant runtime: it implements what Unity's and Unreal's Quest
plugins use.

```
cmake -S direct/tools/nullxr -B build/nullxr
cmake --build build/nullxr --config Release
ctest --test-dir build/nullxr -C Release
```

It needs the Vulkan headers that configuring `direct` puts into
`build/direct/vulkan-headers`. The test (`nullxr_test.cpp`: object lifetime,
swapchain image order, frame pacing, actions, and a pass over the real Vulkan
driver when there is one) runs against the library just built. A program uses
the runtime with `XR_RUNTIME_JSON=build/nullxr/Release/axrb_nullxr.json`.
Settings: `AXRB_NULLXR_HZ=<rate>` (pace of `xrWaitFrame`, default 90),
`AXRB_NULLXR_SIZE=<w>x<h>` (recommended eye image size, default 2064x2208),
`AXRB_NULLXR_HIDE=<name,...>` (extensions it does not list),
`AXRB_NULLXR_HANDS=1` (adds `XR_EXT_hand_tracking`, both hands pinching),
`AXRB_NULLXR_SEE_THROUGH=1` (adds the see-through blend mode),
`AXRB_NULLXR_PROBE=<x,y ...>` (logs the pixels of every layer at these places),
`AXRB_NULLXR_LOG=1` (notes on stderr, among them every haptic command).

`run_game.py` also sets `AXRB_XR_FREERUN=<hz>`. With it the HLE runtime paces
the frames itself and `xrWaitFrame`, `xrBeginFrame` and `xrEndFrame` do not
reach the OpenXR runtime, so `AXRB_NULLXR_HZ` paces nothing in those runs.
Frames are due on a grid of 1/hz, and a frame that is late waits one more
period. At 20000 Hz that is 50 microseconds, so that setting measures
throughput.

### Headless numbers and headset numbers

A headless run measures what the game and AXRB cost in CPU time per frame and
how many frames they could produce: the pose never changes, frames are not
submitted and nothing composites them. That suits the comparison of two builds,
where both sides must do the same work per frame and nothing else may set the
pace.

It does not say what a headset shows. There the PC's runtime paces
`xrWaitFrame` at the display's rate, frames are submitted and composited, and
the scene follows the head. An uncapped headless frame rate is not a frame
rate anyone will see, and a headless result does not replace a run in the
headset. `run_game.py GAME --real-xr` runs against the PC's active OpenXR
runtime (SteamVR) and shows the frames; `--hz` does not apply, and the frame
rate is the one that runtime allows, so read `main_ms` and `process_ms`.
`compare.py` cannot start such runs: ones made with `run_game.py --real-xr`
can be compared with `--a-runs` and `--b-runs`, and a headset run against a
headless one is refused.

### Seated Batman sessions in SteamVR

If Unity repeatedly reports an invalid transform for `TrackedHeadset/Camera`
and SteamVR reports a low headset height, check the physical floor calibration
first. For a seated session, `AXRB_XR_FLOOR_LIFT_M` raises the tracked height
in STAGE and LOCAL_FLOOR spaces. It leaves VIEW and LOCAL unchanged.
The offset stays fixed while you move. It defaults to zero and accepts positive
metres up to 1.6. A virtual offset also changes where the floor appears.
Stay seated and keep the physical play area clear.

For example, with a measured height of 0.71 m and a target of 1.61 m:

```powershell
py direct/tools/hle/run_game.py manta --real-xr --seconds 3600 --label seated --env AXRB_XR_FLOOR_LIFT_M=0.90
```

The runner rejects measurements with 100 or more invalid tracked-camera
transform messages. Frame submissions can continue through a black screen.

### One run: `run_game.py`

```
python direct/tools/hle/run_game.py northstar --check
python direct/tools/hle/run_game.py northstar --label try1 --seconds 80 --hz 20000
```

Games: `northstar`, `manta` (Batman: Arkham Shadow), `pinball` (Pinball FX VR),
read from `~/Downloads/AXRB-Emulatorless`. `--check` lists the files a run
needs (APK, OBB, runtime, framework, converter, companion library, null OpenXR
runtime, JDK 21) as `ok` or `MISSING` and exits 1 if one is missing.

The runtime logs one line per 5-second window: frames per second, CPU
milliseconds per frame of the process and of the guest threads, and the five
busiest threads with their calls into the runtime per frame. A run writes
`out/hle/runs/<game>-<label>/` (`direct.log`, `out.txt`, `err.txt`,
`command.txt`, `summary.json`) and prints a one-line JSON summary last: the
medians over the measured windows of `fps`, `main_ms` (the game's main thread),
`process_ms` and `guest_ms`.

The exit code is 0 only for a valid measurement. A run fails (`"ok": false`,
reasons in `"failures"`, exit code 1) when

- the game exited before the time was up,
- it produced no XR frames, or none in the last `--stall-seconds` (15),
- fewer than `--min-windows` (3) windows are left after `--skip` (2),
- one place in the guest logged an exception 1000 times or more (a guest
  exception loop).

The last one exists because a game whose scripts throw every frame keeps
rendering: its frame times look valid while they measure a broken scene.
Batman did that in single rounds of two comparisons, with about 6000 calls per
frame on its main thread where its other runs have about 950. `run_game.py`
reads `direct.log` as it grows and counts error lines that start with an
exception or error type (`E/Unity(4243): NullReferenceException: ...`) by type
and first stack frame. The failure names the two commonest places and the line
of the log where each first appears; `summary.json` has the total and the
three commonest places as `guest_exceptions` whenever anything was thrown.
Limits: only the first 512 distinct places are told apart (later ones are
counted in the total and never taken for one place); an exception the game
catches without logging, or logs in another form, is not seen; and fewer than
1000 from one place pass, whatever the length of the run. Runs made before
this check have no such field, and `compare.py --a-runs` does not read their
logs again.

Warnings do not fail a run but say what a number is worth: the main thread was
not among the five busiest in some windows (`main_ms` missing or from fewer
windows), a measured window is longer than 7.5 s (a stall), the frame rate
reached 97 % of `--hz` (it is capped: compare CPU time, not fps), or `AXRB_*`
settings were inherited from the environment (`--clean-env` drops them;
`--env K=V` sets one). `summary.json` also records the runtime's SHA-256, the
settings and the data directory.

Other options: `--profile` (`AXRB_DIRECT_PROFILE` into the run directory),
`--fresh-data`, `--data DIR`, `--exe PATH`.

### The three games: `bench.sh`

```
bash direct/tools/hle/bench.sh --check
bash direct/tools/hle/bench.sh LABEL
BENCH_GAMES="pinball:130" bash direct/tools/hle/bench.sh LABEL --skip 5
```

`--check` runs `run_game.py --check` for each game and exits 1 if anything is
missing; run it first. `bench.sh LABEL` runs North Star for 80 s, Batman for
110 s and Pinball for 130 s at `--hz 20000` and prints each summary line;
further options go to `run_game.py`. A failed game's line starts with
`FAILED(<code>)` and the script exits 1. `BENCH_GAMES` selects games and
seconds, `PY` the Python to use (exit code 2 if none works).

### Comparing two builds or settings: `compare.py`

Two single runs do not make a comparison: runs of the same build differ, and a
side that renders less looks faster. `compare.py` runs both sides in turn (A B,
B A, A B: `--rounds`, default 3), each run from its own copy of
`out/hle/data/<game>` and without inherited `AXRB_*` settings, and accepts the
result only if

- every run is a valid measurement (above),
- all runs have the same time, frame pacing, number of skipped windows and
  OpenXR runtime, and agree in `AXRB_XR_FREERUN`, `AXRB_NULLXR_HZ`,
  `AXRB_NULLXR_SIZE`, `AXRB_XR_SPACEWARP` and `XR_RUNTIME_JSON` (these cannot
  be given per side),
- at least `--min-windows` (6) windows are common to all runs after the skip;
  the same window numbers are compared on both sides,
- both sides did the same work per frame, checked for every pair of runs
  (round) and not for the rounds pooled, so one round in another scene cannot
  hide behind the others:
  - the main and render threads' calls into the runtime per frame agree within
    `--calls-tolerance` (10 %);
  - the game rendered into the same images. New runs set `AXRB_NULLXR_LOG=1`
    on both sides, and the null OpenXR runtime notes every swapchain it makes
    in `err.txt`. Format, size, samples, layers, images per swapchain and the
    number of swapchains must agree. The settings alone do not prove that: a
    game may choose another eye image size than the one recommended. New runs
    without these notes are invalid; for existing runs (`--a-runs`) it is a
    warning. The report lists the images per round as `xr_images`.

Otherwise it prints `INVALID: <reason>` and exits 1; the exit code is 0 for any
valid comparison, whichever side wins. Per metric it prints both medians, the
ratio B/A (the median over the rounds), a 95 % bootstrap interval and `noise`
(how far runs of one side differ). The verdict is `B better` or `B worse` only
if all rounds agree in direction, the interval excludes 1 and the change
exceeds the noise; otherwise it is `no clear difference`. Warnings: a capped
frame rate, windows with a stall, and both sides being the same runtime with
the same settings (that measures noise only, which checks the setup). The
report is `out/hle/compare/<game>-<label>/report.json`.

Skipped windows (5 s each): 2 for North Star and Batman, 5 for Pinball. The
default is 2, so Pinball needs `--skip 5`. If it then has fewer than 6 common
windows, raise `--seconds`.

A baseline, kept before changing anything (the runtime loads
`openxr_loader.dll` from beside it):

```
mkdir -p out/hle/exe/base
cp build/direct/Release/axrb-direct.exe build/direct/Release/openxr_loader.dll out/hle/exe/base/

# after the change and a rebuild: A is the baseline, B the new build
python direct/tools/hle/compare.py northstar --label change1 --a-exe out/hle/exe/base/axrb-direct.exe --b-exe build/direct/Release/axrb-direct.exe --skip 2
python direct/tools/hle/compare.py manta     --label change1 --a-exe out/hle/exe/base/axrb-direct.exe --b-exe build/direct/Release/axrb-direct.exe --skip 2
python direct/tools/hle/compare.py pinball   --label change1 --a-exe out/hle/exe/base/axrb-direct.exe --b-exe build/direct/Release/axrb-direct.exe --skip 5
```

A setting instead of a build (both sides the default
`build/direct/Release/axrb-direct.exe`):

```
python direct/tools/hle/compare.py northstar --label exits4 --b-env AXRB_DIRECT_BLOCK_EXITS=4 --skip 2
```

Runs that exist already, by label (the same number per side):

```
python direct/tools/hle/compare.py manta --label opt --a-runs base1,base2 --b-runs opt1,opt2 --skip 2
```

For runs made before `summary.json` recorded pacing and settings it warns that
those cannot be checked.

A speed claim in this document or in a commit message needs a valid comparison
behind it: the game, the metric and the report. `no clear difference` is a
result too, and a single round is reported as not confirmed.

`python -m unittest discover -s direct/tools/hle/tests -v` tests `run_game.py`,
`compare.py` and `bench.sh` without running a game.

### Other tools

- `AXRB_DIRECT_PROFILE=<file>` (`run_game.py --profile`): the sampling
  profiler takes 250 samples a second by default; `AXRB_DIRECT_PROFILE_HZ=<n>`
  sets 1 to 1000 (the system timer's resolution), and anything else gives the
  default. It used to sample as fast as a 1 ms sleep allowed. Each interval is
  moved by up to a quarter either way so that sampling cannot stay in step with
  the game's frames. A sample weighs the CPU time its thread used since that
  thread's previous sample, so the report is in milliseconds of CPU whatever
  the rate; a higher rate resolves more addresses and slows the game more. The
  report's second line gives the rate and what sampling cost (one recorded
  profile of Batman with `AXRB_DIRECT_PROFILE_JIT=1`: threads suspended for
  3.6 s in all over 30 s, most of it searching a translator for the sampled
  block). A profiled run is not a measurement: do not compare its frame times.
  Test: `profiler-support`.
- `direct/tools/hle/jit_analyze.py PROFILE.txt` (with `AXRB_DIRECT_PROFILE_JIT=1`):
  time by kind of host instruction and the hottest blocks, disassembled beside
  their guest code.
- `direct/tests/jitfuzz`: random A64 programs (integer, memory with faulting
  accesses, branches, calls, exclusives, FP, ASIMD, and class `lse`: LSE
  atomics, RCPC accesses, counter reads) run on the pinned upstream Dynarmic
  and on AXRB's tree; `run.py` reports programs whose final state differs. Run
  it after every change to the translator, in each mode
  (`--new-env FUZZ_TBI=0 --new-env FUZZ_CALLS=1 --new-env FUZZ_EXITS=4`).
  `--new-env FUZZ_FLAGS=1` omits dead flags and `--new-env FUZZ_LOOPS=1` turns
  exclusive loops into atomics, as the HLE runtime does, and `--new-env
  FUZZ_FALLBACKS=1` makes the memory fallbacks on demand; `--env FUZZ_ONLY=`
  takes a list of classes, of which `flags` and `lanes` (values that go through
  parts of vector registers) are for those paths, and `forms`, with `--new-env
  FUZZ_FORMS=1`, is for the instructions of `inline_slow_forms` (every mode of
  FPCR; it compares FPSR, too). `--orig-build DIR` and `--new-build DIR` name
  the two build folders.
  Upstream does not translate class `lse`: there, and wherever AXRB's tree
  leaves one to the interpreter, a model in `jitfuzz.cpp` executes them, so
  that class compares the translation with the model. A side that exits with 4
  ran a program it could not interrupt; the seed counts as failed.
- `build/jitfuzz-new/Release/jitfuzz.exe lse-stress [THREADS] [ITERATIONS]`
  (default 4 and 200000): the differential test runs one thread, so it cannot
  show a lost update. Here threads, each with its own translator, update the
  same memory with the translated atomics (an `ldadd` counter, a `cas`
  counter, a `swp` lock and a counter under it, `ldset`/`ldclr` bits,
  `ldumax`, `ldsmin`, `ldeor`); it prints each final value as `ok` or `WRONG`
  and exits 1 if an update was lost. Built against a Dynarmic without the
  atomics it says so and exits 0.
- The exclusive accesses between guest threads, same executable. `MODE` is
  `strict` (the default, as the HLE runtime), `strict-callbacks` (the monitor
  with every exclusive access through the memory callbacks) or `unsafe`;
  `FUZZ_EXCLUSIVE=<mode>` selects it for the random programs and `lse-stress`,
  whose results do not depend on it.
  - `jitfuzz.exe exclusive [MODE]`: two guest threads interleaved in a fixed
    order. One loads exclusively, the other does nothing, stores another value,
    or changes the value and restores it with exclusive pairs (ABA), and the
    first one's store must succeed, fail and fail. Must pass in `strict` and
    `strict-callbacks`; fails in `unsafe`, which is the point. The same ABA
    with plain stores is reported, not judged: no mode notices it. Also checks
    pairs at an address without memory (the callbacks) and a store without a
    load.
  - `jitfuzz.exe exclusive-stress [MODE] [THREADS] [ITERATIONS]`: a lock-free
    stack popped and pushed with exclusive pairs, as allocators do; fails if a
    node is lost or handed out twice.
  - `FUZZ_EXCLUSIVE_MIX=1` with `strict`, for the three above: every second
    guest thread goes through the callbacks and the others stay inline, on one
    monitor.
  - `jitfuzz.exe exclusive-asm [MODE] [BYTES]`: prints the host code of one
    exclusive pair.
  - `jitfuzz.exe exclusive-bench [MODE] [THREADS] [ITERATIONS]`: nanoseconds
    per `LDAXR`/`STLXR` increment, to compare the modes. A microbenchmark, not
    a frame-time figure.
- `jitfuzz.exe indirect-evict`: the two cases of the guest call stack that
  were wrong, alone (they are part of `jitfuzz.exe indirect` too), for each
  combination of per-site entries and guest call stack, with and without cycle
  counting. It prints `indirect-evict <mode> passed` or `FAILED` per
  combination.
  - A code cache sized so that it is emptied while 1500 nested guest calls
    (`BL` and `BLR`) are in progress, whose returns come afterwards: with no
    room beyond the emptying threshold (every compiled block empties it), 16
    KiB and 96 KiB, each with and without a second thread halting the
    translator every millisecond and asking for the code cache's use
  (`CodeCacheUsed`). Result, stack pointer, link register and
    final pc must be right, and the cache must have been emptied at least 12
    times in the three rounds. `FUZZ_STATS=1` prints how often it was emptied,
    `FUZZ_EVICT_CACHE=<bytes>` sets the cache's size.
  - `BR`, `BLR`, `RET` and a `RET` inside a call, each to ~0: each must end in
    the exception for no code with the pc at ~0, and the translator must run
    ordinary code afterwards.
- `jitfuzz.exe recycle [THREADS] [SEED]`: random threads of random programs,
  each run by a new translator and by one that earlier threads used, while the
  programs are replaced between and during the threads. Registers, flags,
  vectors and memory must be the same behind every program.
- `jitfuzz.exe flags-code`: blocks that leave their flags out. The code behind
  them changes so that the flags matter, and back, and is invalidated in three
  ways; and 8000 blocks with a common exit must not take longer each to
  translate than the first ones did.
- `direct/tools/hle/microbench.py RUNTIME [OTHER]`: what single operations
  cost (host calls, libc functions, locks, loops), in one runtime or in two in
  turn. It compiles `direct/tests/hle/hle_bench.cpp` with the NDK. Not
  frame-time figures.
- `AXRB_DIRECT_FUTEX_STATS=1`, `AXRB_DIRECT_CALL_STATS=1`: futex sleeps/wakes
  and host calls per frame in the frame-rate log line.

## Milestones

1. Loader + host libc/libm/libdl/liblog, threads; NDK-built guest tests pass.
2. HotSpot embedding, DEX conversion, framework build, JNI bridge; a
   NativeActivity test APK and Unity's Java startup run.
3. Vulkan and OpenXR host thunks; a game renders in SteamVR.
4. Audio, input, OVRPlatform, VrApi; launcher switches to the new runtime and
   stops requiring OVRPort; the ART path, binder, props and the GPU-share bridge
   are removed.
5. Translator work; performance comparison against the previous direct mode.
