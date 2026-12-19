/*
 * A certificate for the TLS servers of the tests, made on the spot.
 */

#pragma once

#include <openssl/pem.h>
#include <openssl/x509.h>
#include <openssl/x509v3.h>

#include <cstdio>
#include <filesystem>
#include <random>
#include <string>

namespace NetworkTest {
// A self-signed certificate for localhost and its key, as PEM files in a fresh temp directory
struct TestCertificate {
  std::filesystem::path Directory;
  std::string CertificateFile;
  std::string KeyFile;

  TestCertificate() {
    std::random_device random;
    Directory = std::filesystem::temp_directory_path() /
                ("rooftree-tls-" + std::to_string(random()));
    std::filesystem::create_directories(Directory);
    CertificateFile = (Directory / "fullchain.pem").string();
    KeyFile = (Directory / "privkey.pem").string();
    Renew();
  }

  ~TestCertificate() {
    std::error_code error;
    std::filesystem::remove_all(Directory, error);
  }

  // A new key and certificate in the same files
  void Renew() const {
    EVP_PKEY* key = EVP_EC_gen("P-256");
    X509* certificate = X509_new();
    X509_set_version(certificate, 2);
    ASN1_INTEGER_set(X509_get_serialNumber(certificate), std::random_device()() & 0x7FFFFFFF);
    X509_gmtime_adj(X509_getm_notBefore(certificate), 0);
    X509_gmtime_adj(X509_getm_notAfter(certificate), 3600);
    X509_set_pubkey(certificate, key);
    // A name of its own: OpenSSL 4 hands out the certificate's as const
    X509_NAME* name = X509_NAME_new();
    X509_NAME_add_entry_by_txt(
        name, "CN", MBSTRING_ASC, reinterpret_cast<unsigned char const*>("localhost"), -1, -1, 0);
    X509_set_subject_name(certificate, name);
    X509_set_issuer_name(certificate, name);
    X509_NAME_free(name);
    // What clients check the name by, the CN alone isn't enough anymore
    X509_EXTENSION* names =
        X509V3_EXT_conf_nid(nullptr, nullptr, NID_subject_alt_name, "DNS:localhost");
    X509_add_ext(certificate, names, -1);
    X509_EXTENSION_free(names);
    X509_sign(certificate, key, EVP_sha256());

    FILE* file = std::fopen(CertificateFile.c_str(), "w");
    PEM_write_X509(file, certificate);
    std::fclose(file);
    file = std::fopen(KeyFile.c_str(), "w");
    PEM_write_PrivateKey(file, key, nullptr, nullptr, 0, nullptr, nullptr);
    std::fclose(file);

    X509_free(certificate);
    EVP_PKEY_free(key);
  }
};
}  // namespace NetworkTest
