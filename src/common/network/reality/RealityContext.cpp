/*
 * This file is part of Rooftree, under the GNU GPL, version 3 or later: see COPYING.
 */

#include "RealityContext.h"

#include <libreality.h>

#include <cstdlib>

namespace Rooftree::Net {
namespace {
// cgo's declarations know no const, the library only reads them
char* Text(std::string const& text) {
  return const_cast<char*>(text.c_str());
}

// What the library says is wrong
std::unexpected<std::string> TakeReason(char* reason) {
  std::string text = reason ? reason : "unknown";
  std::free(reason);
  return std::unexpected("REALITY: " + text);
}
}  // namespace

Result<std::shared_ptr<RealityContext const>> RealityContext::CreateServer(
    RealityServerSettings const& settings) {
  if (settings.ShortIds.empty())
    return std::unexpected("REALITY: no short ids");
  std::string shortIds;
  for (std::string const& id : settings.ShortIds)
    shortIds += id + ',';
  shortIds.pop_back();

  char* reason = nullptr;
  int handle = RealityServerNew(
      Text(settings.ServerName), Text(settings.PrivateKey), Text(shortIds), Text(settings.Target),
      &reason);
  if (handle < 0)
    return TakeReason(reason);
  return std::shared_ptr<RealityContext const>(new RealityContext(handle, true));
}

Result<std::shared_ptr<RealityContext const>> RealityContext::CreateClient(
    RealityClientSettings const& settings) {
  char* reason = nullptr;
  int handle = RealityClientNew(
      Text(settings.ServerName), Text(settings.PublicKey), Text(settings.ShortId), &reason);
  if (handle < 0)
    return TakeReason(reason);
  return std::shared_ptr<RealityContext const>(new RealityContext(handle, false));
}

RealityContext::~RealityContext() {
  RealityFree(_handle);
}

int RealityContext::StartHandshake(int tcpSocket) const {
  return _server ? RealityAccept(_handle, tcpSocket) : RealityConnect(_handle, tcpSocket);
}
}  // namespace Rooftree::Net
