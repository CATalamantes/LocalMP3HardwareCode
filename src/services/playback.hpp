#pragma once
#include "listening_clock.hpp"
#include "models/types.hpp"
#include <gst/gst.h>
namespace cta {
class AudioEngine {
public:
  virtual ~AudioEngine() = default;
  virtual void load(int fd, bool play) = 0;
  virtual void state(const std::string &command) = 0;
  virtual void seek(int64_t position) = 0;
  virtual void volume(double value) = 0;
  virtual Json snapshot() = 0;
  virtual bool tick() = 0;
  virtual ListeningSample activity() { return {}; }
};
class GstAudio final : public AudioEngine {
  GstElement *player_ = nullptr;
  GstBus *bus_ = nullptr;
  int fd_ = -1;
  bool intent_ = false;
  std::string phase_ = "idle", error_;
  double volume_ = 1;
  ListeningClock listening_;

public:
  explicit GstAudio(const std::string &sink = "pipewiresink");
  ~GstAudio() override;
  void load(int fd, bool play) override;
  void state(const std::string &command) override;
  void seek(int64_t position) override;
  void volume(double value) override;
  Json snapshot() override;
  ListeningSample activity() override { return listening_.sample(); }
  bool tick() override;
};
} // namespace cta
