/*
 * This file is part of Rooftree, under the GNU GPL, version 3 or later: see COPYING.
 */

#include "SslContext.h"

#include "CryptoRandom.h"
#include "Util.h"

#include <openssl/err.h>
#include <openssl/evp.h>
#include <openssl/pem.h>
#include <openssl/ssl.h>
#include <openssl/x509.h>

#include <filesystem>
#include <fstream>

namespace Rooftree::Net {
namespace {
// TLS 1.2 suites of Mozilla's intermediate configuration without the DHE ones (they need DH
// parameters); TLS 1.3 has its own, all fine
constexpr char const* Tls12Ciphers =
    "ECDHE-ECDSA-AES128-GCM-SHA256:ECDHE-RSA-AES128-GCM-SHA256:"
    "ECDHE-ECDSA-AES256-GCM-SHA384:ECDHE-RSA-AES256-GCM-SHA384:"
    "ECDHE-ECDSA-CHACHA20-POLY1305:ECDHE-RSA-CHACHA20-POLY1305";

std::string LastOpenSslError() {
  unsigned long code = ERR_get_error();
  ERR_clear_error();
  if (!code)
    return {};

  char buffer[256];
  ERR_error_string_n(code, buffer, sizeof(buffer));
  return buffer;
}

template <auto Free>
struct Deleter {
  template <typename T>
  void operator()(T* object) const {
    Free(object);
  }
};

// What write puts into a memory BIO
template <typename Write>
std::string ToPem(Write write) {
  std::unique_ptr<BIO, Deleter<BIO_free_all>> out(BIO_new(BIO_s_mem()));
  if (!out || !write(out.get()))
    return {};
  char* data = nullptr;
  long size = BIO_get_mem_data(out.get(), &data);
  return {data, std::size_t(size)};
}

Result<> WriteNewFile(std::string const& file, std::string const& content, bool onlyOwner) {
  std::ofstream out(file, std::ios::binary | std::ios::trunc);
  // Before the content is in it
  std::error_code error;
  if (out && onlyOwner) {
    std::filesystem::permissions(
        file, std::filesystem::perms::owner_read | std::filesystem::perms::owner_write, error);
  }
  out << content;
  out.close();
  if (!out || error)
    return std::unexpected("can't write " + file);
  return {};
}
}  // namespace

Result<std::shared_ptr<boost::asio::ssl::context>> CreateServerSslContext(
    std::string const& certificateChainFile,
    std::string const& privateKeyFile) {
  auto context = std::make_shared<boost::asio::ssl::context>(boost::asio::ssl::context::tls_server);
  SSL_CTX* native = context->native_handle();
  // Nothing older than TLS 1.2: SSL 2 and 3, TLS 1.0 and 1.1 are out without naming them
  SSL_CTX_set_min_proto_version(native, TLS1_2_VERSION);
  context->set_options(
      boost::asio::ssl::context::default_workarounds | boost::asio::ssl::context::single_dh_use);
  if (!SSL_CTX_set_cipher_list(native, Tls12Ciphers)) {
    return std::unexpected("no usable cipher: " + LastOpenSslError());
  }

  boost::system::error_code ec;
  context->use_certificate_chain_file(certificateChainFile, ec);
  if (ec) {
    return std::unexpected(certificateChainFile + ": " + ec.message());
  }

  context->use_private_key_file(privateKeyFile, boost::asio::ssl::context::pem, ec);
  if (ec) {
    return std::unexpected(privateKeyFile + ": " + ec.message());
  }

  if (!SSL_CTX_check_private_key(native)) {
    ERR_clear_error();
    return std::unexpected(privateKeyFile + " is not the key of " + certificateChainFile);
  }

  return context;
}

Result<std::shared_ptr<boost::asio::ssl::context>> CreateClientSslContext(
    std::string const& caFile) {
  auto context = std::make_shared<boost::asio::ssl::context>(boost::asio::ssl::context::tls_client);
  SSL_CTX* native = context->native_handle();
  SSL_CTX_set_min_proto_version(native, TLS1_3_VERSION);

  boost::system::error_code error;
  if (!caFile.empty()) {
    context->load_verify_file(caFile, error);
    if (error)
      return std::unexpected(caFile + ": " + error.message());
    return context;
  }

#ifdef _WIN32
  // The certificates Windows trusts: OpenSSL's own directory is empty there
  if (!SSL_CTX_load_verify_store(native, "org.openssl.winstore://"))
    return std::unexpected("the system's certificates: " + LastOpenSslError());
#else
  context->set_default_verify_paths(error);
  if (error)
    return std::unexpected("the system's certificates: " + error.message());
#endif
  return context;
}

Result<> CreateSelfSignedCertificate(
    std::string const& certificateFile,
    std::string const& privateKeyFile,
    std::string const& commonName) {
  constexpr long Lifetime = 20L * 365 * 24 * 60 * 60;

  std::unique_ptr<EVP_PKEY, Deleter<EVP_PKEY_free>> key(EVP_EC_gen("P-256"));
  std::unique_ptr<X509, Deleter<X509_free>> certificate(X509_new());
  std::unique_ptr<X509_NAME, Deleter<X509_NAME_free>> name(X509_NAME_new());
  if (!key || !certificate || !name)
    return std::unexpected("can't make a key: " + LastOpenSslError());

  uint32 serial = 0;
  Crypto::GetRandomBytes(reinterpret_cast<uint8*>(&serial), sizeof(serial));
  bool made =
      X509_set_version(certificate.get(), X509_VERSION_3) &&
      ASN1_INTEGER_set_uint64(X509_get_serialNumber(certificate.get()), uint64(serial) + 1) &&
      X509_gmtime_adj(X509_getm_notBefore(certificate.get()), 0) &&
      X509_gmtime_adj(X509_getm_notAfter(certificate.get()), Lifetime) &&
      X509_set_pubkey(certificate.get(), key.get()) &&
      X509_NAME_add_entry_by_txt(
          name.get(), "CN", MBSTRING_UTF8,
          reinterpret_cast<unsigned char const*>(commonName.c_str()), -1, -1, 0) &&
      X509_set_subject_name(certificate.get(), name.get()) &&
      X509_set_issuer_name(certificate.get(), name.get()) &&
      X509_sign(certificate.get(), key.get(), EVP_sha256());
  if (!made)
    return std::unexpected("can't make a certificate: " + LastOpenSslError());

  std::string certificatePem =
      ToPem([&](BIO* out) { return PEM_write_bio_X509(out, certificate.get()); });
  std::string keyPem = ToPem([&](BIO* out) {
    return PEM_write_bio_PrivateKey(out, key.get(), nullptr, nullptr, 0, nullptr, nullptr);
  });
  if (certificatePem.empty() || keyPem.empty())
    return std::unexpected("can't write a certificate: " + LastOpenSslError());

  if (Result<> written = WriteNewFile(privateKeyFile, keyPem, true); !written)
    return written;
  return WriteNewFile(certificateFile, certificatePem, false);
}

std::string GetCertificateFingerprint(X509 const* certificate) {
  unsigned char digest[EVP_MAX_MD_SIZE];
  unsigned int size = 0;
  if (!certificate || !X509_digest(certificate, EVP_sha256(), digest, &size))
    return {};
  return ToHex({digest, size});
}

std::string GetCertificateFingerprint(boost::asio::ssl::context& context) {
  return GetCertificateFingerprint(SSL_CTX_get0_certificate(context.native_handle()));
}

std::string GetPeerCertificateFingerprint(SSL* connection) {
  return GetCertificateFingerprint(SSL_get0_peer_certificate(connection));
}
}  // namespace Rooftree::Net
