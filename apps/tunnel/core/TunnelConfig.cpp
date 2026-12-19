/*
 * This file is part of Rooftree, under the GNU GPL, version 3 or later: see COPYING.
 */

#include "TunnelConfig.h"

#include "ConnectionLimiter.h"
#include "CryptoHash.h"
#include "CryptoRandom.h"
#include "Protocol.h"
#include "Util.h"

#include <boost/asio/ip/network_v4.hpp>
#include <boost/asio/ip/network_v6.hpp>

#include <charconv>
#include <set>

namespace Tunnel {
namespace {
using boost::asio::ip::address;

template <typename T>
Optional<T> ParseNumber(std::string_view text) {
  T value = 0;
  auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), value);
  if (error != std::errc() || end != text.data() + text.size() || text.empty())
    return {};
  return value;
}

Optional<uint16> ParsePort(std::string_view text) {
  Optional<uint16> port = ParseNumber<uint16>(text);
  return port && *port ? port : Optional<uint16>();
}

// The first bits of the address, the rest 0
address MaskAddress(address const& from, uint8 prefixLength) {
  if (from.is_v4())
    return boost::asio::ip::make_network_v4(from.to_v4(), prefixLength).canonical().address();
  return boost::asio::ip::make_network_v6(from.to_v6(), prefixLength).canonical().address();
}

// node[key] as T: def if it isn't there, an error if it isn't a T
template <typename T>
Rooftree::Result<T> Read(YAML::Node const& node, char const* key, T def) {
  YAML::Node value = node[key];
  if (!value || value.IsNull())
    return def;
  try {
    return value.as<T>();
  } catch (YAML::Exception const&) {
    return std::unexpected(std::string(key) + " is not valid");
  }
}

bool IsSha256(std::string_view hex) {
  Optional<std::vector<uint8>> bytes = Rooftree::FromHex(hex);
  return bytes && bytes->size() == 32;
}

Rooftree::Result<ClientAccount> ReadAccount(YAML::Node const& node) {
  ClientAccount account;
  auto name = Read<std::string>(node, "Name", "");
  auto hash = Read<std::string>(node, "TokenSha256", "");
  auto ports = Read<std::vector<std::string>>(node, "Ports", {});
  auto allowFrom = Read<std::vector<std::string>>(node, "AllowFrom", {});
  auto maxConnections = Read<uint32>(node, "MaxConnections", 256);
  auto maxRate = Read<uint64>(node, "MaxKBPerSecond", 0);
  if (!name)
    return std::unexpected(name.error());
  if (name->empty() || name->size() > MaxNameSize)
    return std::unexpected("Name is missing or longer than 64 bytes");
  if (!hash || !IsSha256(*hash))
    return std::unexpected("TokenSha256 is not 64 hex digits, make one with: tunnel_server token");
  if (!ports || ports->empty())
    return std::unexpected("Ports has to be a list of the ports it may open");
  if (!allowFrom)
    return std::unexpected(allowFrom.error());
  if (!maxConnections || !*maxConnections)
    return std::unexpected("MaxConnections is not valid");
  if (!maxRate)
    return std::unexpected(maxRate.error());

  for (std::string const& text : *ports) {
    auto range = ParsePortRange(text);
    if (!range)
      return std::unexpected(range.error());
    account.Ports.push_back(*range);
  }
  for (std::string const& text : *allowFrom) {
    auto range = AddressRange::Parse(text);
    if (!range)
      return std::unexpected(range.error());
    account.AllowFrom.push_back(*range);
  }
  account.Name = *name;
  account.TokenSha256 = *hash;
  account.MaxConnections = *maxConnections;
  account.MaxBytesPerSecond = *maxRate * 1024;
  return account;
}

Rooftree::Result<Forward> ReadForward(YAML::Node const& node) {
  auto name = Read<std::string>(node, "Name", "");
  auto port = Read<uint16>(node, "RemotePort", 0);
  auto target = Read<std::string>(node, "Target", "");
  if (!name || name->empty() || name->size() > MaxNameSize)
    return std::unexpected("Name is missing or longer than 64 bytes");
  if (!port || !*port)
    return std::unexpected("RemotePort is missing or not a port");
  if (!target)
    return std::unexpected(target.error());
  auto to = ParseTarget(*target);
  if (!to)
    return std::unexpected(to.error());
  return Forward{.Name = *name, .RemotePort = *port, .To = *to};
}

// Every element of the list at path, by read
template <typename T, typename ReadOne>
Rooftree::Result<std::vector<T>> ReadList(
    Config const& config,
    std::string const& path,
    ReadOne read) {
  YAML::Node list = config.GetNode(path);
  if (!list.IsDefined() || !list.IsSequence() || list.size() == 0)
    return std::unexpected(path + " has to be a list with at least one entry");
  std::vector<T> values;
  for (std::size_t i = 0; i < list.size(); ++i) {
    std::string where = path + "[" + std::to_string(i) + "]";
    if (!list[i].IsMap())
      return std::unexpected(where + " is not a mapping");
    Rooftree::Result<T> value = read(list[i]);
    if (!value)
      return std::unexpected(where + ": " + value.error());
    values.push_back(std::move(*value));
  }
  return values;
}

// The config's value at path: def if it isn't there, an error if it isn't a T
template <typename T>
Rooftree::Result<> ReadInto(Config const& config, char const* path, T& value) {
  YAML::Node node = config.GetNode(path);
  if (!node.IsDefined() || node.IsNull())
    return {};
  Optional<T> read = config.Get<T>(path);
  if (!read)
    return std::unexpected(std::string(path) + " is not valid");
  value = *read;
  return {};
}

