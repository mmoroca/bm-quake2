//
// q2_net_circle.cpp
//
// Bare-metal IPv4 UDP + loopback networking backend for bm-quake2 over Circle's
// CNetSubSystem (Ethernet and Wi-Fi via CBcm4343Device + CWPASupplicant).
//
// Preserves Yamagi Quake II's local client<->server loopback ring buffer for
// single-player and local games, and opens Circle UDP sockets for LAN/Internet
// multiplayer (client ephemeral port + server port 27910, broadcast enabled for
// LAN discovery, and DNS hostname resolution via CDNSClient).
//
#include "q2_circle_bridge.h"

#include <circle/net/dnsclient.h>
#include <circle/net/in.h>
#include <circle/net/ipaddress.h>
#include <circle/net/netsubsystem.h>
#include <circle/net/sizes.h>
#include <circle/net/socket.h>
#include <circle/string.h>

#include <ctype.h>
#include <stdlib.h>
#include <string.h>

extern "C" {
#include "common/header/common.h"
}

namespace {

constexpr int MAX_LOOPBACK = 4;

struct TLoopMsg
{
	byte data[MAX_MSGLEN];
	int  datalen;
};

struct TLoopback
{
	TLoopMsg msgs[MAX_LOOPBACK];
	int      get;
	int      send;
};

static TLoopback s_Loopbacks[2];
static CSocket  *s_Sockets[2]       = { 0, 0 }; // [NS_CLIENT], [NS_SERVER]
static bool      s_WantMultiplayer  = false;
static bool      s_SocketsLogged    = false;
static uint64_t  s_LastPollUs       = 0ULL;

// Circle's CSocket::ReceiveFrom() expects a buffer of at least FRAME_BUFFER_SIZE
// (1600 bytes) whereas Quake II's MAX_MSGLEN is 1400 bytes. Stage incoming UDP
// datagrams here before validating length and copying into sizebuf_t.
static u8 s_RxStaging[FRAME_BUFFER_SIZE];

static inline uint16_t Swap16 (uint16_t v)
{
	return (uint16_t) ((v >> 8) | (v << 8));
}

static inline uint16_t HostToNet16 (uint16_t hostPort)
{
	return Swap16 (hostPort);
}

static inline uint16_t NetToHost16 (uint16_t netPort)
{
	return Swap16 (netPort);
}

static bool ParseNumericIPv4 (const char *s, byte out[4])
{
	if (s == 0 || s[0] == '\0')
	{
		return false;
	}
	unsigned octets[4] = { 0U, 0U, 0U, 0U };
	int idx = 0;
	const char *p = s;
	while (*p != '\0' && idx < 4)
	{
		if (*p < '0' || *p > '9')
		{
			return false;
		}
		unsigned val = 0U;
		while (*p >= '0' && *p <= '9')
		{
			val = val * 10U + (unsigned) (*p - '0');
			if (val > 255U)
			{
				return false;
			}
			++p;
		}
		octets[idx++] = val;
		if (idx < 4)
		{
			if (*p != '.')
			{
				return false;
			}
			++p;
		}
	}
	if (idx != 4 || *p != '\0')
	{
		return false;
	}
	for (int i = 0; i < 4; ++i)
	{
		out[i] = (byte) octets[i];
	}
	return true;
}

static CSocket *OpenUdpSocket (CNetSubSystem *pNet, u16 bindPort, const char *label)
{
	CSocket *pSock = new CSocket (pNet, IPPROTO_UDP);
	if (pSock == 0)
	{
		return 0;
	}

	// Enable UDP broadcast before Bind() so CSocket::Bind() propagates it to
	// CUDPConnection (required for Quake II LAN server discovery broadcasts).
	pSock->SetOptionBroadcast (TRUE);

	const int rc = pSock->Bind (bindPort);
	if (rc < 0)
	{
		Com_Printf ("NET_OpenIP: failed to bind %s UDP port %u (err %d)\n",
			label, (unsigned) bindPort, rc);
		delete pSock;
		return 0;
	}

	return pSock;
}

static void CloseUdpSockets (void)
{
	for (int i = 0; i < 2; ++i)
	{
		if (s_Sockets[i] != 0)
		{
			delete s_Sockets[i];
			s_Sockets[i] = 0;
		}
	}
	s_SocketsLogged = false;
}

static void EnsureSocketsOpen (void)
{
	if (!s_WantMultiplayer)
	{
		return;
	}

	cvar_t *noudp = Cvar_Get ("noudp", "0", CVAR_NOSET);
	if (noudp != 0 && noudp->value != 0.0f)
	{
		return;
	}

	CNetSubSystem *pNet = Q2Kernel_GetNet ();
	if (pNet == 0 || !pNet->IsRunning ())
	{
		return;
	}

	if (s_Sockets[NS_SERVER] == 0)
	{
		cvar_t *portVar = Cvar_Get ("port", va ("%i", PORT_SERVER), CVAR_NOSET);
		int portNum = (portVar != 0) ? (int) portVar->value : PORT_SERVER;
		if (portNum <= 0 || portNum > 65535)
		{
			portNum = PORT_SERVER;
		}
		s_Sockets[NS_SERVER] = OpenUdpSocket (pNet, (u16) portNum, "server");
	}

	if (s_Sockets[NS_CLIENT] == 0)
	{
		s_Sockets[NS_CLIENT] = OpenUdpSocket (pNet, 0U, "client");
	}

	if (!s_SocketsLogged && s_Sockets[NS_CLIENT] != 0 && s_Sockets[NS_SERVER] != 0)
	{
		CString ipStr;
		pNet->GetConfig ()->GetIPAddress ()->Format (&ipStr);
		Com_Printf ("UDP network ready (%s): %s (server port %u, client port %u)\n",
			Q2Kernel_IsNetWifi () ? "Wi-Fi" : "Ethernet",
			(const char *) ipStr,
			(unsigned) s_Sockets[NS_SERVER]->GetOwnPort (),
			(unsigned) s_Sockets[NS_CLIENT]->GetOwnPort ());
		s_SocketsLogged = true;
	}
}

static void Cmd_NetInfo_f (void)
{
	CNetSubSystem *pNet = Q2Kernel_GetNet ();
	if (pNet == 0)
	{
		Com_Printf ("Network: disabled\n");
		return;
	}

	const char *iface = Q2Kernel_IsNetWifi () ? "Wi-Fi" : "Ethernet";
	if (!pNet->IsRunning ())
	{
		Com_Printf ("Network: %s (waiting for link / DHCP...)\n", iface);
		return;
	}

	CNetConfig *cfg = pNet->GetConfig ();
	CString ipStr, maskStr, gwStr, dnsStr;
	cfg->GetIPAddress ()->Format (&ipStr);
	CIPAddress maskAddr (cfg->GetNetMask ());
	maskAddr.Format (&maskStr);
	cfg->GetDefaultGateway ()->Format (&gwStr);
	cfg->GetDNSServer ()->Format (&dnsStr);

	Com_Printf ("Network: %s (%s)\n", iface, cfg->IsDHCPUsed () ? "DHCP" : "static");
	Com_Printf ("  IP:      %s\n", (const char *) ipStr);
	Com_Printf ("  Netmask: %s\n", (const char *) maskStr);
	Com_Printf ("  Gateway: %s\n", (const char *) gwStr);
	Com_Printf ("  DNS:     %s\n", (const char *) dnsStr);
	Com_Printf ("  UDP:     client=%u server=%u (%s)\n",
		s_Sockets[NS_CLIENT] ? (unsigned) s_Sockets[NS_CLIENT]->GetOwnPort () : 0U,
		s_Sockets[NS_SERVER] ? (unsigned) s_Sockets[NS_SERVER]->GetOwnPort () : 0U,
		s_WantMultiplayer ? "multiplayer active" : "singleplayer/loopback");
}

static qboolean GetLoopPacket (netsrc_t sock, netadr_t *net_from, sizebuf_t *net_message)
{
	TLoopback *loop = &s_Loopbacks[sock];

	if (loop->send - loop->get > MAX_LOOPBACK)
	{
		loop->get = loop->send - MAX_LOOPBACK;
	}

	if (loop->get >= loop->send)
	{
		return false;
	}

	const int idx = loop->get & (MAX_LOOPBACK - 1);
	loop->get++;

	memcpy (net_message->data, loop->msgs[idx].data, (size_t) loop->msgs[idx].datalen);
	net_message->cursize = loop->msgs[idx].datalen;

	memset (net_from, 0, sizeof (*net_from));
	net_from->type = NA_LOOPBACK;

	return true;
}

static void SendLoopPacket (netsrc_t sock, int length, void *data)
{
	TLoopback *loop = &s_Loopbacks[((int) sock) ^ 1];
	const int idx = loop->send & (MAX_LOOPBACK - 1);
	loop->send++;

	memcpy (loop->msgs[idx].data, data, (size_t) length);
	loop->msgs[idx].datalen = length;
}

} // namespace

