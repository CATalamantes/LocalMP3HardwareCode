#include "networking/server.hpp"
#include <algorithm>
#include <fcntl.h>
#include <fstream>
#include <openssl/crypto.h>
#include <openssl/pem.h>
#include <openssl/x509v3.h>
#include <regex>
#include <unistd.h>
namespace cta {
Trust::Trust(fs::path path) : path_(std::move(path)) {
  if (fs::exists(path_))
    data_ = Json::parse(read_private(path_));
}
bool Trust::authenticate(const std::string &token) const {
  std::lock_guard guard(mutex_);
  auto expected = data_.value("token_hash", "");
  auto actual = sha256(token);
  return token.size() == 64 && expected.size() == actual.size() &&
         CRYPTO_memcmp(expected.data(), actual.data(), actual.size()) == 0;
}
bool Trust::companion(const std::string &address) const {
  std::lock_guard guard(mutex_);
  return !address.empty() && data_.value("address", "") == address;
}
Json Trust::enroll(const std::string &address, const std::string &cert,
                   const std::string &id, const std::string &endpoint) {
  std::lock_guard guard(mutex_);
  if (!data_.empty() && data_.value("address", "") != address)
    throw Failure("forbidden");
  auto token = identifier() + identifier();
  Json updated = {{"address", address}, {"token_hash", sha256(token)}};
  write_private(path_, updated.dump());
  data_ = updated;
  return {{"device_id", id},
          {"credential", token},
          {"pinned_identity", cert},
          {"base_uri", endpoint}};
}
bool Trust::occupied() const {
  std::lock_guard guard(mutex_);
  return !data_.empty();
}
Json Trust::open_wifi_enrollment(const Json &config) {
  if (!config.value("development_enrollment", false))
    throw Failure("forbidden");
  Trust trust(config.at("trust_file"));
  if (trust.occupied())
    throw Failure("forbidden", "A companion is already authorized; revoke it "
                               "explicitly before enrollment");
  std::ifstream input(config.at("certificate").get<std::string>());
  std::string pem{std::istreambuf_iterator<char>(input), {}};
  std::unique_ptr<BIO, decltype(&BIO_free)> bio(
      BIO_new_mem_buf(pem.data(), static_cast<int>(pem.size())), BIO_free);
  std::unique_ptr<X509, decltype(&X509_free)> cert(
      PEM_read_bio_X509(bio.get(), nullptr, nullptr, nullptr), X509_free);
  std::smatch match;
  auto endpoint = config.at("base_uri").get<std::string>();
  if (!cert ||
      !std::regex_match(endpoint, match,
                        std::regex(R"(https://([A-Za-z0-9.-]+)(:[0-9]+)?/?)")))
    throw Failure("invalid_input",
                  "Invalid enrollment certificate or canonical HTTPS endpoint");
  std::string name = match[1];
  if (X509_check_host(cert.get(), name.c_str(), name.size(), 0, nullptr) != 1 ||
      X509_cmp_current_time(X509_get0_notBefore(cert.get())) >= 0 ||
      X509_cmp_current_time(X509_get0_notAfter(cert.get())) <= 0)
    throw Failure("invalid_input", "Existing certificate is not valid for the "
                                   "configured TLS hostname/date");
  unsigned char digest[EVP_MAX_MD_SIZE];
  unsigned length = 0;
  if (X509_digest(cert.get(), EVP_sha256(), digest, &length) != 1)
    throw Failure("unavailable");
  const char *hex = "0123456789abcdef";
  std::string fingerprint;
  for (unsigned i = 0; i < length; ++i) {
    fingerprint += hex[digest[i] >> 4];
    fingerprint += hex[digest[i] & 15];
  }
  auto secret = identifier() + identifier(), session = identifier();
  auto expires = now_ms() + 300000;
  write_private(config.at("trust_file").get<std::string>() + ".wifi-enrollment",
                Json({{"session_id", session},
                      {"secret_hash", sha256(secret)},
                      {"expires_at", expires}})
                    .dump());
  return {{"version", 1},
          {"device_id", config.at("device_id")},
          {"certificate_pem", pem},
          {"certificate_sha256", fingerprint},
          {"tls_server_name", name},
          {"endpoint", endpoint},
          {"session_id", session},
          {"enrollment_secret", secret},
          {"expires_at", expires}};
}
Json Trust::enroll_wifi(const Json &request, const Json &config) {
  std::lock_guard guard(mutex_);
  if (!config.value("development_enrollment", false))
    throw Failure("forbidden");
  if (!data_.empty())
    throw Failure("forbidden");
  auto valid_hex = [](const std::string &s, size_t length) {
    return s.size() == length &&
           std::all_of(s.begin(), s.end(), [](unsigned char c) {
             return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
           });
  };
  auto secret = request.at("enrollment_secret").get<std::string>();
  auto token = request.at("credential").get<std::string>();
  auto companion = request.at("companion_id").get<std::string>();
  if (!valid_hex(secret, 64) || !valid_hex(token, 64) ||
      !valid_hex(companion, 32))
    throw Failure("invalid_input");
  auto path = config.at("trust_file").get<std::string>() + ".wifi-enrollment";
  Json session;
  try {
    session = Json::parse(read_private(path));
  } catch (...) {
    throw Failure("forbidden");
  }
  auto expected = session.value("secret_hash", "");
  auto actual = sha256(secret);
  if (session.value("expires_at", int64_t(0)) <= now_ms() ||
      request.at("session_id") != session.value("session_id", "") ||
      request.at("device_id") != config.at("device_id") ||
      expected.size() != actual.size() ||
      CRYPTO_memcmp(expected.data(), actual.data(), actual.size()) != 0)
    throw Failure("forbidden");
  // Consume first: a failed trust write requires a new administrator window,
  // and a crash/revocation can never make an old enrollment secret reusable.
  auto sync_parent = [](const fs::path &file) {
    auto parent = file.parent_path();
    if (parent.empty())
      parent = ".";
    int fd = open(parent.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (fd < 0)
      throw Failure("unavailable");
    int result = fsync(fd);
    close(fd);
    if (result)
      throw Failure("unavailable");
  };
  write_private(path, "{}");
  sync_parent(path);
  Json updated = {{"companion_id", companion}, {"token_hash", sha256(token)}};
  write_private(path_, updated.dump());
  data_ = updated;
  sync_parent(path_);
  return {{"device_id", config.at("device_id")}, {"accepted", true}};
}
void Trust::revoke() {
  std::lock_guard guard(mutex_);
  write_private(path_, "{}");
  data_ = Json::object();
}
} // namespace cta
