#pragma once

namespace axrb {
// Whether sockets do what Linux does where Windows' sockets, or the runtime's
// own local ones, did something else. The HLE runtime sets it before it makes a
// socket (AXRB_DIRECT_LINUX_SOCKETS=0 does not, to compare). The ART-based mode
// keeps what it has always done.
inline bool linux_sockets = false;
}  // namespace axrb