extern "C" void NET_Init (void)
{
	memset (s_Loopbacks, 0, sizeof (s_Loopbacks));
	s_WantMultiplayer = false;
	s_SocketsLogged   = false;
	Cmd_AddCommand ("netinfo", Cmd_NetInfo_f);
}

extern "C" void NET_Shutdown (void)
{
	s_WantMultiplayer = false;
	CloseUdpSockets ();
	memset (s_Loopbacks, 0, sizeof (s_Loopbacks));
}

extern "C" void NET_Config (qboolean multiplayer)
{
	if (!multiplayer)
	{
		s_WantMultiplayer = false;
		CloseUdpSockets ();
	}
	else
	{
		s_WantMultiplayer = true;
		Q2Kernel_PollNet ();
		EnsureSocketsOpen ();
	}
}

extern "C" qboolean NET_CompareAdr (netadr_t a, netadr_t b)
{
	if (a.type != b.type)
	{
		return false;
	}

	if (a.type == NA_LOOPBACK)
	{
		return true;
	}

	if (a.type == NA_IP)
	{
		return (a.ip[0] == b.ip[0] && a.ip[1] == b.ip[1] &&
			a.ip[2] == b.ip[2] && a.ip[3] == b.ip[3] &&
			a.port == b.port) ? true : false;
	}

	return false;
}

