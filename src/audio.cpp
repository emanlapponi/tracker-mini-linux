#include "audio.h"

#include <cerrno>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <thread>

#include "Tracker.h"

extern uint8_t isAudioOutMuted();
extern std::atomic<bool> gAudioPaused;
extern std::atomic<int> gAudioActive;
extern thread_local bool gIsAudioThread;

namespace
{
constexpr int kBlockFrames = 128;
constexpr int kChannels = 2;
constexpr auto kBlockTime = std::chrono::microseconds(2903); // 128 / 44.1 kHz
FILE* dumpFile = nullptr; // TRK_AUDIODUMP=<raw s16le>: tee of what reaches aplay
}

HostAudio::~HostAudio() { stop(); }

bool HostAudio::start()
{
    if (const char* dump = getenv("TRK_AUDIODUMP"))
        dumpFile = fopen(dump, "wb");
    if (pipeFd >= 0)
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
#ifdef F_SETPIPE_SZ
    fcntl(pipeFd, F_SETPIPE_SZ, 4096);
#endif
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setstacksize(&attr, 512 * 1024);
    running = true;
    const int error = pthread_create(&worker, &attr, &HostAudio::threadEntry, this);
    pthread_attr_destroy(&attr);
    if (error != 0)
    {
        running = false;
        fprintf(stderr, "[audio] cannot start worker: %s\n", strerror(error));
        stop();
        return false;
    }
    workerStarted = true;
    return true;
}

void* HostAudio::threadEntry(void* context)
{
    static_cast<HostAudio*>(context)->render();
    return nullptr;
}

void HostAudio::render()
{
    auto next = std::chrono::steady_clock::now();
    while (running)
    {
        while (running && gAudioPaused.load())
            usleep(100);
        if (!running)
            break;

        gAudioActive++;
        if (gAudioPaused.load())
        {
            gAudioActive--;
            continue;
        }
        gIsAudioThread = true;
        processBlock();
        gIsAudioThread = false;
        gAudioActive--;

        next += kBlockTime;
        const auto now = std::chrono::steady_clock::now();
        if (now > next + kBlockTime * 4)
            next = now + kBlockTime;
        std::this_thread::sleep_until(next);
    }
}

void HostAudio::processBlock()
{
    std::array<int16_t, kBlockFrames> left{};
    std::array<int16_t, kBlockFrames> right{};
    std::array<int16_t, kBlockFrames * kChannels> interleaved{};
    tracker->updateInputAudioBuffers(nullptr, nullptr, kBlockFrames);
    tracker->updateAudioBuffers(left.data(), right.data(), kBlockFrames);

    for (int i = 0; i < kBlockFrames; ++i)
    {
        interleaved[i * 2] = left[i];
        interleaved[i * 2 + 1] = right[i];
    }
    if (dumpFile != nullptr) // before the mute gate: dump = what the graph rendered
    {
        fwrite(interleaved.data(), sizeof(int16_t), interleaved.size(), dumpFile);
        fflush(dumpFile);
    }

    if (isAudioOutMuted())
        return;
    if (pipeFd < 0)
        return;

    const uint8_t* bytes = reinterpret_cast<const uint8_t*>(interleaved.data());
    constexpr size_t totalBytes = kBlockFrames * kChannels * sizeof(int16_t);
    size_t written = 0;
    int stalledPolls = 0;
    while (written < totalBytes)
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
            const int ready = poll(&pfd, 1, 20);
            if (ready > 0 && (pfd.revents & (POLLERR | POLLHUP | POLLNVAL)))
                break;
            if (ready == 0 && ++stalledPolls >= 5)
            {
                fprintf(stderr, "[audio] aplay stopped consuming audio; output disabled\n");
                break;
            }
            continue;
        }
        fprintf(stderr, "[audio] aplay pipe: %s; output disabled\n", strerror(errno));
        break;
    }
    if (written < totalBytes && pipeFd >= 0)
    {
        close(pipeFd);
        pipeFd = -1;
    }
}

void HostAudio::stop()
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
            kill(childPid, SIGKILL);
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
                fprintf(stderr, "[audio] warning: aplay did not exit after SIGKILL\n");
        }
    }
}
