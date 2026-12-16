// Words shown by both desktop apps. ASCII only. SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include "server.hpp"

#include <string>

namespace text
{

constexpr const char* kAppName = "PatternAgents Link Helper";
constexpr const char* kUrl = "https://www.halimbeere.com/patternagents/";
constexpr const char* kOpen = "Open PatternAgents";
constexpr const char* kQuit = "Quit Link Helper";
constexpr const char* kRunning = "The Link helper is running";
constexpr const char* kAlreadyRunning = "The Link helper is already running";
constexpr const char* kCannotStart = "The Link helper could not start";
constexpr const char* kNext =
  "Leave it running while you play. In PatternAgents, click \"Connect to Link helper\".";

inline std::string statusLine(Status status)
{
  return status.connected ? "Connected to PatternAgents" : "Waiting for PatternAgents";
}

inline std::string detailLine(Status status)
{
  if (!status.connected)
  {
    return "In PatternAgents, click \"Connect to Link helper\"";
  }
  if (status.peers == 0)
  {
    return "No other Link apps found yet (is Link on in Live?)";
  }
  return status.peers == 1 ? "1 other Link app found, such as Live"
                           : std::to_string(status.peers) + " other Link apps found, such as Live";
}

inline bool isPortTaken(const std::error_code& error)
{
  return error == std::errc::address_in_use || error == std::errc::permission_denied;
}

inline std::string portTaken(int port)
{
  return "Another program on this computer is using port " + std::to_string(port)
         + ", which the Link helper needs. It may be another copy of the Link helper."
           " Quit that program, or restart the computer, then open the Link helper again.";
}

} // namespace text