extern "C" qboolean NET_CompareBaseAdr (netadr_t a, netadr_t b)
{
	if (a.type != b.type)
	{
		return false;
	}

	if (a.type == NA_LOOPBACK)
	{
		return true;
	}

	if (a.type == NA_IP)
	{
		return (a.ip[0] == b.ip[0] && a.ip[1] == b.ip[1] &&
			a.ip[2] == b.ip[2] && a.ip[3] == b.ip[3]) ? true : false;
	}

	return false;
}

extern "C" qboolean NET_IsLocalAddress (netadr_t adr)
{
	return (adr.type == NA_LOOPBACK) ? true : false;
}

extern "C" char *NET_AdrToString (netadr_t a)
{
	static char s[64];

	switch (a.type)
	{
	case NA_LOOPBACK:
		Com_sprintf (s, sizeof (s), "loopback");
		break;

	case NA_IP:
		Com_sprintf (s, sizeof (s), "%u.%u.%u.%u:%u",
			(unsigned) a.ip[0], (unsigned) a.ip[1],
			(unsigned) a.ip[2], (unsigned) a.ip[3],
			(unsigned) NetToHost16 (a.port));
		break;

	case NA_BROADCAST:
		Com_sprintf (s, sizeof (s), "255.255.255.255:%u",
			(unsigned) NetToHost16 (a.port));
		break;

	default:
		Com_sprintf (s, sizeof (s), "invalid");
		break;
	}

	return s;
}

extern "C" qboolean NET_StringToAdr (const char *s, netadr_t *a)
{
	if (s == 0 || a == 0)
	{
		return false;
	}

	memset (a, 0, sizeof (*a));

	if (strcmp (s, "localhost") == 0 || strcmp (s, "loopback") == 0)
	{
		a->type = NA_LOOPBACK;
		return true;
	}

	char copy[128];
	Q_strlcpy (copy, s, sizeof (copy));

	char *host = copy;
	char *portStr = 0;

	if (*host == '[')
	{
		++host;
		char *closeBracket = strchr (host, ']');
		if (closeBracket == 0)
		{
			return false;
		}
		*closeBracket = '\0';
		if (closeBracket[1] == ':')
		{
			portStr = closeBracket + 2;
		}
	}
	else
	{
		char *colon = strchr (host, ':');
		if (colon != 0)
		{
			*colon = '\0';
			portStr = colon + 1;
		}
	}

	uint16_t hostPort = 0U;
	if (portStr != 0 && portStr[0] != '\0')
	{
		const long parsed = strtol (portStr, 0, 10);
		if (parsed > 0L && parsed <= 65535L)
		{
			hostPort = (uint16_t) parsed;
		}
	}

	byte ipv4[4];
	if (ParseNumericIPv4 (host, ipv4))
	{
		if (ipv4[0] == 255U && ipv4[1] == 255U && ipv4[2] == 255U && ipv4[3] == 255U)
		{
			a->type = NA_BROADCAST;
		}
		else
		{
			a->type = NA_IP;
		}
		memcpy (a->ip, ipv4, 4U);
		a->port = HostToNet16 (hostPort);
		return true;
	}

	// Hostname resolution via Circle's CDNSClient
	CNetSubSystem *pNet = Q2Kernel_GetNet ();
	if (pNet == 0 || !pNet->IsRunning ())
	{
		Com_Printf ("NET_StringToAdr: network not ready for DNS lookup of '%s'\n", host);
		return false;
	}

	CDNSClient dns (pNet);
	CIPAddress resolved;
	if (!dns.Resolve (host, &resolved) || !resolved.IsSet () || resolved.IsNull ())
	{
		Com_Printf ("NET_StringToAdr: could not resolve '%s'\n", host);
		return false;
	}

	a->type = NA_IP;
	resolved.CopyTo (a->ip);
	a->port = HostToNet16 (hostPort);
	return true;
}