Rooftree::Result<> CheckAddress(char const* path, std::string const& text) {
  boost::system::error_code error;
  boost::asio::ip::make_address(text, error);
  if (error)
    return std::unexpected(std::string(path) + " is not an IP address");
  return {};
}
}  // namespace

Rooftree::Result<PortRange> ParsePortRange(std::string_view text) {
  std::size_t dash = text.find('-');
  Optional<uint16> first = ParsePort(text.substr(0, dash));
  Optional<uint16> last = dash == text.npos ? first : ParsePort(text.substr(dash + 1));
  if (!first || !last || *first > *last)
    return std::unexpected("\"" + std::string(text) + "\" is not a port or a range of ports");
  return PortRange{*first, *last};
}

Rooftree::Result<AddressRange> AddressRange::Parse(std::string const& text) {
  auto wrong = [&] {
    return std::unexpected("\"" + text + "\" is not an address or a range like 10.0.0.0/8");
  };
  std::size_t slash = text.find('/');
  boost::system::error_code error;
  std::string written = text.substr(0, slash);
  address network = boost::asio::ip::make_address(written, error);
  // Windows takes "192.168.1" too, for 192.168.0.1
  if (error || (network.is_v4() && network.to_string() != written))
    return wrong();
  uint8 longest = network.is_v4() ? 32 : 128;
  Optional<uint8> prefixLength =
      slash == text.npos ? longest : ParseNumber<uint8>(std::string_view(text).substr(slash + 1));
  if (!prefixLength || *prefixLength > longest)
    return wrong();

  AddressRange range;
  range._network = MaskAddress(network, *prefixLength);
  range._prefixLength = *prefixLength;
  return range;
}

bool AddressRange::Contains(address const& from) const {
  address normal = Rooftree::Net::ConnectionLimiter::Normalize(from);
  return normal.is_v4() == _network.is_v4() && MaskAddress(normal, _prefixLength) == _network;
}

Rooftree::Result<Target> ParseTarget(std::string_view text) {
  std::size_t colon = text.rfind(':');
  Optional<uint16> port = colon == text.npos ? Optional<uint16>()
                                             : ParsePort(text.substr(colon + 1));
  std::string_view host = text.substr(0, port ? colon : 0);
  if (host.starts_with('[') && host.ends_with(']'))
    host = host.substr(1, host.size() - 2);
  else if (host.contains(':'))
    host = {};  // IPv6 without brackets: where does the port start?
  if (host.empty())
    return std::unexpected("\"" + std::string(text) + "\" is not a target like 127.0.0.1:22");
  return Target{std::string(host), *port};
}

Rooftree::Result<ServerSettings> ReadServerSettings(Config const& config) {
  ServerSettings settings;
  settings.CertificateFile = "tunnel-cert.pem";
  settings.PrivateKeyFile = "tunnel-key.pem";
  for (Rooftree::Result<> const& read :
       {ReadInto(config, "Tunnel.BindIP", settings.BindIp),
        ReadInto(config, "Tunnel.Port", settings.Port),
        ReadInto(config, "Tunnel.PublicBindIP", settings.PublicBindIp),
        ReadInto(config, "Tunnel.CertificateFile", settings.CertificateFile),
        ReadInto(config, "Tunnel.PrivateKeyFile", settings.PrivateKeyFile),
        CheckAddress("Tunnel.BindIP", settings.BindIp),
        CheckAddress("Tunnel.PublicBindIP", settings.PublicBindIp)}) {
    if (!read)
      return std::unexpected(read.error());
  }

  auto clients = ReadList<ClientAccount>(config, "Tunnel.Clients", ReadAccount);
  if (!clients)
    return std::unexpected(clients.error());
  std::set<std::string> names;
  for (ClientAccount const& client : *clients) {
    if (!names.insert(client.Name).second)
      return std::unexpected("Tunnel.Clients has \"" + client.Name + "\" twice");
  }
  settings.Clients = std::move(*clients);
  return settings;
}

Rooftree::Result<ClientSettings> ReadClientSettings(Config const& config) {
  ClientSettings settings;
  for (Rooftree::Result<> const& read :
       {ReadInto(config, "Tunnel.Server.Host", settings.Host),
        ReadInto(config, "Tunnel.Server.Port", settings.Port),
        ReadInto(config, "Tunnel.Server.Fingerprint", settings.Fingerprint),
        ReadInto(config, "Tunnel.Server.CaFile", settings.CaFile),
        ReadInto(config, "Tunnel.Name", settings.Name),
        ReadInto(config, "Tunnel.Token", settings.Token)}) {
    if (!read)
      return std::unexpected(read.error());
  }
  if (settings.Host.empty() || !settings.Port)
    return std::unexpected("Tunnel.Server needs a Host and a Port");
  if (settings.Name.empty() || settings.Token.empty())
    return std::unexpected("Tunnel.Name and Tunnel.Token have to be set, as on the server");
  if (!settings.Fingerprint.empty() && !IsSha256(settings.Fingerprint))
    return std::unexpected("Tunnel.Server.Fingerprint is not 64 hex digits");

  auto forwards = ReadList<Forward>(config, "Tunnel.Forwards", ReadForward);
  if (!forwards)
    return std::unexpected(forwards.error());
  std::set<uint16> ports;
  for (Forward const& forward : *forwards) {
    if (!ports.insert(forward.RemotePort).second) {
      return std::unexpected(
          "Tunnel.Forwards has RemotePort " + std::to_string(forward.RemotePort) + " twice");
    }
  }
  settings.Forwards = std::move(*forwards);
  return settings;
}

std::string MakeToken() {
  return Rooftree::ToHex(Rooftree::Crypto::GetRandomBytes<32>());
}

std::string HashToken(std::string_view token) {
  return Rooftree::ToHex(Rooftree::Crypto::SHA256::GetDigestOf(token));
}
}  // namespace Tunnel
