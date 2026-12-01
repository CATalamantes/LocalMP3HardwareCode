#include "networking/server.hpp"
#include <openssl/crypto.h>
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
void Trust::revoke() {
  std::lock_guard guard(mutex_);
  write_private(path_, "{}");
  data_ = Json::object();
}
} // namespace cta
