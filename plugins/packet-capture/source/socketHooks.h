#pragma once

#include "configuration.h"

// Hooks the socket calls of ws2_32.dll and wsock32.dll (connect, send, recv, sendto, recvfrom, closesocket, and
// ws2_32's WSASendTo and WSARecvFrom; wsock32's recv and recvfrom do not go through ws2_32's on current Windows) and
// traces every socket the game uses: TCP divided into messages by the game's framing (messageFraming.h), UDP by the
// game's datagram handler (datagramFraming.h), per local and remote endpoint, and both into the capture file when
// it is on. Each call is traced once, however the two DLLs chain. Both DLLs must be loaded.
void installSocketHooks(const Configuration& configuration);

// Logs the sockets still open when the process exits.
void writeOpenSockets();
