// crossplay.cpp - codxe Milestone B.1 (DRAFT v0)
//
// Goal: prove codxe on the 360 can make a plain-HTTP request to our self-hosted
// Xenia Web Services server. No XSession/XNet hooks yet - that's B.2.
//
// Test ladder:
//   B.1a  run under Xenia, SERVER_IP = "127.0.0.1"  -> watch docker log + xenia.log
//   B.1b  run on RGH,       SERVER_IP = "<PC LAN IP>" -> watch docker log
//
// DRAFT NOTES (expect to settle from the first build's errors):
//   - Requires linking xnet.lib and including <winsockx.h> (XDK Winsock).
//   - XNET_STARTUP_BYPASS_SECURITY is REQUIRED to reach a non-XNet host.
//   - The game may have already called XNetStartup; a second call can return
//     an "already started" error - treated as non-fatal below.
#include "pch.h"
#include "crossplay.h"
#include "components/events.h"

#include <winsockx.h> // XDK Winsock (socket/connect/send/recv, XNetStartup)

namespace iw3
{
namespace mp
{
namespace crossplay
{

// ---- EDIT THIS for the test target -----------------------------------------
#define CROSSPLAY_SERVER_IP   "127.0.0.1" // B.1a: Xenia same host. B.1b: PC LAN IP.
#define CROSSPLAY_SERVER_PORT 36000
#define CROSSPLAY_TEST_PATH   "/sessions"  // simple GET that always exists
// ----------------------------------------------------------------------------

static bool s_netReady = false;

static bool NetInit()
{
    if (s_netReady)
        return true;

    // Allow sockets to a plain (non-secure) host. Without BYPASS_SECURITY the
    // 360 silently refuses connect() to anything that isn't a secure XNet peer.
    XNetStartupParams xnsp;
    memset(&xnsp, 0, sizeof(xnsp));
    xnsp.cfgSizeOfStruct = sizeof(XNetStartupParams);
    xnsp.cfgFlags = XNET_STARTUP_BYPASS_SECURITY;
    int xr = XNetStartup(&xnsp); // may be non-zero if game already started XNet; ok
    DbgPrint("[CROSSPLAY] XNetStartup -> %d\n", xr);

    WSADATA wsd;
    int wr = WSAStartup(MAKEWORD(2, 2), &wsd);
    if (wr != 0)
    {
        DbgPrint("[CROSSPLAY] WSAStartup failed -> %d\n", wr);
        return false;
    }

    s_netReady = true;
    return true;
}

int HttpGet(const char *ip, unsigned short port, const char *path, char *resp, int respMax)
{
    if (!NetInit())
        return -1;

    SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (s == INVALID_SOCKET)
    {
        DbgPrint("[CROSSPLAY] socket() failed -> %d\n", WSAGetLastError());
        return -2;
    }

    // On the 360, data sockets to an insecure host must opt out of XNet crypto.
    // This per-socket flag pairs with BYPASS_SECURITY above.
    // (Constant may need confirming against the XDK headers - flagged.)
    BOOL insecure = TRUE;
    setsockopt(s, SOL_SOCKET, 0x5801 /* SO_BYPASS_SECURITY (XDK) */,
               (const char *)&insecure, sizeof(insecure));

    sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    addr.sin_addr.s_addr = inet_addr(ip); // numeric IP only (no DNS needed)

    if (connect(s, (sockaddr *)&addr, sizeof(addr)) != 0)
    {
        DbgPrint("[CROSSPLAY] connect(%s:%u) failed -> %d\n", ip, port, WSAGetLastError());
        closesocket(s);
        return -3;
    }

    char req[256];
    int n = _snprintf(req, sizeof(req),
                      "GET %s HTTP/1.0\r\nHost: %s:%u\r\nConnection: close\r\n\r\n",
                      path, ip, port);
    if (send(s, req, n, 0) < 0)
    {
        DbgPrint("[CROSSPLAY] send() failed -> %d\n", WSAGetLastError());
        closesocket(s);
        return -4;
    }

    int total = 0;
    for (;;)
    {
        int got = recv(s, resp + total, respMax - 1 - total, 0);
        if (got <= 0)
            break;
        total += got;
        if (total >= respMax - 1)
            break;
    }
    resp[total] = '\0';
    closesocket(s);

    DbgPrint("[CROSSPLAY] GET %s:%u%s -> %d bytes\n", ip, port, path, total);
    return total;
}

// One-shot trigger: fire the ping a couple seconds into the first in-game frame
// (XNet is reliably up by then). Guarded so it only runs once.
static void OnFrame()
{
    static int frames = 0;
    static bool fired = false;
    if (fired)
        return;
    if (++frames < 180) // ~3s at 60fps
        return;

    fired = true;
    static char resp[2048];
    int n = HttpGet(CROSSPLAY_SERVER_IP, CROSSPLAY_SERVER_PORT, CROSSPLAY_TEST_PATH, resp,
                    sizeof(resp));
    if (n > 0)
        DbgPrint("[CROSSPLAY] response head: %.120s\n", resp);
}

void Init()
{
    Events::OnCG_DrawActive([]() { OnFrame(); });
    DbgPrint("[CROSSPLAY] init (B.1 http ping armed)\n");
}

}
}
}
