#include "audio.h"

#include <cerrno>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <poll.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

#include <array>
#include <mutex>

#include "Tracker.h"

extern std::recursive_mutex gAudioMutex;

namespace
{
constexpr int kBlockFrames = 128;
constexpr int kChannels = 2;
}

HostAudio::~HostAudio() { stop(); }

bool HostAudio::start()
{
    if (running)
        return true;

    int fds[2];
    if (pipe(fds) != 0)
    {
        perror("audio pipe");
        return false;
    }

    childPid = fork();
    if (childPid < 0)
    {
        perror("fork aplay");
        close(fds[0]);
        close(fds[1]);
        return false;
    }
    if (childPid == 0)
    {
        dup2(fds[0], STDIN_FILENO);
        close(fds[0]);
        close(fds[1]);
        execlp("aplay", "aplay", "-q", "-f", "S16_LE", "-c", "2", "-r", "44100", "-t",
               "raw", "--period-size=128", "--buffer-size=512", static_cast<char*>(nullptr));
        _exit(127);
    }

    close(fds[0]);
    pipeFd = fds[1];
    const int flags = fcntl(pipeFd, F_GETFL, 0);
    if (flags >= 0)
        fcntl(pipeFd, F_SETFL, flags | O_NONBLOCK);

    running = true;
    worker = std::thread(&HostAudio::render, this);
    return true;
}

void HostAudio::stop()
{
    running = false;
    if (worker.joinable())
        worker.join();
    if (pipeFd >= 0)
    {
        close(pipeFd);
        pipeFd = -1;
    }
    if (childPid > 0)
    {
        int status = 0;
        waitpid(childPid, &status, 0);
        childPid = -1;
    }
}

void HostAudio::render()
{
    std::array<int16_t, kBlockFrames> left{};
    std::array<int16_t, kBlockFrames> right{};
    std::array<int16_t, kBlockFrames * kChannels> interleaved{};
    const uint8_t* bytes = reinterpret_cast<const uint8_t*>(interleaved.data());
    constexpr size_t totalBytes = kBlockFrames * kChannels * sizeof(int16_t);

    while (running)
    {
        {
            std::lock_guard<std::recursive_mutex> lock(gAudioMutex);
            tracker->updateInputAudioBuffers(nullptr, nullptr, kBlockFrames);
            tracker->updateAudioBuffers(left.data(), right.data(), kBlockFrames);
        }
        for (int i = 0; i < kBlockFrames; ++i)
        {
            interleaved[i * 2] = left[i];
            interleaved[i * 2 + 1] = right[i];
        }

        size_t written = 0;
        while (running && written < totalBytes)
        {
            const ssize_t n = write(pipeFd, bytes + written, totalBytes - written);
            if (n > 0)
            {
                written += static_cast<size_t>(n);
                continue;
            }
            if (n < 0 && errno == EINTR)
                continue;
            if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK))
            {
                pollfd pfd{pipeFd, POLLOUT, 0};
                poll(&pfd, 1, 50);
                continue;
            }
            if (running)
                fprintf(stderr, "[audio] aplay pipe: %s\n", strerror(errno));
            running = false;
        }
    }
}
