/*
 * This file is part of Rooftree, under the GNU GPL, version 3 or later: see COPYING.
 */

#include "Protocol.h"

namespace Tunnel {
namespace {
template <typename T>
void Append(std::string& out, T value) {
  for (std::size_t i = 0; i < sizeof(T); ++i)
    out += char(uint8(value >> (8 * i)));
}

template <typename T>
Optional<T> Take(std::string_view& payload) {
  if (payload.size() < sizeof(T))
    return {};
  T value = 0;
  for (std::size_t i = 0; i < sizeof(T); ++i)
    value = T(value | (T(uint8(payload[i])) << (8 * i)));
  payload.remove_prefix(sizeof(T));
  return value;
}
}  // namespace

void AppendUInt16(std::string& out, uint16 value) {
  Append(out, value);
}

void AppendUInt32(std::string& out, uint32 value) {
  Append(out, value);
}

Optional<uint8> TakeUInt8(std::string_view& payload) {
  return Take<uint8>(payload);
}

Optional<uint16> TakeUInt16(std::string_view& payload) {
  return Take<uint16>(payload);
}

Optional<uint32> TakeUInt32(std::string_view& payload) {
  return Take<uint32>(payload);
}

void AppendFrame(std::string& out, FrameType type, uint32 stream, std::string_view payload) {
  payload = payload.substr(0, MaxPayloadSize);
  out += char(type);
  Append(out, stream);
  Append(out, uint32(payload.size()));
  out += payload;
}

ReadFrameResult ReadFrame(std::string_view& bytes, Frame& frame) {
  if (bytes.size() < FrameHeaderSize)
    return ReadFrameResult::Incomplete;

  std::string_view rest = bytes;
  frame.Type = FrameType(*Take<uint8>(rest));
  frame.Stream = *Take<uint32>(rest);
  uint32 size = *Take<uint32>(rest);
  if (size > MaxPayloadSize)
    return ReadFrameResult::Invalid;
  if (rest.size() < size)
    return ReadFrameResult::Incomplete;

  frame.Payload = rest.substr(0, size);
  bytes = rest.substr(size);
  return ReadFrameResult::Complete;
}

std::string MakeAuth(std::string_view name, std::string_view token) {
  name = name.substr(0, MaxNameSize);
  std::string payload;
  payload += char(ProtocolVersion);
  payload += char(name.size());
  payload += name;
  payload += token;
  return payload;
}

Optional<AuthRequest> ReadAuth(std::string_view payload) {
  Optional<uint8> version = TakeUInt8(payload);
  Optional<uint8> nameSize = TakeUInt8(payload);
  if (!version || !nameSize || *nameSize > payload.size())
    return {};
  return AuthRequest{
      .Version = *version,
      .Name = std::string(payload.substr(0, *nameSize)),
      .Token = std::string(payload.substr(*nameSize))};
}
}  // namespace Tunnel
