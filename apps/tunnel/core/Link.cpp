/*
 * This file is part of Rooftree, under the GNU GPL, version 3 or later: see COPYING.
 */

#include "Link.h"

#include <boost/asio/write.hpp>

#include <algorithm>
#include <vector>

#ifndef _WIN32
#include <netinet/tcp.h>
#endif

namespace Tunnel {
namespace {
// The peer is made to answer (Resets, Windows) no faster than it reads
constexpr std::size_t MaxControlSize = 4 * 1024 * 1024;
}  // namespace

Link::Link(
    Rooftree::Asio::IoContext& ioContext,
    TcpSocket&& socket,
    std::shared_ptr<boost::asio::ssl::context> tls,
    LinkSettings const& settings)
    : _ioContext(ioContext),
      _tls(std::move(tls)),
      _stream(std::move(socket), *_tls),
      _settings(settings),
      _writeEvent(ioContext),
      _watchTimer(ioContext),
      _lastRead(TimePoint::clock::now()) {
  SetTunnelOptions(_stream.next_layer());
#ifdef TCP_NOTSENT_LOWAT
  // What the kernel has taken can't be overtaken anymore: not more than it needs
  int unsent = 128 * 1024;
  setsockopt(
      _stream.next_layer().native_handle(), IPPROTO_TCP, TCP_NOTSENT_LOWAT, &unsent,
      sizeof(unsent));
#endif
}

void Link::Start(boost::asio::ssl::stream_base::handshake_type side) {
  WatchLoop(shared_from_this());
  ReadLoop(shared_from_this(), side);
}

void Link::Close(std::string const& reason) {
  if (_closed)
    return;
  _closed = true;

  std::shared_ptr<Link> self = shared_from_this();
  boost::system::error_code ignored;
  _stream.next_layer().close(ignored);
  _watchTimer.cancel();
  _writeEvent.Set();
  _waiting.clear();
  for (auto const& [id, relay] : std::exchange(_relays, {}))
    relay->Detach(true);
  OnClosed(reason);
}

void Link::CloseAfterSending(std::string reason) {
  _closeReason = std::move(reason);
  _writeEvent.Set();
}

void Link::Send(FrameType type, uint32 stream, std::string_view payload) {
  if (_closed)
    return;
  AppendFrame(_control, type, stream, payload);
  _writeEvent.Set();
}

void Link::SendWindow(uint32 stream, uint32 bytes) {
  std::string payload;
  AppendUInt32(payload, bytes);
  Send(FrameType::Window, stream, payload);
}

std::shared_ptr<Relay> Link::AddRelay(uint32 id, RelaySettings settings) {
  auto relay = std::make_shared<Relay>(_ioContext, *this, id, std::move(settings));
  _relays.emplace(id, relay);
  return relay;
}

void Link::QueueRelay(std::shared_ptr<Relay> const& relay) {
  if (_closed || std::ranges::find(_waiting, relay) != _waiting.end())
    return;
  _waiting.push_back(relay);
  _writeEvent.Set();
}

void Link::RemoveRelay(std::shared_ptr<Relay> relay, bool abort) {
  std::erase(_waiting, relay);
  _relays.erase(relay->GetId());
  relay->Detach(abort);
}

void Link::RemoveIfDone(std::shared_ptr<Relay> const& relay) {
  if (relay->IsDone())
    RemoveRelay(relay, false);
}

void Link::ResetRelay(std::shared_ptr<Relay> const& relay, std::string_view reason) {
  Send(FrameType::Reset, relay->GetId(), reason);
  RemoveRelay(relay, true);
}

void Link::FillBatch(std::string& batch) {
  batch.clear();
  std::swap(batch, _control);
  std::size_t end = batch.size() + BatchSize;
  while (batch.size() < end && !_waiting.empty()) {
    std::shared_ptr<Relay> relay = std::move(_waiting.front());
    _waiting.pop_front();
    relay->TakeFrame(batch);
    if (relay->HasFrames())
      _waiting.push_back(std::move(relay));
    else
      RemoveIfDone(relay);
  }
}

Rooftree::Detached Link::WriteLoop(std::shared_ptr<Link> self) {
  std::string batch;
  while (!self->_closed) {
    self->FillBatch(batch);
    if (batch.empty()) {
      if (!self->_closeReason.empty()) {
        // The peer reads what was sent, then this end, and closes: closing here, with something
        // unread, could take it away again
        boost::system::error_code ignored;
        self->_stream.next_layer().shutdown(boost::asio::socket_base::shutdown_send, ignored);
        co_return;
      }
      co_await self->_writeEvent.Wait();
      continue;
    }

    auto [error, bytes] =
        co_await Rooftree::Await<boost::system::error_code, std::size_t>([&](auto done) {
          boost::asio::async_write(self->_stream, boost::asio::buffer(batch), std::move(done));
        });
    if (error)
      self->Close(error.message());
  }
}

Rooftree::Detached Link::WatchLoop(std::shared_ptr<Link> self) {
  TimePoint loginDeadline = TimePoint::clock::now() + self->_settings.LoginTimeout;
  while (true) {
    self->_watchTimer.expires_after(
        self->_ready ? self->_settings.Heartbeat
                     : std::min(self->_settings.Heartbeat, self->_settings.LoginTimeout));
    co_await Rooftree::Await<boost::system::error_code>([&](auto done) {
      self->_watchTimer.async_wait(std::move(done));
    });
    if (self->_closed)
      co_return;

    TimePoint now = TimePoint::clock::now();
    if (!self->_closeReason.empty()) {
      self->Close(self->_closeReason);
      co_return;
    }
    if (!self->_ready) {
      if (now < loginDeadline)
        continue;
      self->Close("no login in time");
      co_return;
    }
    if (now - self->_lastRead > 3 * self->_settings.Heartbeat) {
      self->Close("nothing heard from the other side");
      co_return;
    }

    self->Send(FrameType::Ping, 0);
    std::vector<std::shared_ptr<Relay>> abandoned;
    for (auto const& [id, relay] : self->_relays) {
      if (relay->IsAbandoned(now, self->_settings.AbandonedTimeout))
        abandoned.push_back(relay);
    }
    for (std::shared_ptr<Relay> const& relay : abandoned)
      self->ResetRelay(relay, "abandoned");
    self->OnHeartbeat();
    if (self->_closed)
      co_return;
  }
}

Rooftree::Detached Link::ReadLoop(
    std::shared_ptr<Link> self,
    boost::asio::ssl::stream_base::handshake_type side) {
  auto [handshakeError] = co_await Rooftree::Await<boost::system::error_code>([&](auto done) {
    self->_stream.async_handshake(side, std::move(done));
  });
  if (self->_closed)
    co_return;
  if (handshakeError) {
    self->Close("TLS handshake: " + handshakeError.message());
    co_return;
  }
  if (Rooftree::Result<> result = self->OnHandshake(); !result) {
    self->Close(result.error());
    co_return;
  }
  WriteLoop(self);

  std::vector<char> buffer(4 * (FrameHeaderSize + MaxPayloadSize));
  std::size_t filled = 0;
  while (!self->_closed) {
    auto [error, bytes] =
        co_await Rooftree::Await<boost::system::error_code, std::size_t>([&](auto done) {
          self->_stream.async_read_some(
              boost::asio::buffer(buffer.data() + filled, buffer.size() - filled), std::move(done));
        });
    if (self->_closed)
      co_return;
    if (error) {
      self->Close(
          !self->_closeReason.empty() ? self->_closeReason : "connection lost: " + error.message());
      co_return;
    }

    self->_lastRead = TimePoint::clock::now();
    filled += bytes;
    std::string_view rest(buffer.data(), filled);
    Frame frame;
    ReadFrameResult read;
    while ((read = ReadFrame(rest, frame)) == ReadFrameResult::Complete) {
      // On the way out: what still comes doesn't matter
      if (!self->_closeReason.empty())
        continue;
      if (Rooftree::Result<> result = self->HandleFrame(frame); !result)
        self->Close(result.error());
      if (self->_closed)
        co_return;
    }
    if (read == ReadFrameResult::Invalid || self->_control.size() > MaxControlSize) {
      self->Close("protocol error");
      co_return;
    }
    std::ranges::copy(rest, buffer.begin());
    filled = rest.size();
  }
}

Rooftree::Result<> Link::HandleFrame(Frame const& frame) {
  switch (frame.Type) {
    case FrameType::Ping:
      return {};
    case FrameType::Data:
    case FrameType::End:
    case FrameType::Reset:
    case FrameType::Window:
      break;
    default:
      return OnFrame(frame);
  }

  auto found = _relays.find(frame.Stream);
  if (found == _relays.end())
    return {};
  std::shared_ptr<Relay> relay = found->second;
  if (frame.Type == FrameType::Data) {
    if (!relay->OnData(frame.Payload))
      return std::unexpected("protocol error: more data than the window allows");
  } else if (frame.Type == FrameType::End) {
    relay->OnEnd();
  } else if (frame.Type == FrameType::Reset) {
    RT_LOG_DEBUG("tunnel", "Connection {} reset: {}", frame.Stream, frame.Payload);
    RemoveRelay(std::move(relay), true);
  } else {
    std::string_view payload = frame.Payload;
    Optional<uint32> bytes = TakeUInt32(payload);
    if (!bytes || !relay->OnWindow(*bytes))
      return std::unexpected("protocol error: a wrong window");
  }
  return {};
}
}  // namespace Tunnel
