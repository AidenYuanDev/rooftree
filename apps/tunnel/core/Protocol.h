/*
 * This file is part of Rooftree, under the GNU GPL, version 3 or later: see COPYING.
 *
 * What a tunnel's client and server say to each other inside their TLS connection: frames, little
 * endian.
 *
 *   type u8 | stream u32 | size u32 | payload (size bytes)
 *
 *   Auth          client -> server  version u8, length of the name u8, the name, the token
 *   AuthResult    server -> client  empty: welcome; else why not, the connection ends
 *   Listen        client -> server  stream: the forward's id; port u16, the forward's name
 *   ListenResult  server -> client  stream: the forward's id; empty: listening; else why not
 *   Connect       server -> client  stream: a new one; the forward's id u32, the visitor's address
 *   Data          both              bytes of the stream, at most its window (Relay.h)
 *   End           both              no more Data from this side, the other one may go on
 *   Reset         both              the stream is gone, at once and for both; why, for the log
 *   Window        both              u32: so many more bytes of Data may be sent
 *   Ping          both              nothing, so that the other side hears something
 *
 * Streams are opened by the server only, when a visitor connects to a public port. Frames for a
 * stream that isn't there (anymore) are ignored: they crossed its Reset.
 */

#pragma once

#include "Define.h"
#include "Optional.h"

#include <string>
#include <string_view>

namespace Tunnel {
constexpr uint8 ProtocolVersion = 1;
constexpr std::size_t FrameHeaderSize = 9;
// A frame is one turn of a stream: small, so that the others' turns come soon
constexpr std::size_t MaxPayloadSize = 16 * 1024;
// What a stream may send before the other side has passed it on: 80 Mbit/s at 100 ms
constexpr uint32 WindowSize = 1024 * 1024;
constexpr std::size_t MaxNameSize = 64;

enum class FrameType : uint8 {
  Auth         = 1,
  AuthResult   = 2,
  Listen       = 3,
  ListenResult = 4,
  Connect      = 5,
  Data         = 6,
  End          = 7,
  Reset        = 8,
  Window       = 9,
  Ping         = 10
};

struct Frame {
  FrameType Type = FrameType::Ping;
  uint32 Stream = 0;
  std::string_view Payload;
};

// The payload, cut to MaxPayloadSize
void AppendFrame(std::string& out, FrameType type, uint32 stream, std::string_view payload = {});

enum class ReadFrameResult { Complete, Incomplete, Invalid };
// The frame at the front of bytes, which it is taken from. Invalid: larger than one may be
ReadFrameResult ReadFrame(std::string_view& bytes, Frame& frame);

void AppendUInt16(std::string& out, uint16 value);
void AppendUInt32(std::string& out, uint32 value);
// Taken from the front of payload, nothing if it is too short
Optional<uint8> TakeUInt8(std::string_view& payload);
Optional<uint16> TakeUInt16(std::string_view& payload);
Optional<uint32> TakeUInt32(std::string_view& payload);

struct AuthRequest {
  uint8 Version = 0;
  std::string Name;
  std::string Token;
};
std::string MakeAuth(std::string_view name, std::string_view token);
Optional<AuthRequest> ReadAuth(std::string_view payload);
}  // namespace Tunnel
