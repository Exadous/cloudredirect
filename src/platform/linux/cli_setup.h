#pragma once
// "cloud_redirect_cli setup": choose a cloud provider and sign in from a
// terminal, so a device without the desktop app can be set up over SSH.

#include <string>

namespace CliSetup {

// provider may be empty to ask for one, or "stats" to change only the playtime
// and achievement options. Returns the process exit code.
int Run(const std::string& provider);

} // namespace CliSetup
