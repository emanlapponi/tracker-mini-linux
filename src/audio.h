#pragma once

#include <atomic>
#include <pthread.h>

class Tracker;

class HostAudio
{
  public:
    explicit HostAudio(Tracker* tracker) : tracker(tracker) {}
    ~HostAudio();

    bool start();
    void stop();

  private:
    static void* threadEntry(void* context);
    void render();
    void processBlock();

    Tracker* tracker;
    std::atomic<bool> running{false};
    pthread_t worker{};
    bool workerStarted = false;
    int pipeFd = -1;
    int childPid = -1;
};
