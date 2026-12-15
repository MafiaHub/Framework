/*
 * MafiaHub OSS license
 * Copyright (c) 2021-2023, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

#include "command_listener.h"

#include <chrono>
#include <iostream>

#ifndef _WIN32
#include <cerrno>
#include <poll.h>
#include <unistd.h>
#endif

namespace Framework::Utils {
    CommandListener::CommandListener() {
        _running = true;
#ifdef _WIN32
        std::thread([this]() {
            while (_running) {
                std::string commandString;
                if (!std::getline(std::cin, commandString)) {
                    // Non-interactive stdin (e.g. Docker, no TTY) is at EOF and getline
                    // returns instantly; break on EOF, back off otherwise, to avoid a busy-spin.
                    if (std::cin.eof()) {
                        break;
                    }
                    std::cin.clear();
                    std::this_thread::sleep_for(std::chrono::milliseconds(100));
                    continue;
                }
                Push(commandString);
            }
            // Detached: std::getline blocks indefinitely and a console read cannot be interrupted
            // portably. The CommandListener must outlive the thread or the process must exit
            // shortly after Shutdown().
        }).detach();
#else
        // Reads the descriptor, never std::cin: a reader blocked inside the stream holds stdin's
        // FILE lock, and exit() waits on that lock in its stdio cleanup, so a server whose stdin
        // stays open (a terminal, a pipe under systemd) hung after shutting down. Polling with a
        // timeout also lets Shutdown() stop and join the thread.
        _thread = std::thread([this]() {
            std::string pending;
            char buffer[512];
            while (_running) {
                pollfd fd {STDIN_FILENO, POLLIN, 0};
                const int ready = poll(&fd, 1, 100);
                if (ready < 0 && errno != EINTR) {
                    break;
                }
                if (ready <= 0) {
                    continue;
                }
                const ssize_t count = read(STDIN_FILENO, buffer, sizeof(buffer));
                if (count < 0) {
                    if (errno == EINTR || errno == EAGAIN) {
                        continue;
                    }
                    break;
                }
                if (count == 0) {
                    // EOF: closed or /dev/null stdin (Docker without -i, a service unit).
                    Push(pending);
                    break;
                }
                pending.append(buffer, static_cast<size_t>(count));
                for (size_t end; (end = pending.find('\n')) != std::string::npos;) {
                    Push(pending.substr(0, end));
                    pending.erase(0, end + 1);
                }
            }
        });
#endif
    }

    CommandListener::~CommandListener() {
        Shutdown();
    }

    void CommandListener::Push(std::string line) {
        if (!line.empty() && line.back() == '\r') {
            line.pop_back();
        }
        if (line.empty()) {
            return;
        }
        std::scoped_lock lock(_mutex);
        _queue.push(std::move(line));
    }

    void CommandListener::Update() {
        if (!_cb) {
            return;
        }
        std::scoped_lock lock(_mutex);
        while (!_queue.empty()) {
            const auto &cmdLine = _queue.front();
            _cb(cmdLine);
            _queue.pop();
        }
    }

    void CommandListener::Shutdown() {
        _running = false;
        if (_thread.joinable()) {
            _thread.join();
        }
    }
} // namespace Framework::Utils
