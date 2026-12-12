/***************************************************************************
 *            src/cdcl_solver.cpp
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

/** @file src/cdcl_solver.cpp
 *  @brief Implementation of conflict-driven Boolean search.
 */

#include "cdcl/cdcl_solver.hpp"

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <deque>
#include <memory>
#include <mutex>
#include <set>
#include <stdexcept>
#include <utility>

#include "threading/parallel_first.hpp"

namespace Ariadne {

// One exchange per top-level invocation. The append-only log has a fixed
// capacity; once full, later publications are ignored. Canonical keys prevent
// duplicate publication. Only proof-certified clauses enter the exchange.
class CdclClauseExchange {
  public:
    explicit CdclClauseExchange(SizeType width) : _width(width) {}

    SizeType width() const { return _width; }

    CdclSolveStatus solve(CdclSolver& solver, std::stop_token stop,
                          SizeType global_original_count, SizeType job,
                          SizeType offset = 0u, Bool positive_first = false) {
        solver._exchange = this;
        solver._global_original_count = global_original_count;
        solver._exchange_job = job;
        return solver.solve_boolean(stop, offset, positive_first);
    }

    bool publish(const BooleanClause& clause, SizeType job) {
        if (clause.empty() || clause.size() > _width) {
            return false;
        }
        std::vector<Int> key;
        key.reserve(clause.size());
        for (auto literal: clause) {
            key.push_back(literal.dimacs());
        }
        std::sort(key.begin(), key.end());
        key.erase(std::unique(key.begin(), key.end()), key.end());
        std::lock_guard lock(_mutex);
        if (_entries.size() >= 4096u || not _keys.insert(std::move(key)).second) {
            return false;
        }
        _entries.push_back({job, clause});
        return true;
    }

    std::vector<BooleanClause> read(SizeType& cursor, SizeType job) {
        std::vector<BooleanClause> result;
        std::lock_guard lock(_mutex);
        for (; cursor < _entries.size(); ++cursor) {
            if (_entries[cursor].job != job) {
                result.push_back(_entries[cursor].clause);
            }
        }
        return result;
    }

  private:
    struct Entry {
        SizeType job;
        BooleanClause clause;
    };
    SizeType _width;
    std::mutex _mutex;
    std::set<std::vector<Int>> _keys;
    std::vector<Entry> _entries;
};

// The scheduler owns whole jobs, not another solver's mutable trail.
class CdclWorkDistributor {
  public:
    using Formula = std::vector<BooleanClause>;

    CdclWorkDistributor(const Formula& original, SizeType lanes, SizeType limit)
        : _original(original), _lanes(lanes), _limit(limit) {
        // An empty optional denotes the initial job using the original CNF.
        _pending.emplace_back(std::nullopt);
        update_demand();
    }

    struct Job {
        std::optional<Formula> restricted;
    };

    std::optional<Job> take(std::stop_token stop) {
        // Register before locking, and unregister after releasing the lock.
        // Locking in the callback prevents a lost wake-up on cancellation.
        std::stop_callback wake(stop, [this] {
            std::lock_guard wake_lock(_mutex);
            _ready.notify_all();
        });
        std::unique_lock lock(_mutex);
        _ready.wait(lock, [&] {
            return stop.stop_requested() || not _pending.empty() || _active == 0u;
        });
        if (stop.stop_requested() || _pending.empty()) {
            return std::nullopt;
        }
        Job job{std::move(_pending.front())};
        _pending.pop_front();
        ++_active;
        ++_started;
        update_demand();
        return job;
    }

    const Formula& formula(const Job& job) const {
        return job.restricted ? *job.restricted : _original;
    }

    void finish(CdclSolveStatus status) {
        std::lock_guard lock(_mutex);
        --_active;
        if (status == CdclSolveStatus::UNSAT) {
            ++_unsatisfiable;
        }
        update_demand();
        _ready.notify_all();
    }

