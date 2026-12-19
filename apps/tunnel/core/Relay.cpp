/*
 * This file is part of Rooftree, under the GNU GPL, version 3 or later: see COPYING.
 */

#include "Relay.h"

#include "Link.h"

#include <boost/asio/write.hpp>

#include <array>

#ifndef _WIN32
#include <netinet/tcp.h>
#endif

namespace Tunnel {
Relay::Relay(Rooftree::Asio::IoContext& ioContext, Link& link, uint32 id, RelaySettings settings)
    : _id(id),
      _link(&link),
      _settings(std::move(settings)),
      _socket(ioContext),
      _readEvent(ioContext),
      _readPause(ioContext),
      _writeEvent(ioContext),
      _writePause(ioContext),
      _lastActive(TimePoint::clock::now()) {
  ++_settings.Counters->Connections;
  ++_settings.Counters->Open;
}

Relay::~Relay() {
  --_settings.Counters->Open;
}

void Relay::Start(Socket&& socket) {
  _socket = std::move(socket);
  SetTunnelOptions(_socket);
  ReadLoop(shared_from_this());
  WriteLoop(shared_from_this());
}

bool Relay::OnData(std::string_view data) {
  if (_remoteEnd || data.size() > _receiveWindow)
    return false;
  _receiveWindow -= uint32(data.size());
  _lastActive = TimePoint::clock::now();
  // Small ones together, a string each would take many times their size
  if (!_incoming.empty() && _incoming.back().size() + data.size() <= MaxPayloadSize)
    _incoming.back() += data;
  else if (!data.empty())
    _incoming.emplace_back(data);
  _writeEvent.Set();
  return true;
}

void Relay::OnEnd() {
  _remoteEnd = true;
  _lastActive = TimePoint::clock::now();
  _writeEvent.Set();
}

bool Relay::OnWindow(uint32 bytes) {
  if (bytes > WindowSize - _sendWindow)
    return false;
  _sendWindow += bytes;
  _readEvent.Set();
  return true;
}

void Relay::TakeFrame(std::string& out) {
  if (!_outgoing.empty()) {
    std::size_t size = std::min(_outgoing.size(), MaxPayloadSize);
    AppendFrame(out, FrameType::Data, _id, std::string_view(_outgoing).substr(0, size));
    _outgoing.erase(0, size);
    _readEvent.Set();
  } else if (_localEnd && !_sentEnd) {
    AppendFrame(out, FrameType::End, _id);
    _sentEnd = true;
  }
}

void Relay::Detach(bool abort) {
  _link = nullptr;
  boost::system::error_code ignored;
  if (abort && _socket.is_open())
    _socket.set_option(boost::asio::socket_base::linger(true, 0), ignored);
  _socket.close(ignored);
  _incoming.clear();
  _readEvent.Set();
  _readPause.cancel();
  _writeEvent.Set();
  _writePause.cancel();
}

Rooftree::Detached Relay::ReadLoop(std::shared_ptr<Relay> self) {
  std::array<char, MaxPayloadSize> buffer;
  while (true) {
    while (self->_link && (self->_outgoing.size() >= MaxOutgoing || self->_sendWindow == 0))
      co_await self->_readEvent.Wait();
    if (!self->_link)
      co_return;

    // Never more than the window: what is read can be sent
    std::size_t size = std::min<std::size_t>(buffer.size(), self->_sendWindow);
    auto [error, bytes] =
        co_await Rooftree::Await<boost::system::error_code, std::size_t>([&](auto done) {
          self->_socket.async_read_some(boost::asio::buffer(buffer.data(), size), std::move(done));
        });
    if (!self->_link)
      co_return;
    self->_lastActive = TimePoint::clock::now();
    if (error == boost::asio::error::eof) {
      self->_localEnd = true;
      self->_link->QueueRelay(self);
      co_return;
    }
    if (error) {
      self->_link->ResetRelay(self, error.message());
      co_return;
    }

    if (self->_settings.ToLink) {
      auto wait = self->_settings.ToLink->Reserve(bytes, TimePoint::clock::now());
      if (wait > wait.zero()) {
        self->_readPause.expires_after(wait);
        co_await Rooftree::Await<boost::system::error_code>([&](auto done) {
          self->_readPause.async_wait(std::move(done));
        });
        if (!self->_link)
          co_return;
      }
    }

    self->_sendWindow -= uint32(bytes);
    self->_settings.Counters->BytesToLink += bytes;
    self->_outgoing.append(buffer.data(), bytes);
    self->_link->QueueRelay(self);
  }
}

Rooftree::Detached Relay::WriteLoop(std::shared_ptr<Relay> self) {
  std::string chunk;
  while (true) {
    while (self->_link && self->_incoming.empty() && !self->_remoteEnd)
      co_await self->_writeEvent.Wait();
    if (!self->_link)
      co_return;

    if (self->_incoming.empty()) {
      boost::system::error_code ignored;
      self->_socket.shutdown(boost::asio::socket_base::shutdown_send, ignored);
      self->_wroteEnd = true;
      self->_link->RemoveIfDone(self);
      co_return;
    }

    chunk.clear();
    while (!self->_incoming.empty() &&
           (chunk.empty() || chunk.size() + self->_incoming.front().size() <= MaxWrite)) {
      chunk += self->_incoming.front();
      self->_incoming.pop_front();
    }

    if (self->_settings.ToSocket) {
      auto wait = self->_settings.ToSocket->Reserve(chunk.size(), TimePoint::clock::now());
      if (wait > wait.zero()) {
        self->_writePause.expires_after(wait);
        co_await Rooftree::Await<boost::system::error_code>([&](auto done) {
          self->_writePause.async_wait(std::move(done));
        });
        if (!self->_link)
          co_return;
      }
    }

    auto [error, bytes] =
        co_await Rooftree::Await<boost::system::error_code, std::size_t>([&](auto done) {
          boost::asio::async_write(self->_socket, boost::asio::buffer(chunk), std::move(done));
        });
    if (!self->_link)
      co_return;
    if (error) {
      self->_link->ResetRelay(self, error.message());
      co_return;
    }

    self->_lastActive = TimePoint::clock::now();
    self->_settings.Counters->BytesToSocket += bytes;
    self->_written += uint32(bytes);
    // Not for every write, but long before the sender runs out
    if (self->_written >= WindowSize / 4 && !self->_remoteEnd) {
      self->_receiveWindow += self->_written;
      self->_link->SendWindow(self->_id, self->_written);
      self->_written = 0;
    }
  }
}

void SetTunnelOptions(Relay::Socket& socket) {
  boost::system::error_code ignored;
  socket.set_option(boost::asio::ip::tcp::no_delay(true), ignored);
  socket.set_option(boost::asio::socket_base::keep_alive(true), ignored);
  [[maybe_unused]] auto set = [&](int option, int value) {
    setsockopt(
        socket.native_handle(), IPPROTO_TCP, option, reinterpret_cast<char const*>(&value),
        sizeof(value));
  };
#ifdef TCP_KEEPIDLE
  set(TCP_KEEPIDLE, 60);
#endif
#ifdef TCP_KEEPINTVL
  set(TCP_KEEPINTVL, 15);
#endif
#ifdef TCP_KEEPCNT
  set(TCP_KEEPCNT, 4);
#endif
}
}  // namespace Tunnel
