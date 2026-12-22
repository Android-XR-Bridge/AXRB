#pragma once
// The end of an application session, asked for from inside (the window was
// closed, a time limit) or outside the process.

#include "platform/os.h"

namespace axrb {

// Ends the session like leaving the app on a device: the activity is paused,
// stopped and destroyed on its main thread (so the game can save), then the
// process exits. Forced after a grace period if the app does not finish.
// Asked for from outside with the event named in AXRB_DIRECT_STOP_EVENT on
// Windows, with SIGTERM, SIGINT or SIGHUP elsewhere.
void request_session_end(const char* why);
bool session_stop_requested();
// The event behind both, set once the session should end.
os::Event session_stop_event();
// Elsewhere than on Windows: takes the signals. Before any thread starts.
void session_watch_signals();

}  // namespace axrb
