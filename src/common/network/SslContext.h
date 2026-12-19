/*
 * This file is part of Rooftree, under the GNU GPL, version 3 or later: see COPYING.
 *
 * TLS contexts, and certificates of our own.
 *
 * CreateServerSslContext is for a server facing browsers, from the PEM files certbot writes. TLS 1.2
 * and 1.3 only, forward secret AEAD ciphers (Mozilla's "intermediate"), so any browser of the last
 * years connects and nothing weaker is offered.
 *
 * A context is never changed once built: a renewed certificate is a new context, new connections
 * get it and the open ones keep theirs (each holds its shared_ptr).
 */

#pragma once

#include "Define.h"
#include "Result.h"

#include <boost/asio/ssl/context.hpp>

#include <memory>
#include <string>

namespace Rooftree::Net {
// certificateChainFile: the certificate followed by the intermediates (certbot's fullchain.pem).
// The error says why if a file can't be read or the key doesn't belong to the certificate
Result<std::shared_ptr<boost::asio::ssl::context>> CreateServerSslContext(
    std::string const& certificateChainFile,
    std::string const& privateKeyFile);

// For connecting to a server of ours: TLS 1.3 only. It trusts the certificates in caFile (PEM), or
// the system's if caFile is empty. What is checked (the peer, its name) is set per connection
Result<std::shared_ptr<boost::asio::ssl::context>> CreateClientSslContext(
    std::string const& caFile = {});

// A new P-256 key and a self-signed certificate for it, good for 20 years, as PEM files: for a
// server whose clients know the certificate's fingerprint. The key's file is for its owner only
Result<> CreateSelfSignedCertificate(
    std::string const& certificateFile,
    std::string const& privateKeyFile,
    std::string const& commonName);

// SHA-256 of the certificate, 64 upper case hex digits
std::string GetCertificateFingerprint(X509 const* certificate);
// Of the first certificate in a context (its own) or of the peer's, empty without one
std::string GetCertificateFingerprint(boost::asio::ssl::context& context);
std::string GetPeerCertificateFingerprint(SSL* connection);
}  // namespace Rooftree::Net
