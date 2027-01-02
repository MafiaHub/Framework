/*
 * MafiaHub OSS license
 * Copyright (c) 2021-2023, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

#include "webserver.h"

#include <httplib.h>
#include <logging/logger.h>
#include <utils/task_scheduler.h>

#include <condition_variable>
#include <deque>
#include <system_error>

namespace Framework::HTTP {
    // httplib's own pool is as large as it was made. This one takes more workers while it runs.
    class Webserver::WorkerPool final {
      public:
        // What httplib owns while it listens, and deletes when it is done.
        class Queue final: public httplib::TaskQueue {
          public:
            explicit Queue(std::shared_ptr<WorkerPool> pool): _pool(std::move(pool)) {
                _pool->Start();
            }
            bool enqueue(std::function<void()> job) override {
                return _pool->Enqueue(std::move(job));
            }
            void shutdown() override {
                _pool->Stop();
            }

          private:
            std::shared_ptr<WorkerPool> _pool;
        };

        explicit WorkerPool(size_t count): _count(count) {}

        bool Raise(size_t count) {
            const std::lock_guard lock(_mutex);
            _count = std::max(_count, count);
            // Not listening: Start() makes them.
            return !_running || StartMissing();
        }

      private:
        void Start() {
            const std::lock_guard lock(_mutex);
            _running = true;
            if (!StartMissing()) {
                Logging::GetLogger(FRAMEWORK_INNER_HTTP)->error("[Webserver] Only {} of {} workers could be started", _threads.size(), _count);
            }
        }

        // Under the mutex.
        bool StartMissing() {
            try {
                while (_threads.size() < _count) {
                    _threads.emplace_back([this] {
                        Work();
                    });
                }
            }
            catch (const std::system_error &) {
                return false;
            }
            return true;
        }

        bool Enqueue(std::function<void()> job) {
            {
                const std::lock_guard lock(_mutex);
                if (!_running) {
                    return false;
                }
                _jobs.push_back(std::move(job));
            }
            _wake.notify_one();
            return true;
        }

        // What was queued is still answered.
        void Stop() {
            std::vector<std::thread> threads;
            {
                const std::lock_guard lock(_mutex);
                _running = false;
                threads.swap(_threads);
            }
            _wake.notify_all();
            for (std::thread &thread : threads) {
                thread.join();
            }
        }

        void Work() {
            std::unique_lock lock(_mutex);
            for (;;) {
                _wake.wait(lock, [this] {
                    return !_jobs.empty() || !_running;
                });
                if (_jobs.empty()) {
                    return;
                }
                const std::function<void()> job = std::move(_jobs.front());
                _jobs.pop_front();
                lock.unlock();
                job();
                lock.lock();
            }
        }

        std::mutex _mutex;
        std::condition_variable _wake;
        std::deque<std::function<void()>> _jobs;
        std::vector<std::thread> _threads;
        size_t _count;
        bool _running = false;
    };

    Webserver::Webserver() {
        _server = std::make_shared<httplib::Server>();
    }

    Webserver::~Webserver() {
        Shutdown();
    }

    WebserverError Webserver::Init(const std::string &host, int32_t port, const std::string &serveDir) {
        _running  = true;
        _serveDir = serveDir;

        const auto address = (host.empty() ? "0.0.0.0" : host);

        _server->set_pre_routing_handler([this](const httplib::Request &req, httplib::Response &res) {
            if (req.method != "GET" && req.method != "HEAD") {
                return httplib::Server::HandlerResponse::Unhandled;
            }
            RequestCallback callback;
            {
                std::lock_guard lock(_getRoutesMutex);
                for (const auto &[pattern, handler] : _getRoutes) {
                    if (std::regex_match(req.path, const_cast<httplib::Request &>(req).matches, pattern)) {
                        callback = handler;
                        break;
                    }
                }
            }
            if (!callback) {
                return httplib::Server::HandlerResponse::Unhandled;
            }
            callback(req, res);
            return httplib::Server::HandlerResponse::Handled;
        });

        _server->set_error_handler([](const auto &req, auto &res) {
            res.set_content("Error Status: " + std::to_string(res.status), "text/plain");
        });

        _server->set_exception_handler([](const auto &req, auto &res, std::exception_ptr ep) {
            std::string message;
            try {
                std::rethrow_exception(ep);
            }
            catch (std::exception &e) {
                message = std::string("Internal Server Error: ") + e.what();
            }
            catch (...) {
                message = "Internal Server Error: Unknown Exception";
            }
            res.set_content(message, "text/plain");
            res.status = 500;
        });

        // Bind synchronously so a taken port is reported to the caller
        // instead of failing silently inside the listen thread.
        if (!_server->bind_to_port(address, port)) {
            Logging::GetLogger(FRAMEWORK_INNER_HTTP)->error("[Webserver] Failed to bind to {}:{}", address, port);
            // A failed bind decommissions the httplib server, refusing every later bind until stop();
            // reset it so the caller can try another port.
            _server->stop();
            _running = false;
            return WebserverError::WEBSERVER_BIND_FAILED;
        }

        // Mounted only once bound: stop() keeps mount points, so a retry would still serve this one.
        if (!serveDir.empty()) {
            _server->set_mount_point("/", serveDir.c_str());
        }

        _webThread = std::jthread([this](std::stop_token) {
            _server->listen_after_bind();
        });

        Logging::GetLogger(FRAMEWORK_INNER_HTTP)->debug("[Webserver] Listening on {}:{}", address, port);

        _initialized = true;
        return WebserverError::WEBSERVER_NONE;
    }

    void Webserver::SetWorkerCount(size_t count) {
        _workers                = std::make_shared<WorkerPool>(count);
        _server->new_task_queue = [workers = _workers] {
            return new WorkerPool::Queue(workers);
        };
    }

    bool Webserver::RaiseWorkerCount(size_t count) {
        return _workers != nullptr && _workers->Raise(count);
    }

    void Webserver::SetWriteTimeout(std::chrono::seconds timeout) {
        _server->set_write_timeout(timeout);
    }

    void Webserver::Shutdown() {
        if (!_running)
            return;
        _running = false;
        _server->stop();
        if (_webThread.joinable()) {
            _webThread.join();
        }
        Lifecycle::Shutdown();
    }

    void Webserver::RegisterRequest(const std::string &path, const RequestCallback &callback) const {
        if (!_running)
            return;
        if (!path.empty() && callback) {
            std::lock_guard lock(_getRoutesMutex);
            _getRoutes.emplace_back(std::regex(path), callback);
        }
    }

    void Webserver::SetTickThreadScheduler(Utils::TaskScheduler *scheduler, std::chrono::milliseconds timeout) {
        _tickTimeoutMs = timeout.count();
        _tickScheduler = scheduler;
    }

    void Webserver::RegisterTickThreadRequest(const std::string &path, const RequestCallback &callback) const {
        if (!callback) {
            return;
        }
        RegisterRequest(path, [this, callback](const httplib::Request &req, httplib::Response &res) {
            Utils::TaskScheduler *scheduler = _tickScheduler.load();
            if (scheduler == nullptr) {
                res.status = 503;
                return;
            }

            // Shared by the worker and the task it posts. The task holds the mutex for as long as the
            // handler runs, so the worker can only give up before the handler starts: `req` and `res`
            // are the worker's, and stay alive exactly as long as it has not returned.
            struct Hop {
                std::mutex mutex;
                std::condition_variable settled;
                bool done      = false;
                bool abandoned = false;
            };
            auto hop            = std::make_shared<Hop>();
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(_tickTimeoutMs.load());
            scheduler->PostToOwner([hop, callback, deadline, &req, &res] {
                std::unique_lock lock(hop->mutex);
                // Past the deadline the worker is about to give up, if it has not yet: the handler must not start
                // in the gap.
                if (hop->abandoned || std::chrono::steady_clock::now() >= deadline) {
                    return;
                }
                try {
                    callback(req, res);
                }
                catch (const std::exception &ex) {
                    Logging::GetLogger(FRAMEWORK_INNER_HTTP)->error("[Webserver] Tick-thread handler for {} threw: {}", req.path, ex.what());
                    res.status = 500;
                }
                catch (...) {
                    Logging::GetLogger(FRAMEWORK_INNER_HTTP)->error("[Webserver] Tick-thread handler for {} threw", req.path);
                    res.status = 500;
                }
                hop->done = true;
                lock.unlock();
                hop->settled.notify_one();
            });

            std::unique_lock lock(hop->mutex);
            // In slices, so a server shutting down is not held up by requests waiting on a tick that will not come.
            while (!hop->done && _running && std::chrono::steady_clock::now() < deadline) {
                hop->settled.wait_for(lock, std::chrono::milliseconds(50));
            }
            if (!hop->done) {
                hop->abandoned = true;
                res.status     = 503;
                res.set_header("Retry-After", "1");
            }
        });
    }

    void Webserver::RegisterPostRequest(const std::string &path, const PostCallback &callback) const {
        if (!_running)
            return;
        if (!path.empty() && callback) {
            _server->Post(path, callback);
        }
    }

    void Webserver::ServeDirectory(const std::string &dir) {
        if (!_running)
            return;
        _serveDir = dir;
        if (!dir.empty())
            _server->set_mount_point("/", dir.c_str());
        else
            _server->remove_mount_point("/");
    }
} // namespace Framework::HTTP
