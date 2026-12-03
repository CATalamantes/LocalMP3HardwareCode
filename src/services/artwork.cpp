#include "artwork.hpp"
#include <algorithm>
#include <atomic>
#include <fcntl.h>
#include <gst/gst.h>
#include <sys/stat.h>
#include <unistd.h>
namespace cta {
namespace {
struct Fd {
  int value;
  explicit Fd(int fd) : value(fd) {
    if (fd < 0)
      throw Failure("unavailable");
  }
  ~Fd() { close(value); }
};
bool valid_id(const std::string &id) {
  return id.size() == 32 &&
         id.find_first_not_of("0123456789abcdef") == std::string::npos;
}
std::string id_from(const Json &p, const char *key) {
  auto id = p.at(key).get<std::string>();
  if (!valid_id(id))
    throw Failure("invalid_input");
  return id;
}
size_t file_size(int fd) {
  struct stat s{};
  if (fstat(fd, &s) || !S_ISREG(s.st_mode) || s.st_size < 0 ||
      uint64_t(s.st_size) > Artwork::max_size)
    throw Failure("invalid_input");
  return size_t(s.st_size);
}
std::string read_bytes(int fd, size_t offset, size_t count) {
  std::string bytes(count, '\0');
  size_t done = 0;
  while (done < count) {
    auto n = pread(fd, bytes.data() + done, count - done, off_t(offset + done));
    if (n <= 0)
      throw Failure("unavailable");
    done += size_t(n);
  }
  return bytes;
}
std::string encode(const std::string &bytes) {
  auto *s = g_base64_encode(reinterpret_cast<const guchar *>(bytes.data()),
                            bytes.size());
  std::string result(s);
  g_free(s);
  return result;
}
std::string decode(const std::string &s) {
  if (s.empty() || s.size() > ((Artwork::chunk_size + 2) / 3) * 4 ||
      s.size() % 4)
    throw Failure("invalid_input");
  gsize size = 0;
  auto *raw = g_base64_decode(s.c_str(), &size);
  std::string bytes(reinterpret_cast<char *>(raw), size);
  g_free(raw);
  if (size > Artwork::chunk_size || encode(bytes) != s)
    throw Failure("invalid_input");
  return bytes;
}
uint32_t be32(const std::string &s, size_t at) {
  if (at + 4 > s.size())
    throw Failure("invalid_input");
  uint32_t value = 0;
  for (size_t i = at; i < at + 4; ++i)
    value = (value << 8) | uint8_t(s[i]);
  return value;
}
// Inspect dimensions before a decoder can allocate a large output frame.
std::string image_type(const std::string &s) {
  uint32_t width = 0, height = 0;
  std::string type;
  if (s.size() >= 33 && s.compare(0, 8, "\x89PNG\r\n\x1a\n", 8) == 0 &&
      be32(s, 8) == 13 && s.compare(12, 4, "IHDR") == 0) {
    type = "pngdec";
    width = be32(s, 16);
    height = be32(s, 20);
  } else if (s.size() >= 4 && uint8_t(s[0]) == 255 && uint8_t(s[1]) == 216) {
    type = "jpegdec";
    size_t at = 2;
    while (at < s.size()) {
      if (uint8_t(s[at++]) != 255)
        throw Failure("invalid_input");
      while (at < s.size() && uint8_t(s[at]) == 255)
        ++at;
      if (at >= s.size())
        break;
      auto marker = uint8_t(s[at++]);
      if (marker == 0xda || marker == 0xd9)
        break;
      if (at + 2 > s.size())
        break;
      size_t length = (uint8_t(s[at]) << 8) | uint8_t(s[at + 1]);
      if (length < 2 || length > s.size() - at)
        throw Failure("invalid_input");
      if (marker >= 0xc0 && marker <= 0xcf && marker != 0xc4 &&
          marker != 0xc8 && marker != 0xcc) {
        if (length < 8)
          throw Failure("invalid_input");
        height = (uint8_t(s[at + 3]) << 8) | uint8_t(s[at + 4]);
        width = (uint8_t(s[at + 5]) << 8) | uint8_t(s[at + 6]);
        break;
      }
      at += length;
    }
    if (uint8_t(s[s.size() - 2]) != 255 || uint8_t(s.back()) != 217)
      throw Failure("invalid_input");
  }
  if (!width || !height || width > 4096 || height > 4096)
    throw Failure("invalid_input");
  return type;
}
} // namespace
Artwork::Artwork(
    fs::path directory, std::function<Json(const std::string &)> song,
    std::function<Json(const std::string &, const Json &, const Json &, const Json &)> update,
    std::function<bool(const std::string &)> referenced,
    std::function<int64_t()> clock)
    : directory_(std::move(directory)), song_(std::move(song)),
      update_(std::move(update)), referenced_(std::move(referenced)),
      clock_(std::move(clock)) {
  if (mkdir(directory_.c_str(), 0700) && errno != EEXIST)
    throw Failure("unavailable");
  directory_fd_ = open(directory_.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW);
  struct stat s{};
  if (directory_fd_ < 0 || fstat(directory_fd_, &s) || s.st_uid != getuid() ||
      (s.st_mode & 0077)) {
    if (directory_fd_ >= 0)
      close(directory_fd_);
    throw Failure("forbidden");
  }
  try {
    cleanup(true);
  } catch (...) {
    close(directory_fd_);
    throw;
  }
}
Artwork::~Artwork() { close(directory_fd_); }
bool Artwork::operation(const std::string &op) {
  return op == "artworkBegin" || op == "artworkChunk" ||
         op == "artworkCommit" || op == "artworkAbort" || op == "artworkRead" ||
         op == "artworkRemove";
}
void Artwork::cleanup(bool startup, bool collect) {
  for (auto it = uploads_.begin(); it != uploads_.end();) {
    if (it->second.deadline <= clock_()) {
      unlinkat(directory_fd_, (it->first + ".part").c_str(), 0);
      it = uploads_.erase(it);
    } else
      ++it;
  }
  if (!startup && !collect)
    return;
  // Only owned, generated names are ever collected. Never follow symlinks.
  for (const auto &entry : fs::directory_iterator(directory_)) {
    auto name = entry.path().filename().string();
    auto id = entry.path().stem().string();
    if (!valid_id(id))
      continue;
    if ((startup && entry.path().extension() == ".part") ||
        (entry.path().extension() == ".image" &&
         !referenced_("artwork:///" + id)))
      unlinkat(directory_fd_, name.c_str(), 0);
  }
}
void Artwork::validate(const std::string &id, const std::string &bytes) {
  auto type = image_type(bytes);
  Fd fd(openat(directory_fd_, (id + ".part").c_str(), O_RDONLY | O_NOFOLLOW));
  gst_init(nullptr, nullptr);
  auto *pipeline = gst_pipeline_new(nullptr);
  auto *source = gst_element_factory_make("fdsrc", nullptr);
  auto *decoder = gst_element_factory_make(type.c_str(), nullptr);
  auto *sink = gst_element_factory_make("fakesink", nullptr);
  if (!pipeline || !source || !decoder || !sink) {
    if (source)
      gst_object_unref(source);
    if (decoder)
      gst_object_unref(decoder);
    if (sink)
      gst_object_unref(sink);
    if (pipeline)
      gst_object_unref(pipeline);
    throw Failure("unsupported");
  }
  std::atomic_bool frame{false};
  g_object_set(source, "fd", fd.value, nullptr);
  g_object_set(sink, "sync", FALSE, "signal-handoffs", TRUE, nullptr);
  g_signal_connect(
      sink, "handoff",
      G_CALLBACK(+[](GstElement *, GstBuffer *, GstPad *, gpointer data) {
        static_cast<std::atomic_bool *>(data)->store(true);
      }),
      &frame);
  gst_bin_add_many(GST_BIN(pipeline), source, decoder, sink, nullptr);
  auto *bus = gst_element_get_bus(pipeline);
  bool linked = gst_element_link_many(source, decoder, sink, nullptr);
  GstMessage *message = nullptr;
  if (linked && gst_element_set_state(pipeline, GST_STATE_PLAYING) !=
                    GST_STATE_CHANGE_FAILURE)
    message = gst_bus_timed_pop_filtered(bus, 5 * GST_SECOND,
                                         GstMessageType(GST_MESSAGE_EOS |
                                                        GST_MESSAGE_ERROR |
                                                        GST_MESSAGE_WARNING));
  bool valid =
      message && GST_MESSAGE_TYPE(message) == GST_MESSAGE_EOS && frame.load();
  gst_element_set_state(pipeline, GST_STATE_NULL);
  if (message)
    gst_message_unref(message);
  gst_object_unref(bus);
  gst_object_unref(pipeline);
  if (!valid)
    throw Failure("invalid_input", "Image did not decode to a complete frame");
}
Json Artwork::request(const std::string &op, const Json &p) {
  std::lock_guard guard(mutex_);
  cleanup(false);
  if (op == "artworkBegin") {
    auto song = p.at("song_id").get<std::string>();
    auto size = p.at("size").get<int64_t>();
    auto hash = p.at("sha256").get<std::string>();
    auto expected = p.at("expected_artwork_path");
    if (size <= 0 || size > int64_t(max_size) || hash.size() != 64 ||
        hash.find_first_not_of("0123456789abcdef") != std::string::npos ||
        uploads_.size() >= 2 || song_(song)["artwork_path"] != expected)
      throw Failure("invalid_input");
    auto id = identifier();
    Fd file(openat(directory_fd_, (id + ".part").c_str(),
                   O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW, 0600));
    uploads_.emplace(
        id, Upload{song, hash, expected, size_t(size), 0, clock_() + 600000});
    return {{"upload_id", id},
            {"artwork_path", "artwork:///" + id},
            {"chunk_size", chunk_size}};
  }
  if (op == "artworkRead") {
    auto id = id_from(p, "artwork_id");
    if (!referenced_("artwork:///" + id))
      throw Failure("unavailable");
    Fd fd(
        openat(directory_fd_, (id + ".image").c_str(), O_RDONLY | O_NOFOLLOW));
    auto size = file_size(fd.value);
    auto offset = p.value("offset", int64_t(0));
    if (offset < 0 || uint64_t(offset) >= size)
      throw Failure("invalid_input");
    auto bytes = read_bytes(fd.value, size_t(offset),
                            std::min(chunk_size, size - size_t(offset)));
    Json result = {
        {"offset", offset}, {"size", size}, {"data_base64", encode(bytes)}};
    if (offset == 0)
      result["sha256"] = sha256(read_bytes(fd.value, 0, size));
    return result;
  }
  if (op == "artworkRemove") {
    auto result =
        update_(p.at("song_id"), p.at("expected_artwork_path"), nullptr, p);
    try {
      cleanup(false, true);
    } catch (...) {
    }
    return {{"accepted", true}, {"song", result}};
  }
  auto id = id_from(p, "upload_id");
  auto found = uploads_.find(id);
  if (op == "artworkAbort") {
    unlinkat(directory_fd_, (id + ".part").c_str(), 0);
    if (found != uploads_.end())
      uploads_.erase(found);
    return {{"accepted", true}};
  }
  if (found == uploads_.end())
    throw Failure("invalid_input");
  auto &upload = found->second;
  if (op == "artworkChunk") {
    auto offset = p.at("offset").get<int64_t>();
    auto bytes = decode(p.at("data_base64"));
    if (offset < 0 || uint64_t(offset) != upload.offset ||
        bytes.size() > upload.size - upload.offset)
      throw Failure("invalid_input");
    Fd fd(openat(directory_fd_, (id + ".part").c_str(), O_WRONLY | O_NOFOLLOW));
    if (file_size(fd.value) != upload.offset)
      throw Failure("invalid_input");
    size_t done = 0;
    while (done < bytes.size()) {
      auto n = pwrite(fd.value, bytes.data() + done, bytes.size() - done,
                      off_t(upload.offset + done));
      if (n <= 0)
        throw Failure("unavailable");
      done += size_t(n);
    }
    upload.offset += bytes.size();
    upload.deadline = clock_() + 600000;
    return {{"accepted", true}, {"offset", upload.offset}};
  }
  if (op != "artworkCommit" || upload.offset != upload.size)
    throw Failure("invalid_input");
  Fd fd(openat(directory_fd_, (id + ".part").c_str(), O_RDONLY | O_NOFOLLOW));
  auto bytes = read_bytes(fd.value, 0, file_size(fd.value));
  if (bytes.size() != upload.size || sha256(bytes) != upload.hash)
    throw Failure("invalid_input");
  validate(id, bytes);
  if (fsync(fd.value) ||
      renameat(directory_fd_, (id + ".part").c_str(), directory_fd_,
               (id + ".image").c_str()) ||
      fsync(directory_fd_))
    throw Failure("unavailable");
  Json result;
  try {
    result = update_(upload.song, upload.expected, "artwork:///" + id, p);
  } catch (...) {
    unlinkat(directory_fd_, (id + ".image").c_str(), 0);
    uploads_.erase(found);
    throw;
  }
  uploads_.erase(found);
  // A cleanup failure must not turn a committed save into a failed operation.
  try {
    cleanup(false, true);
  } catch (...) {
  }
  return {{"accepted", true}, {"song", result}};
}
} // namespace cta
