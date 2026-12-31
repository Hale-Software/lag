#pragma once

#include "lag_plugin.h"

struct Options {
    // for main.cpp
    std::string interfaceName, controllerName, logFile;
    double startTime = 0;  // seconds, first file only
    float volume = 1.0f;
    bool muted = false, startPaused = false, software = false;
    bool showHelp = false, showVersion = false, update = false;
    // for the interface plugin
    LaunchInfo launch;
};

// Throws std::runtime_error with a readable message if something is wrong.
Options parseOptions(int argc, char** argv);
std::string helpText();

// Prints to the terminal LAG was started from, or shows a message box without one.
void printText(const std::string& text);
