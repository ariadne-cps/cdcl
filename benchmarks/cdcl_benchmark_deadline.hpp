/***************************************************************************
 *            benchmarks/cdcl_benchmark_deadline.hpp
 *
 *  Copyright  2026  Luca Geretti
 *
 ****************************************************************************/

/*
 *  This file is part of Ariadne CDCL.
 *
 *  Ariadne CDCL is free software: you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License as published by
 *  the Free Software Foundation, either version 3 of the License, or
 *  (at your option) any later version.
 *
 *  Ariadne CDCL is distributed in the hope that it will be useful,
 *  but WITHOUT ANY WARRANTY; without even the implied warranty of
 *  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the
 *  GNU General Public License for more details.
 *
 *  You should have received a copy of the GNU General Public License
 *  along with Ariadne CDCL. If not, see <https://www.gnu.org/licenses/>.
 */

/** @file cdcl_benchmark_deadline.hpp
 *  @brief Cooperative per-search watchdog for benchmark runs.
 */
#ifndef ARIADNE_CDCL_BENCHMARK_DEADLINE_HPP
#define ARIADNE_CDCL_BENCHMARK_DEADLINE_HPP

#include <chrono>
#include <condition_variable>
#include <mutex>
#include <stop_token>
#include <thread>

namespace Ariadne::CdclBenchmark {

/** @brief Request cancellation when a wall-clock deadline is reached.
 *  @details Destruction disarms and joins the watchdog. It owns no solver
 *  state and cancellation is cooperative, not a hard interruption.
 */
class Deadline {
  public:
    explicit Deadline(unsigned milliseconds)
        : _source(milliseconds == 0u ? std::stop_source(std::nostopstate) : std::stop_source()) {
        if (milliseconds != 0u) {
            const auto deadline = std::chrono::steady_clock::now() +
                                  std::chrono::milliseconds(milliseconds);
            _watchdog = std::thread([this, deadline] {
                std::unique_lock lock(_mutex);
                if (not _changed.wait_until(lock, deadline, [this] { return _finished; })) {
                    // Stop callbacks may acquire scheduler locks.
                    lock.unlock();
                    _source.request_stop();
                }
            });
        }
    }

    Deadline(const Deadline&) = delete;
    Deadline& operator=(const Deadline&) = delete;

    ~Deadline() {
        {
            std::lock_guard lock(_mutex);
            _finished = true;
        }
        _changed.notify_all();
        if (_watchdog.joinable()) {
            _watchdog.join();
        }
    }

    std::stop_token token() const noexcept { return _source.get_token(); }

  private:
    std::stop_source _source;
    std::mutex _mutex;
    std::condition_variable _changed;
    bool _finished = false;
    std::thread _watchdog;
};

} // namespace Ariadne::CdclBenchmark
#endif // ARIADNE_CDCL_BENCHMARK_DEADLINE_HPP