    bool try_donate(CdclSolver& solver, SizeType variable) {
        if (not _demand.load(std::memory_order_relaxed)) {
            return false;
        }
        std::lock_guard lock(_mutex);
        if (solver._stop.stop_requested() || _donations >= _limit ||
            _active + _pending.size() >= _lanes) {
            return false;
        }

        // All decision literals above root define the current node.
        // Implied literals are already consequences of the restricted CNF.
        BooleanClause cube;
        for (SizeType index: solver._trail) {
            const auto& assignment = solver._assignment[index];
            if (assignment.decision_level != 0u && not assignment.reason_clause) {
                cube.emplace_back(index, assignment.value == 1);
            }
        }
        cube.emplace_back(variable, not solver._positive_first);

        // Copy before adding the new exclusion. Older exclusions and learned
        // clauses are valid constraints/consequences of the donor's region.
        Formula child = solver._original_clauses;
        child.insert(child.end(), solver._learned_clauses.begin(), solver._learned_clauses.end());
        for (auto literal: cube) {
            child.push_back({literal});
        }
        const SizeType inherited = solver._learned_clauses.size();

        // Restrict the donor permanently, even across nonchronological
        // backjumps. Its old learning remains valid under strengthening.
        BooleanClause exclusion;
        exclusion.reserve(cube.size());
        for (auto literal: cube) {
            exclusion.push_back(-literal);
        }
        if (solver._decision_level() != 0u) {
            solver._backtrack_to_level(0u);
            ++solver._cdcl_statistics.boolean_backtracks;
        }
        solver._add_learned_clause(exclusion);
        ++solver._cdcl_statistics.donated_exclusions;

        _pending.emplace_back(std::move(child));
        ++_donations;
        _inherited += inherited;
        update_demand();
        _ready.notify_one();
        return true;
    }

    CdclSolveStatus solve(CdclSolver& solver, std::stop_token stop) {
        solver._distributor = this;
        return solver.solve_boolean(stop);
    }

    // Read only after every lane has joined.
    void summarize(CdclDynamicPartitionResult& result) const {
        result.donations = _donations;
        result.started_jobs = _started;
        result.unsatisfiable_jobs = _unsatisfiable;
        result.inherited_clauses = _inherited;
    }

  private:
    // Called with the queue lock held, or before the scheduler is published.
    void update_demand() {
        _demand.store(_donations < _limit && _active + _pending.size() < _lanes,
                      std::memory_order_relaxed);
    }

