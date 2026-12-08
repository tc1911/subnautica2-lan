#pragma once

#include <cstddef>
#include <string>

#include "log.h"

namespace sn2lan {

// Creates the extra console window at startup: it shows the live log and
// accepts the commands typed by the player.
void consoleStart();
bool consoleActive();

// Called on the console reader thread for every entered line.
void consoleSetCommandHandler(void (*handler)(const std::string&));

// Called by the logger for every line (no-op before consoleStart()).
void consoleMirror(LogLevel level, const char* message);

// Player facing printf: no file/line suffix, so the console stays readable.
void consolePrintf(const char* format, ...);

// Wipes the console window (the `clear` command).
void consoleClear();

}  // namespace sn2lan
