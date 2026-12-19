/*
 * This file is part of Rooftree, under the GNU GPL, version 3 or later: see COPYING.
 *
 * What a side of REALITY knows, for RealityStream.h. REALITY is TLS 1.3 whose server needs no
 * certificate: a client with the server's public key and a short id proves it inside its
 * ClientHello and gets an encrypted connection, whoever else connects is handed to a real site (the
 * target) and sees that site, its certificate included.
 *
 * Keys are X25519 in base64url without padding, as `xray x25519` prints them; short ids are up to 8
 * bytes in hex. The target speaks TLS 1.3 and answers for ServerName.
 *
 * Only built with the CMake option REALITY. The protocol is Go (deps/reality), whose runtime with
 * its own threads starts with the program.
 */

#pragma once

#include "Result.h"

#include <memory>
#include <string>
#include <vector>

namespace Rooftree::Net {
struct RealityServerSettings {
  std::string ServerName;  // the site clients claim to visit
  std::string PrivateKey;
  std::vector<std::string> ShortIds;  // one per client or group of them, any of these is let in
  std::string Target;                 // host:port of the site
};

struct RealityClientSettings {
  std::string ServerName;
  std::string PublicKey;
  std::string ShortId;
};

// Never changed once made, any thread. Connections hold it until their handshake starts
class RealityContext {
 public:
  // The error says which setting is wrong. Whether the target answers shows with the first client
  static Result<std::shared_ptr<RealityContext const>> CreateServer(
      RealityServerSettings const& settings);
  static Result<std::shared_ptr<RealityContext const>> CreateClient(
      RealityClientSettings const& settings);

  RealityContext(RealityContext const&) = delete;
  RealityContext& operator=(RealityContext const&) = delete;
  ~RealityContext();

  // Starts the handshake on a connected TCP socket, which is no longer the caller's. The file
  // descriptor of a Unix socket with the plain text: one byte once the handshake is done, or its
  // end if it failed. Closing it ends the handshake. -1 if there is none
  int StartHandshake(int tcpSocket) const;

 private:
  RealityContext(int handle, bool server) : _handle(handle), _server(server) {}

  int _handle;
  bool _server;
};
}  // namespace Rooftree::Net