    const Formula& _original;
    const SizeType _lanes;
    const SizeType _limit;
    std::mutex _mutex;
    std::condition_variable _ready;
    std::deque<std::optional<Formula>> _pending;
    std::atomic<bool> _demand{false};
    SizeType _active = 0u;
    SizeType _started = 0u;
    SizeType _unsatisfiable = 0u;
    SizeType _donations = 0u;
    SizeType _inherited = 0u;
};

bool CdclSolver::_globally_derived(SizeType clause_index) const {
    if (clause_index < this->_original_clause_count()) {
        return clause_index < _global_original_count;
    }
    return _global_learned.at(clause_index - this->_original_clause_count()) != 0u;
}

void CdclSolver::_import_shared_clauses() {
    // At root, newly introduced units cannot be lost by a later backtrack.
    // Avoid duplicate imports of clauses already learned by this solver.
    for (const auto& clause: _exchange->read(_exchange_cursor, _exchange_job)) {
        const auto known = [&](const BooleanClause& existing) {
            return existing.size() == clause.size() &&
                   std::is_permutation(existing.begin(), existing.end(), clause.begin());
        };
        if (std::any_of(_learned_clauses.begin(), _learned_clauses.end(), known)) {
            continue;
        }
        this->_add_learned_clause(clause);
        _global_learned.push_back(1u);
        ++_cdcl_statistics.shared_clauses_imported;
    }
}

CdclSolver::CdclSolver(
    SizeType variable_count,
    const std::vector<BooleanClause>& original_clauses,
    SizeType learned_clause_limit)
    : CdclState(variable_count, original_clauses, learned_clause_limit) {} // CdclState validates every original literal before construction returns.

CdclAssignment CdclSolver::assignment() const {
    CdclAssignment result(_assignment.size());
    for (SizeType index = 0u; index < _assignment.size(); ++index) {
        if (_assignment[index].value >= 0) {
            result[index] = (_assignment[index].value == 1);
        }
    }
    return result;
}

CdclSolveStatus CdclSolver::solve(
    CdclTheory* theory, const CdclCompletionCallback& complete) {
    if (_already_solved) {
        throw std::logic_error("CdclSolver supports one solve per instance");
    }
    _already_solved = true;
    _theory = theory;
    _complete = complete;
    _encountered_unknown = false;

    SearchOutcome outcome;
    do {
        outcome = this->_search_boolean();
    } while (outcome.restart_at_root && not _stop.stop_requested());
    if (_stop.stop_requested()) {
        return CdclSolveStatus::UNKNOWN;
    }
    if (outcome.found) {
        return CdclSolveStatus::SAT;
    }
    return _encountered_unknown ? CdclSolveStatus::UNKNOWN
                                : CdclSolveStatus::UNSAT;
}

CdclSolveStatus CdclSolver::solve_boolean(
    std::stop_token stop, SizeType decision_offset, Bool positive_first) {
    if (_already_solved) {
        throw std::logic_error("CdclSolver supports one solve per instance");
    }
    _stop = stop;
    _decision_offset = _variable_count == 0u ? 0u : decision_offset % _variable_count;
    _positive_first = positive_first;
    return this->solve();
}

SizeType CdclSolver::_select_decision_variable() const {
    if (_decision_offset == 0u) {
        return this->_next_unassigned_variable();
    }
    for (SizeType i = _decision_offset; i < _variable_count; ++i) {
        if (_assignment[i].value < 0) {
            return i;
        }
    }
    for (SizeType i = 0u; i < _decision_offset; ++i) {
        if (_assignment[i].value < 0) {
            return i;
        }
    }
    return _variable_count;
}

CdclSolver::SearchOutcome CdclSolver::_handle_conflict(
    SizeType clause_index, Bool theory_conflict) {
    if (this->_decision_level() == 0u) {
        if (not theory_conflict) {
            _last_boolean_conflict_clause.reset();
        }
        return SearchOutcome::exhausted();
    }

    SizeType conflict_level = this->_decision_level();
    std::vector<SizeType> proof_sources;
    ConflictAnalysis analysis = this->_analyze_boolean_conflict(
        clause_index, _exchange != nullptr ? &proof_sources : nullptr);
    ++_cdcl_statistics.boolean_conflicts_analyzed;
    _cdcl_statistics.learned_clause_literals += analysis.learned_clause.size();
    _cdcl_statistics.last_learned_clause_literals = analysis.learned_clause.size();
    _cdcl_statistics.last_learned_current_level_literals =
        this->_current_level_literal_count(analysis.learned_clause);
    _cdcl_statistics.last_backjump_level = analysis.backjump_level;

    bool globally_derived = false;
    if (_exchange != nullptr) {
        globally_derived = std::all_of(proof_sources.begin(), proof_sources.end(),
                                       [this](SizeType source) { return this->_globally_derived(source); });
    }
    SizeType learned_index = this->_add_learned_clause(analysis.learned_clause);
    if (_exchange != nullptr) {
        _global_learned.push_back(globally_derived ? 1u : 0u);
        if (analysis.learned_clause.size() <= _exchange->width()) {
            if (not globally_derived) {
                ++_cdcl_statistics.shared_clauses_local;
            } else if (_exchange->publish(analysis.learned_clause, _exchange_job)) {
                ++_cdcl_statistics.shared_clauses_published;
            }
        }
    }
    if (not theory_conflict) {
        _last_boolean_conflict_clause.reset();
    }
    if (analysis.backjump_level + 1u < conflict_level) {
        ++_cdcl_statistics.nonchronological_backjumps;
    }
    this->_backtrack_to_level(analysis.backjump_level);
    ++_cdcl_statistics.boolean_backtracks;
    this->_maybe_prune_learned_clauses(learned_index);
    return SearchOutcome::backjump(analysis.backjump_level);
}

std::optional<CdclSolver::SearchOutcome> CdclSolver::_propagate_child_outcome(
    const SearchOutcome& outcome, SizeType parent_level) {
    if (_stop.stop_requested()) {
        return SearchOutcome::exhausted();
    }
    if (outcome.found || outcome.restart_at_root) {
        return outcome;
    }
    if (outcome.backjump_level.has_value()) {
        if (*outcome.backjump_level < parent_level) {
            return outcome;
        }
        return this->_search_boolean();
    }
    return std::nullopt;
}

CdclSolver::SearchOutcome CdclSolver::_search_boolean() {
    if (_stop.stop_requested()) {
        return SearchOutcome::exhausted();
    }
    if (_exchange != nullptr && this->_decision_level() == 0u) {
        this->_import_shared_clauses();
    }
    if (not this->_unit_propagate()) {
        return this->_handle_conflict(*_last_boolean_conflict_clause, false);
    }

    if (_stop.stop_requested()) {
        return SearchOutcome::exhausted();
    }
    SizeType variable = this->_select_decision_variable();
    if (_theory != nullptr) {
        CdclAssignment current = this->assignment();
        CdclTheoryFeedback feedback = _theory->check_partial(current);
        validate_cdcl_theory_feedback(feedback, current);
        if (feedback.status() == CdclTheoryStatus::CONFLICT) {
            SizeType index = this->_add_learned_clause(feedback.explanation(), true);
            return this->_handle_conflict(index, true);
        }
        if (feedback.status() == CdclTheoryStatus::UNKNOWN) {
            _encountered_unknown = true;
        }
    }

    if (variable == _variable_count) {
        CdclCompletionStatus complete = _complete
                                          ? _complete(this->assignment())
                                          : CdclCompletionStatus::CERTIFIED;
        if (complete == CdclCompletionStatus::CERTIFIED) {
            return SearchOutcome::satisfied();
        }
        if (complete == CdclCompletionStatus::UNKNOWN) {
            _encountered_unknown = true;
        }
        return SearchOutcome::exhausted();
    }

    if (_distributor != nullptr && _distributor->try_donate(*this, variable)) {
        return SearchOutcome::restart();
    }

    ++_cdcl_statistics.boolean_decisions;
    SizeType parent_level = this->_decision_level();

    this->_push_decision_level();
    this->_assign_literal(BooleanLiteral(variable, _positive_first));
    SearchOutcome first = this->_search_boolean();
    if (auto outcome = this->_propagate_child_outcome(first, parent_level);
        outcome.has_value()) {
        return *outcome;
    }

    this->_backtrack_to_level(parent_level);
    ++_cdcl_statistics.boolean_backtracks;
    this->_push_decision_level();
    this->_assign_literal(BooleanLiteral(variable, not _positive_first));
    SearchOutcome second = this->_search_boolean();
    if (auto outcome = this->_propagate_child_outcome(second, parent_level);
        outcome.has_value()) {
        return *outcome;
    }

    this->_backtrack_to_level(parent_level);
    ++_cdcl_statistics.boolean_backtracks;
    return SearchOutcome::exhausted();
}

void CdclWorkStatistics::record(
    const CdclStatistics& statistics, CdclSolveStatus status,
    std::chrono::nanoseconds construction, std::chrono::nanoseconds search) {
    ++searches;
    if (status == CdclSolveStatus::SAT) {
        ++sat;
    } else if (status == CdclSolveStatus::UNSAT) {
        ++unsat;
    } else {
        ++unknown;
    }
    decisions += statistics.boolean_decisions;
    propagations += statistics.boolean_propagations;
    conflicts += statistics.boolean_conflicts;
    learned_clauses += statistics.learned_clauses - statistics.shared_clauses_imported - statistics.donated_exclusions;
    donated_exclusions += statistics.donated_exclusions;
    shared_published += statistics.shared_clauses_published;
    shared_imported += statistics.shared_clauses_imported;
    shared_local += statistics.shared_clauses_local;
    construction_time += construction;
    search_time += search;
    longest_search_time = std::max(longest_search_time, construction + search);
}

namespace {

// No clock calls or synchronization in the ordinary, uninstrumented path.
// Record once per search, not per decision or propagation.
class WorkRecorder {
  public:
    using Clock = std::chrono::steady_clock;

