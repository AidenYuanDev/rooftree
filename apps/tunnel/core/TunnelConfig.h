/*
 * This file is part of Rooftree, under the GNU GPL, version 3 or later: see COPYING.
 *
 * The settings of both programs, read from the Tunnel section of their config (tunnel_server.yaml,
 * tunnel_client.yaml). Anything missing or wrong is an error that names it: a tunnel that came up
 * with less protection than was written down would be worse than none.
 */

#pragma once

#include "Config.h"
#include "Define.h"
#include "Link.h"
#include "Result.h"

#include <boost/asio/ip/address.hpp>

#include <string>
#include <string_view>
#include <vector>

namespace Tunnel {
// "2222" or "8080-8090"
struct PortRange {
  uint16 First = 0;
  uint16 Last = 0;

  bool Contains(uint16 port) const { return port >= First && port <= Last; }
};
Rooftree::Result<PortRange> ParsePortRange(std::string_view text);

// "203.0.113.7", "10.0.0.0/8", "2001:db8::/32"
class AddressRange {
 public:
  static Rooftree::Result<AddressRange> Parse(std::string const& text);

  // An IPv4 address mapped into IPv6 is the IPv4 one
  bool Contains(boost::asio::ip::address const& address) const;

 private:
  boost::asio::ip::address _network;
  uint8 _prefixLength = 0;
};

// "127.0.0.1:22", "nas.lan:80", "[::1]:22"
struct Target {
  std::string Host;
  uint16 Port = 0;
};
Rooftree::Result<Target> ParseTarget(std::string_view text);

struct ClientAccount {
  std::string Name;
  std::string TokenSha256;  // 64 hex digits
  std::vector<PortRange> Ports;
  // Who may connect to the ports, empty: anyone
  std::vector<AddressRange> AllowFrom;
  uint32 MaxConnections = 0;
  uint64 MaxBytesPerSecond = 0;  // each way, 0: no limit
};

struct ServerSettings {
  std::string BindIp = "0.0.0.0";
  uint16 Port = 7000;
  std::string PublicBindIp = "0.0.0.0";
  std::string CertificateFile;
  std::string PrivateKeyFile;
  std::vector<ClientAccount> Clients;
  LinkSettings Link;
};
Rooftree::Result<ServerSettings> ReadServerSettings(Config const& config);

struct Forward {
  std::string Name;
  uint16 RemotePort = 0;
  Target To;
};

struct ClientSettings {
  std::string Host;
  uint16 Port = 7000;
  std::string Fingerprint;  // of the server's certificate, empty: checked as a browser does
  std::string CaFile;
  std::string Name;
  std::string Token;
  std::vector<Forward> Forwards;
  Milliseconds ConnectTimeout = 10s;
  Milliseconds MinRetryDelay = 1s;
  Milliseconds MaxRetryDelay = 30s;
  LinkSettings Link;
};
Rooftree::Result<ClientSettings> ReadClientSettings(Config const& config);

// A new token, and what the server keeps of one
std::string MakeToken();
std::string HashToken(std::string_view token);
}  // namespace Tunnel
