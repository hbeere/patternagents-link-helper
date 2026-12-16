// Terminal version, also used by the tests. SPDX-License-Identifier: GPL-2.0-or-later
#include "server.hpp"

#include <cstdio>
#include <cstdlib>

int main(int argc, char* argv[])
{
  const Options options = parseOptions(argc, argv);
  if (options.exitStatus >= 0)
  {
    std::fputs(options.message.c_str(), options.exitStatus ? stderr : stdout);
    return options.exitStatus;
  }
  Server server(options, nullptr);
  if (server.listen())
  {
    return EXIT_FAILURE;
  }
  server.run();
  return EXIT_SUCCESS;
}
