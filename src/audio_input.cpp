#include "audio_input.h"

#include <cerrno>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <thread>

#include "Tracker.h"

namespace
{
constexpr int kBlockFrames = 128;
constexpr int kChannels = 2;
}

HostAudioInput::~HostAudioInput() { stop(); }

bool HostAudioInput::start()
{
    if (running)
        return true;

    int fds[2];
    if (pipe(fds) != 0)
    {
        perror("audio input pipe");
        return false;
    }

    childPid = fork();
    if (childPid < 0)
    {
        perror("fork arecord");
        close(fds[0]);
        close(fds[1]);
        return false;
    }
    if (childPid == 0)
    {
        dup2(fds[1], STDOUT_FILENO);
        close(fds[0]);
        close(fds[1]);
        execlp("arecord", "arecord", "-q", "-f", "S16_LE", "-c", "1", "-r", "44100", "-t",
               "raw", "--period-size=128", "--buffer-size=512", static_cast<char*>(nullptr));
        _exit(127);
    }

    close(fds[1]);
    pipeFd = fds[0];
    const int flags = fcntl(pipeFd, F_GETFL, 0);
    if (flags >= 0)
        fcntl(pipeFd, F_SETFL, flags | O_NONBLOCK);

    running = true;
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setstacksize(&attr, 512 * 1024);
    const int error = pthread_create(&worker, &attr, &HostAudioInput::threadEntry, this);
    pthread_attr_destroy(&attr);
    if (error != 0)
    {
        running = false;
        fprintf(stderr, "[audio_in] cannot start worker: %s\n", strerror(error));
        stop();
        return false;
    }
    workerStarted = true;
    return true;
}

void* HostAudioInput::threadEntry(void* context)
{
    static_cast<HostAudioInput*>(context)->capture();
    return nullptr;
}

void HostAudioInput::stop()
{
    running = false;
    if (workerStarted)
    {
        pthread_join(worker, nullptr);
        workerStarted = false;
    }
    if (pipeFd >= 0)
    {
        close(pipeFd);
        pipeFd = -1;
    }
    if (childPid > 0)
    {
        int status = 0;
        for (int i = 0; i < 50; ++i)
        {
            if (waitpid(childPid, &status, WNOHANG) == childPid)
            {
                childPid = -1;
                break;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
        }
        if (childPid > 0)
        {
            kill(childPid, SIGTERM);
            waitpid(childPid, &status, 0);
            childPid = -1;
        }
    }
}

void HostAudioInput::capture()
{
    std::array<int16_t, kBlockFrames> mono{};
    std::array<int16_t, kBlockFrames * kChannels> interleaved{};
    constexpr size_t totalBytes = kBlockFrames * sizeof(int16_t);

    while (running)
    {
        size_t read = 0;
        while (running && read < totalBytes)
        {
            const ssize_t n = ::read(pipeFd, reinterpret_cast<uint8_t*>(mono.data()) + read,
                                     totalBytes - read);
            if (n > 0)
            {
                read += static_cast<size_t>(n);
                continue;
            }
            if (n < 0 && errno == EINTR)
                continue;
            if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK))
            {
                pollfd pfd{pipeFd, POLLIN, 0};
                poll(&pfd, 1, 10);
                continue;
            }
            if (n < 0)
            {
                fprintf(stderr, "[audio_in] arecord pipe: %s; capture disabled\n", strerror(errno));
                running = false;
                break;
            }
            // EOF
            running = false;
            break;
        }
        if (!running)
            break;

        // duplicate mono to stereo (interleaved L/R)
        for (int i = 0; i < kBlockFrames; ++i)
        {
            interleaved[i * 2] = mono[i];
            interleaved[i * 2 + 1] = mono[i];
        }
        tracker->updateInputAudioBuffers(interleaved.data(), nullptr, kBlockFrames);
    }
}
