// crossplay.h - codxe Milestone B.1: minimal plain-HTTP client to the
// Xenia Web Services matchmaking server. No hooks yet - this just proves
// codxe on the 360 can reach our server (visible in the server log + Xenia log).
#pragma once

namespace iw3
{
namespace mp
{
namespace crossplay
{
// Call once from the plugin ctor. Wires a one-shot HTTP ping on first in-game frame.
void Init();

// Blocking plain-HTTP GET. ip like "127.0.0.1". Fills resp (NUL-terminated).
// Returns bytes received (>0 ok), or a negative error code.
int HttpGet(const char *ip, unsigned short port, const char *path, char *resp, int respMax);
}
}
}
