#pragma once

#include <atomic>
#include <pthread.h>
#include <thread>

class Tracker;

class HostAudioInput
{
  public:
    explicit HostAudioInput(Tracker* tracker) : tracker(tracker) {}
    ~HostAudioInput();

    bool start();
    void stop();

  private:
    static void* threadEntry(void* context);
    void capture();

    Tracker* tracker;
    std::atomic<bool> running{false};
    pthread_t worker{};
    bool workerStarted = false;
    int pipeFd = -1;
    int childPid = -1;
};
