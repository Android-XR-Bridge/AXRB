#pragma once

namespace axrb {

// Logs host crashes (exception, symbolised host stack, guest state).
void install_crash_reporter();
// Puts the reporter back in front of a filter another component installed (the JVM), chaining to it.
void reinstall_crash_filter();

}  // namespace axrb
