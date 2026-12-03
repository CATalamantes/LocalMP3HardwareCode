#include "playback.hpp"
#include <cmath>
#include <unistd.h>
namespace cta {
GstAudio::GstAudio(const std::string &sink) {
  gst_init(nullptr, nullptr);
  player_ = gst_element_factory_make("playbin", nullptr);
  auto *output = gst_element_factory_make(sink.c_str(), nullptr);
  auto *video = gst_element_factory_make("fakesink", nullptr);
  if (!player_ || !output || !video) {
    if (player_)
      gst_object_unref(player_);
    if (output)
      gst_object_unref(output);
    if (video)
      gst_object_unref(video);
    throw Failure("unavailable");
  }
  if (g_object_class_find_property(G_OBJECT_GET_CLASS(output), "sync"))
    g_object_set(output, "sync", TRUE, nullptr);
  g_object_set(player_, "audio-sink", output, "video-sink", video, nullptr);
  bus_ = gst_element_get_bus(player_);
  gst_bus_set_sync_handler(
      bus_,
      +[](GstBus *, GstMessage *message, gpointer context) -> GstBusSyncReply {
        auto *self = static_cast<GstAudio *>(context);
        if (GST_MESSAGE_TYPE(message) == GST_MESSAGE_STATE_CHANGED &&
            GST_MESSAGE_SRC(message) == GST_OBJECT(self->player_)) {
          GstState old, state, pending;
          gst_message_parse_state_changed(message, &old, &state, &pending);
          self->listening_.playing(state == GST_STATE_PLAYING);
        } else if (GST_MESSAGE_TYPE(message) == GST_MESSAGE_BUFFERING) {
          gint percent = 0;
          gst_message_parse_buffering(message, &percent);
          self->listening_.buffering(percent < 100);
        } else if (GST_MESSAGE_TYPE(message) == GST_MESSAGE_ASYNC_DONE &&
                   GST_MESSAGE_SRC(message) == GST_OBJECT(self->player_)) {
          self->listening_.seeking(false);
        } else if (GST_MESSAGE_TYPE(message) == GST_MESSAGE_EOS ||
                   GST_MESSAGE_TYPE(message) == GST_MESSAGE_ERROR) {
          self->listening_.playing(false);
        }
        return GST_BUS_PASS;
      },
      this, nullptr);
}
GstAudio::~GstAudio() {
  gst_element_set_state(player_, GST_STATE_NULL);
  gst_bus_set_sync_handler(bus_, nullptr, nullptr, nullptr);
  gst_object_unref(bus_);
  gst_object_unref(player_);
  if (fd_ >= 0)
    close(fd_);
}
void GstAudio::load(int fd, bool play) {
  listening_.reset_state();
  gst_element_set_state(player_, GST_STATE_NULL);
  while (auto *message = gst_bus_pop(bus_))
    gst_message_unref(message);
  if (fd_ >= 0)
    close(fd_);
  fd_ = fd;
  error_.clear();
  intent_ = play;
  phase_ = "loading";
  // Holding a validated fd prevents path substitution after library validation.
  auto uri = "file:///proc/self/fd/" + std::to_string(fd_);
  g_object_set(player_, "uri", uri.c_str(), nullptr);
  if (gst_element_set_state(player_,
                            play ? GST_STATE_PLAYING : GST_STATE_PAUSED) ==
      GST_STATE_CHANGE_FAILURE) {
    phase_ = "error";
    error_ = "playback_failed";
    intent_ = false;
    throw Failure("unavailable");
  }
}
void GstAudio::state(const std::string &command) {
  if (command == "stop") {
    listening_.reset_state();
    gst_element_set_state(player_, GST_STATE_NULL);
    phase_ = "idle";
    intent_ = false;
    return;
  }
  if (fd_ < 0)
    throw Failure("invalid_input");
  intent_ = command == "play" || command == "resume";
  if (intent_ &&
      (phase_ == "idle" || phase_ == "completed" || phase_ == "error")) {
    int fd = dup(fd_);
    if (fd < 0)
      throw Failure("unavailable");
    load(fd, true);
    return;
  }
  if (!intent_ && phase_ == "idle")
    return;
  if (gst_element_set_state(player_,
                            intent_ ? GST_STATE_PLAYING : GST_STATE_PAUSED) ==
      GST_STATE_CHANGE_FAILURE)
    throw Failure("unavailable");
}
void GstAudio::seek(int64_t position) {
  if (position < 0 || fd_ < 0 || position > INT64_MAX / GST_MSECOND)
    throw Failure("invalid_input");
  gint64 duration = 0;
  if (!gst_element_query_duration(player_, GST_FORMAT_TIME, &duration) ||
      duration < 0)
    throw Failure("unavailable");
  auto ns = std::min(position * GST_MSECOND, duration);
  listening_.seeking(true);
  if (!gst_element_seek_simple(
          player_, GST_FORMAT_TIME,
          GstSeekFlags(GST_SEEK_FLAG_FLUSH | GST_SEEK_FLAG_KEY_UNIT), ns)) {
    listening_.seeking(false);
    throw Failure("unavailable");
  }
}
void GstAudio::volume(double value) {
  if (!std::isfinite(value) || value < 0 || value > 1)
    throw Failure("invalid_input");
  volume_ = value;
  g_object_set(player_, "volume", value, nullptr);
}
bool GstAudio::tick() {
  bool eos = false;
  while (auto *message = gst_bus_pop(bus_)) {
    switch (GST_MESSAGE_TYPE(message)) {
    case GST_MESSAGE_EOS:
      phase_ = "completed";
      intent_ = false;
      eos = true;
      break;
    case GST_MESSAGE_ERROR: {
      GError *error = nullptr;
      gchar *debug = nullptr;
      gst_message_parse_error(message, &error, &debug);
      if (error)
        g_error_free(error);
      g_free(debug);
      phase_ = "error";
      error_ = "playback_failed";
      intent_ = false;
      gst_element_set_state(player_, GST_STATE_PAUSED);
      break;
    }
    case GST_MESSAGE_STATE_CHANGED:
      if (GST_MESSAGE_SRC(message) == GST_OBJECT(player_)) {
        GstState old, current, pending;
        gst_message_parse_state_changed(message, &old, &current, &pending);
        if (phase_ != "idle" && phase_ != "error" && phase_ != "completed") {
          if (current == GST_STATE_PLAYING)
            phase_ = "playing";
          else if (current == GST_STATE_PAUSED)
            phase_ = intent_ ? "buffering" : "paused";
        }
      }
      break;
    default:
      break;
    }
    gst_message_unref(message);
  }
  return eos;
}
Json GstAudio::snapshot() {
  gint64 position = 0, duration = 0;
  bool hasPosition =
           gst_element_query_position(player_, GST_FORMAT_TIME, &position),
       hasDuration =
           gst_element_query_duration(player_, GST_FORMAT_TIME, &duration);
  Json result = {
      {"phase", phase_},
      {"position_ms",
       hasPosition ? std::max<int64_t>(0, position / GST_MSECOND) : 0},
      {"duration_ms", hasDuration && duration >= 0
                          ? Json(duration / GST_MSECOND)
                          : Json(nullptr)},
      {"volume", volume_}};
  if (hasDuration && duration >= 0)
    result["position_ms"] =
        std::min(result["position_ms"].get<int64_t>(), duration / GST_MSECOND);
  if (!error_.empty())
    result["error"] = error_;
  return result;
}
} // namespace cta
