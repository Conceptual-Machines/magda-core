// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "InstanceInbox.hpp"

#if !JUCE_WINDOWS

    #include <fcntl.h>
    #include <poll.h>
    #include <sys/socket.h>
    #include <sys/un.h>
    #include <unistd.h>

    #include <cerrno>
    #include <cstring>
    #include <optional>
    #include <vector>

    #include "AppPaths.hpp"

namespace magda {

namespace {

constexpr size_t kMaxCommandLineBytes = 65536;
constexpr int kHandOverAttempts = 100;
constexpr int kHandOverIntervalMs = 50;

/** @brief @p socket as an address, or nothing when its path is too long for one. */
std::optional<sockaddr_un> addressOf(const juce::File& socket) {
    sockaddr_un address{};
    address.sun_family = AF_UNIX;
    const auto path = socket.getFullPathName().toStdString();
    if (path.size() >= sizeof(address.sun_path))
        return std::nullopt;
    std::memcpy(address.sun_path, path.c_str(), path.size() + 1);
    return address;
}

/** @brief Keeps @p fd out of the programs the app launches, which would hold it open. */
void closeOnExec(int fd) {
    fcntl(fd, F_SETFD, FD_CLOEXEC);
}

}  // namespace

InstanceInbox::InstanceInbox(juce::File socket,
                             std::function<void(const juce::String&)> onCommandLine)
    : socket_(std::move(socket)), onCommandLine_(std::move(onCommandLine)) {
    const auto address = addressOf(socket_);
    if (!address || pipe(stopPipe_) != 0)
        return;
    fd_ = ::socket(AF_UNIX, SOCK_DGRAM, 0);
    if (fd_ < 0)
        return;
    for (const int fd : {fd_, stopPipe_[0], stopPipe_[1]})
        closeOnExec(fd);
    socket_.getParentDirectory().createDirectory();
    // A crashed instance leaves its socket file, which would refuse the bind.
    unlink(address->sun_path);
    if (bind(fd_, reinterpret_cast<const sockaddr*>(&*address), sizeof(*address)) != 0) {
        close(fd_);
        fd_ = -1;
        return;
    }
    thread_ = std::thread([this] { receive(); });
}

InstanceInbox::~InstanceInbox() {
    if (thread_.joinable()) {
        // A byte, not a close: a child forked before close-on-exec was set could hold the pipe.
        const char stop = 0;
        while (write(stopPipe_[1], &stop, 1) < 0 && errno == EINTR) {
        }
        thread_.join();
        unlink(socket_.getFullPathName().toRawUTF8());
    }
    for (const int fd : {fd_, stopPipe_[0], stopPipe_[1]})
        if (fd >= 0)
            close(fd);
}

void InstanceInbox::receive() {
    std::vector<char> buffer(kMaxCommandLineBytes);
    for (;;) {
        pollfd waits[] = {{fd_, POLLIN, 0}, {stopPipe_[0], POLLIN, 0}};
        if (poll(waits, 2, -1) < 0) {
            if (errno == EINTR)
                continue;
            return;
        }
        if (waits[1].revents != 0)
            return;
        const auto size = recv(fd_, buffer.data(), buffer.size(), 0);
        if (size >= 0)
            onCommandLine_(juce::String::fromUTF8(buffer.data(), static_cast<int>(size)));
        else if (errno != EINTR)
            return;
    }
}

bool InstanceInbox::send(const juce::File& socket, const juce::String& commandLine) {
    const auto address = addressOf(socket);
    const int fd = address ? ::socket(AF_UNIX, SOCK_DGRAM, 0) : -1;
    if (fd < 0)
        return false;
    const auto bytes = commandLine.getNumBytesAsUTF8();
    const auto sent = sendto(fd, commandLine.toRawUTF8(), bytes, MSG_DONTWAIT,
                             reinterpret_cast<const sockaddr*>(&*address), sizeof(*address));
    close(fd);
    return sent == static_cast<ssize_t>(bytes);
}

void InstanceInbox::handOver(const juce::File& socket, const juce::String& lockName,
                             const juce::String& commandLine) {
    juce::InterProcessLock lock(lockName);
    for (int attempt = 0; attempt < kHandOverAttempts; ++attempt) {
        // Free: this launch is the instance, and JUCE takes the lock next.
        if (lock.enter(0)) {
            lock.exit();
            return;
        }
        if (send(socket, commandLine))
            return;
        juce::Thread::sleep(kHandOverIntervalMs);
    }
}

juce::File InstanceInbox::defaultSocket() {
    const auto runtimeDir = juce::SystemStats::getEnvironmentVariable("XDG_RUNTIME_DIR", {});
    const auto dir =
        juce::File::isAbsolutePath(runtimeDir) ? juce::File(runtimeDir) : paths::alwaysOSDefault();
    return dir.getChildFile("magda-instance.sock");
}

}  // namespace magda

#endif