    explicit WorkRecorder(CdclWorkStatistics* output) : _output(output) {
        if (_output != nullptr) {
            *_output = {};
        }
    }

    Clock::time_point stamp() const {
        return _output != nullptr ? Clock::now() : Clock::time_point{};
    }

    void record(const CdclSolver& solver, CdclSolveStatus status,
                Clock::time_point start, Clock::time_point search_start) {
        if (_output != nullptr) {
            const auto finish = Clock::now();
            const auto construction = std::chrono::duration_cast<std::chrono::nanoseconds>(search_start - start);
            const auto search = std::chrono::duration_cast<std::chrono::nanoseconds>(finish - search_start);
            std::lock_guard lock(_mutex);
            _output->record(solver.statistics(), status, construction, search);
        }
    }

  private:
    CdclWorkStatistics* _output;
    std::mutex _mutex;
};

} // namespace

CdclPortfolioResult solve_cdcl_portfolio(
    ThreadPool& pool, SizeType variable_count,
    const std::vector<BooleanClause>& clauses, SizeType lanes,
    SizeType learned_clause_limit, std::stop_token stop, CdclWorkStatistics* work, SizeType shared_clause_width) {
    WorkRecorder recorder(work);
    std::unique_ptr<CdclClauseExchange> exchange;
    if (shared_clause_width != 0u) {
        exchange = std::make_unique<CdclClauseExchange>(shared_clause_width);
    }
    const SizeType available = pool.num_threads() + 1u;
    const SizeType count = lanes == 0u ? available : std::min(lanes, available);
    auto winner = parallel_first_result(
        pool, count,
        [&](SizeType lane, std::stop_token token) -> std::optional<CdclPortfolioResult> {
            const auto start = recorder.stamp();
            CdclSolver solver(variable_count, clauses, learned_clause_limit);
            const auto search_start = recorder.stamp();
            const auto status = exchange
                                  ? exchange->solve(solver, token, clauses.size(), lane, lane / 2u, lane % 2u != 0u)
                                  : solver.solve_boolean(token, lane / 2u, lane % 2u != 0u);
            recorder.record(solver, status, start, search_start);
            if (status == CdclSolveStatus::UNKNOWN) {
                return std::nullopt;
            }
            CdclAssignment model;
            if (status == CdclSolveStatus::SAT) {
                model = solver.assignment();
            }
            return CdclPortfolioResult{status, std::move(model), solver.statistics(), lane};
        },
        count, stop);
    return winner ? std::move(*winner) : CdclPortfolioResult{};
}

CdclPartitionResult solve_cdcl_partitioned(
    ThreadPool& pool, SizeType variable_count,
    const std::vector<BooleanClause>& clauses, SizeType split_depth,
    SizeType lanes, SizeType learned_clause_limit, std::stop_token stop, CdclWorkStatistics* work, SizeType shared_clause_width) {
    WorkRecorder recorder(work);
    std::unique_ptr<CdclClauseExchange> exchange;
    if (shared_clause_width != 0u) {
        exchange = std::make_unique<CdclClauseExchange>(shared_clause_width);
    }
    if (split_depth > variable_count ||
        split_depth >= std::numeric_limits<SizeType>::digits) {
        throw std::invalid_argument("Invalid CDCL partition depth");
    }
    const SizeType count = SizeType{1u} << split_depth;
    std::atomic<SizeType> unsatisfiable{0u};
    struct Witness {
        CdclAssignment assignment;
        SizeType partition;
    };
    auto winner = parallel_first_result(
        pool, count,
        [&](SizeType partition, std::stop_token token) -> std::optional<Witness> {
            // Assumptions are root unit clauses in a private formula. Only
            // clauses proved without local premises are eligible for exchange.
            const auto start = recorder.stamp();
            auto restricted = clauses;
            for (SizeType variable = 0u; variable < split_depth; ++variable) {
                const Bool positive = ((partition >> (split_depth - 1u - variable)) & 1u) != 0u;
                restricted.push_back({BooleanLiteral(variable, positive)});
            }
            CdclSolver solver(variable_count, restricted, learned_clause_limit);
            const auto search_start = recorder.stamp();
            const auto status = exchange
                                  ? exchange->solve(solver, token, clauses.size(), partition)
                                  : solver.solve_boolean(token);
            recorder.record(solver, status, start, search_start);
            if (status == CdclSolveStatus::SAT) {
                return Witness{solver.assignment(), partition};
            }
            if (status == CdclSolveStatus::UNSAT) {
                unsatisfiable.fetch_add(1u, std::memory_order_relaxed);
            }
            return std::nullopt;
        },
        lanes, stop);
    CdclPartitionResult result;
    result.partition_count = count;
    result.unsatisfiable_partitions = unsatisfiable.load(std::memory_order_relaxed);
    if (winner) {
        result.status = CdclSolveStatus::SAT;
        result.assignment = std::move(winner->assignment);
        result.winning_partition = winner->partition;
    } else if (result.unsatisfiable_partitions == count) {
        result.status = CdclSolveStatus::UNSAT;
    }
    return result;
}

namespace {

// Copy the mutable propagation state while retaining the immutable CNF.
// Probes never learn clauses; their decisions form disjoint search prefixes.
class PartitionProbe : private CdclState {
  public:
    PartitionProbe(SizeType variables, const std::vector<BooleanClause>& clauses)
        : CdclState(variables, clauses, 0u) {}