extern "C" qboolean NET_GetPacket (netsrc_t sock, netadr_t *net_from, sizebuf_t *net_message)
{
	if ((int) sock < 0 || (int) sock > 1)
	{
		return false;
	}

	if (GetLoopPacket (sock, net_from, net_message))
	{
		return true;
	}

	if (!s_WantMultiplayer)
	{
		return false;
	}

	EnsureSocketsOpen ();

	CSocket *pSock = s_Sockets[sock];
	if (pSock == 0)
	{
		const uint64_t nowUs = Q2Kernel_GetMicros ();
		if (nowUs - s_LastPollUs >= 1500ULL)
		{
			s_LastPollUs = nowUs;
			Q2Kernel_PollNet ();
			EnsureSocketsOpen ();
			pSock = s_Sockets[sock];
		}
		if (pSock == 0)
		{
			return false;
		}
	}

	CIPAddress fromIP;
	u16 fromPort = 0U;
	int n = pSock->ReceiveFrom (s_RxStaging, sizeof (s_RxStaging),
				    MSG_DONTWAIT, &fromIP, &fromPort);
	if (n <= 0)
	{
		// Bounded cooperative drain: Circle's Wi-Fi driver (p9proc.cpp) yields
		// inside every qlock()/qunlock(), requiring ~18+ Yield() round-trips for
		// wifireader (rproc) + CNetTask to complete an SDIO RX + credit update.
		const uint64_t nowUs = Q2Kernel_GetMicros ();
		if (nowUs - s_LastPollUs >= 1000ULL)
		{
			s_LastPollUs = nowUs;
			const unsigned maxYields = Q2Kernel_IsNetWifi () ? 24U : 2U;
			for (unsigned i = 0U; i < maxYields; ++i)
			{
				Q2Kernel_PollNetBudget (1U, 0U);
				n = pSock->ReceiveFrom (s_RxStaging, sizeof (s_RxStaging),
							MSG_DONTWAIT, &fromIP, &fromPort);
				if (n > 0)
				{
					break;
				}
				if ((Q2Kernel_GetMicros () - nowUs) >= 500ULL)
				{
					break;
				}
			}
		}
	}
	if (n <= 0)
	{
		return false;
	}

	if (n >= net_message->maxsize)
	{
		Com_Printf ("NET_GetPacket: oversize UDP packet (%d bytes)\n", n);
		return false;
	}

	memcpy (net_message->data, s_RxStaging, (size_t) n);
	net_message->cursize = n;

	memset (net_from, 0, sizeof (*net_from));
	net_from->type = NA_IP;
	fromIP.CopyTo (net_from->ip);
	net_from->port = HostToNet16 (fromPort);

	return true;
}

extern "C" void NET_SendPacket (netsrc_t sock, int length, void *data, netadr_t to)
{
	if ((int) sock < 0 || (int) sock > 1 || data == 0)
	{
		return;
	}

	if (length <= 0 || length > MAX_MSGLEN)
	{
		return;
	}

	if (to.type == NA_LOOPBACK)
	{
		SendLoopPacket (sock, length, data);
		return;
	}

	if (to.type != NA_IP && to.type != NA_BROADCAST)
	{
		return;
	}

	EnsureSocketsOpen ();

	CSocket *pSock = s_Sockets[sock];
	if (pSock == 0)
	{
		return;
	}

	const u16 hostPort = NetToHost16 (to.port);
	if (hostPort == 0U)
	{
		return;
	}

	CIPAddress dstIP;
	if (to.type == NA_BROADCAST)
	{
		dstIP.SetBroadcast ();
	}
	else
	{
		dstIP.Set (to.ip);
	}

	const int rc = pSock->SendTo (data, (unsigned) length, MSG_DONTWAIT, dstIP, hostPort);
	if (rc < 0)
	{
		static uint64_t s_LastErrLogUs = 0ULL;
		const uint64_t nowUs = Q2Kernel_GetMicros ();
		if (nowUs - s_LastErrLogUs >= 2000000ULL)
		{
			s_LastErrLogUs = nowUs;
			Com_Printf ("NET_SendPacket: SendTo(%s) failed (err %d)\n",
				NET_AdrToString (to), rc);
		}
	}
	else
	{
		// Flush m_TxQueue through CNetTask + Wi-Fi txstart/SDIO immediately
		// so server snapshots and client ACKs never sit waiting for next frame.
		Q2Kernel_PollNetBudget (Q2Kernel_IsNetWifi () ? 12U : 2U, 500U);
	}
}

extern "C" void NET_Sleep (int msec)
{
	extern cvar_t *dedicated;

	// Match upstream Yamagi Quake II (unix/network.c & windows/network.c):
	// non-dedicated clients must never sleep between 10 Hz server ticks.
	if (!dedicated || !dedicated->value)
	{
		return;
	}

	if (msec > 0)
	{
		Q2Kernel_SleepMicros ((uint32_t) msec * 1000U);
	}
}
