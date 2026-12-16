// PatternAgents Link helper: exposes one Ableton Link session to one local browser tab.
// SPDX-License-Identifier: GPL-2.0-or-later
// Protocol and limits: ../README.md
#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <set>
#include <string>
#include <system_error>

struct Options
{
  uint16_t port = 20808;
  bool offline = false;
  bool notice = true; // Apps only: greet the user at launch.
  std::set<std::string> allowedOrigins;

  int exitStatus = -1; // 0 or more: print `message` and exit instead of running.
  std::string message;
};

Options parseOptions(int argc, const char* const* argv);

struct Status
{
  bool connected = false; // A browser tab is using the helper.
  size_t peers = 0; // Other Link apps. Only known while connected.
};

class Server
{
public:
  // `onStatus` runs on the thread that called run().
  Server(Options options, std::function<void(Status)> onStatus);
  ~Server();

  std::error_code listen();
  void run(); // Serves until stop(), SIGINT or SIGTERM.
  void stop(); // Safe from any thread.

private:
  struct Impl;
  std::unique_ptr<Impl> mImpl;
};
