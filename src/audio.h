#pragma once

#include <atomic>
#include <thread>

class Tracker;

class HostAudio
{
  public:
    explicit HostAudio(Tracker* tracker) : tracker(tracker) {}
    ~HostAudio();

    bool start();
    void stop();

  private:
    void render();

    Tracker* tracker;
    std::atomic<bool> running{false};
    std::thread worker;
    int pipeFd = -1;
    int childPid = -1;
};