    bool propagate() { return this->_unit_propagate(); }

    bool branch(BooleanLiteral literal) {
        this->_push_decision_level();
        this->_assign_literal(literal);
        return this->_unit_propagate();
    }

    SizeType next_variable() const { return this->_next_unassigned_variable(); }
    SizeType remaining() const { return _variable_count - _trail.size(); }

    CdclAssignment model() const {
        CdclAssignment result(_variable_count);
        for (SizeType i = 0u; i < _variable_count; ++i) {
            if (_assignment[i].value >= 0) {
                result[i] = (_assignment[i].value == 1);
            }
        }
        return result;
    }
};

struct PartitionPrefix {
    std::vector<BooleanLiteral> decisions;
    std::unique_ptr<PartitionProbe> probe;
};

} // namespace

CdclAdaptivePartitionResult solve_cdcl_adaptive_partitioned(
    ThreadPool& pool, SizeType variable_count,
    const std::vector<BooleanClause>& clauses, SizeType target_partitions,
    SizeType lanes, SizeType learned_clause_limit, std::stop_token stop, CdclWorkStatistics* work, SizeType shared_clause_width) {
    WorkRecorder recorder(work);
    std::unique_ptr<CdclClauseExchange> exchange;
    if (shared_clause_width != 0u) {
        exchange = std::make_unique<CdclClauseExchange>(shared_clause_width);
    }
    if (target_partitions == 0u) {
        throw std::invalid_argument("CDCL target partition count must be positive");
    }
    CdclAdaptivePartitionResult result;
    const auto preparation_start = std::chrono::steady_clock::now();
    std::vector<PartitionPrefix> frontier;
    const auto finish_preparation = [&] {
        // Release all preparation states, also on early termination.
        for (auto& prefix: frontier) {
            prefix.probe.reset();
        }
        result.preparation_time = std::chrono::duration_cast<std::chrono::nanoseconds>(
            std::chrono::steady_clock::now() - preparation_start);
    };
    if (stop.stop_requested()) {
        finish_preparation();
        return result;
    }

    auto root = std::make_unique<PartitionProbe>(variable_count, clauses);
    ++result.propagation_probes;
    const bool root_consistent = root->propagate();
    if (stop.stop_requested()) {
        root.reset();
        finish_preparation();
        return result;
    }
    if (not root_consistent) {
        ++result.pruned_partitions;
        result.status = CdclSolveStatus::UNSAT;
    } else if (root->remaining() == 0u) {
        result.status = CdclSolveStatus::SAT;
        result.assignment = root->model();
    } else {
        frontier.push_back({{}, std::move(root)});
    }
    root.reset();

    while (result.status == CdclSolveStatus::UNKNOWN && not frontier.empty() &&
           frontier.size() < target_partitions && not stop.stop_requested()) {
        const auto best = std::max_element(
            frontier.begin(), frontier.end(),
            [](const PartitionPrefix& lhs, const PartitionPrefix& rhs) {
                return lhs.probe->remaining() < rhs.probe->remaining();
            });
        auto parent = std::move(*best);
        frontier.erase(best);
        const SizeType variable = parent.probe->next_variable();
        auto positive = std::make_unique<PartitionProbe>(*parent.probe);

        for (bool polarity: {false, true}) {
            if (stop.stop_requested()) {
                break;
            }
            auto child = polarity ? std::move(positive) : std::move(parent.probe);
            const BooleanLiteral decision(variable, polarity);
            ++result.propagation_probes;
            const bool consistent = child->branch(decision);
            if (stop.stop_requested()) {
                break;
            }
            if (not consistent) {
                ++result.pruned_partitions;
            } else if (child->remaining() == 0u) {
                result.status = CdclSolveStatus::SAT;
                result.assignment = child->model();
                break;
            } else {
                auto decisions = parent.decisions;
                decisions.push_back(decision);
                frontier.push_back({std::move(decisions), std::move(child)});
            }
        }
    }

    if (result.status == CdclSolveStatus::UNKNOWN && not stop.stop_requested() &&
        frontier.empty()) {
        result.status = CdclSolveStatus::UNSAT;
    }
    finish_preparation();
    if (result.status != CdclSolveStatus::UNKNOWN || stop.stop_requested()) {
        return result;
    }

    result.partition_count = frontier.size();
    std::atomic<SizeType> unsatisfiable{0u};
    auto winner = parallel_first_result(
        pool, frontier.size(),
        [&](SizeType index, std::stop_token token) -> std::optional<CdclAssignment> {
            const auto start = recorder.stamp();
            auto restricted = clauses;
            for (auto literal: frontier[index].decisions) {
                restricted.push_back({literal});
            }
            CdclSolver solver(variable_count, restricted, learned_clause_limit);
            const auto search_start = recorder.stamp();
            const auto status = exchange
                                  ? exchange->solve(solver, token, clauses.size(), index)
                                  : solver.solve_boolean(token);
            recorder.record(solver, status, start, search_start);
            if (status == CdclSolveStatus::SAT) {
                return solver.assignment();
            }
            if (status == CdclSolveStatus::UNSAT) {
                unsatisfiable.fetch_add(1u, std::memory_order_relaxed);
            }
            return std::nullopt;
        },
        lanes, stop);
    result.unsatisfiable_partitions = unsatisfiable.load(std::memory_order_relaxed);
    if (winner) {
        result.status = CdclSolveStatus::SAT;
        result.assignment = std::move(*winner);
    } else if (result.unsatisfiable_partitions == result.partition_count) {
        result.status = CdclSolveStatus::UNSAT;
    }
    return result;
}

CdclDynamicPartitionResult solve_cdcl_dynamic_partitioned(
    ThreadPool& pool, SizeType variable_count,
    const std::vector<BooleanClause>& clauses, SizeType max_donations,
    SizeType lanes, SizeType learned_clause_limit, std::stop_token stop,
    CdclWorkStatistics* work) {
    WorkRecorder recorder(work);
    const SizeType available = pool.num_threads() + 1u;
    const SizeType count = lanes == 0u ? available : std::min(lanes, available);
    CdclWorkDistributor distributor(clauses, count, max_donations);

    auto winner = parallel_first_result(
        pool, count,
        [&](SizeType, std::stop_token token) -> std::optional<CdclAssignment> {
            while (auto job = distributor.take(token)) {
                const auto start = recorder.stamp();
                CdclSolver solver(variable_count, distributor.formula(*job), learned_clause_limit);
                const auto search_start = recorder.stamp();
                const auto status = distributor.solve(solver, token);
                recorder.record(solver, status, start, search_start);
                if (status == CdclSolveStatus::SAT) {
                    auto model = solver.assignment();
                    distributor.finish(status);
                    return model;
                }
                distributor.finish(status);
            }
            return std::nullopt;
        },
        count, stop);

    CdclDynamicPartitionResult result;
    distributor.summarize(result);
    if (winner) {
        result.status = CdclSolveStatus::SAT;
        result.assignment = std::move(*winner);
    } else if (result.unsatisfiable_jobs == result.donations + 1u) {
        result.status = CdclSolveStatus::UNSAT;
    }
    return result;
}

} // namespace Ariadne
