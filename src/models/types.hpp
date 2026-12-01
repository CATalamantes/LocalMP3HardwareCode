#pragma once
#include <chrono>
#include <filesystem>
#include <nlohmann/json.hpp>
#include <stdexcept>
#include <string>
namespace cta {
using Json = nlohmann::json;
namespace fs = std::filesystem;
struct Failure : std::runtime_error {
  std::string code;
  explicit Failure(std::string c, std::string detail = {})
      : std::runtime_error(detail.empty() ? c : c + ": " + detail),
        code(std::move(c)) {}
};
inline int64_t now_ms() {
  return std::chrono::duration_cast<std::chrono::milliseconds>(
             std::chrono::system_clock::now().time_since_epoch())
      .count();
}
std::string identifier();
std::string sha256(const std::string &bytes);
std::string read_private(const fs::path &path);
void write_private(const fs::path &path, const std::string &value);
} // namespace cta
