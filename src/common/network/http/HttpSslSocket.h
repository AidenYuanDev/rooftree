/*
 * This file is part of Rooftree, under the GNU GPL, version 3 or later: see COPYING.
 */

#pragma once

#include "BaseHttpSocket.h"
#include "SslStream.h"

namespace Rooftree::Net::Http {
// HTTPS: the TLS handshake, then HTTP. sslContext has to outlive the socket
class SslSocket : public BaseSocket<SslStream<Impl::BoostBeastSocketWrapper>> {
 public:
  SslSocket(IoContextTcpSocket&& socket, boost::asio::ssl::context& sslContext)
      : BaseSocket(std::move(socket), sslContext) {}

  void Start() override {
    AcceptTls(*this, [](SslSocket& socket) { socket.StartHttp(); });
  }
};
}  // namespace Rooftree::Net::Http
