/***************************************************************************
 *            cdcl/cdcl_solver.hpp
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

/** @file cdcl/cdcl_solver.hpp
 *  @brief CDCL solver search and theory integration interface.
 */

#ifndef ARIADNE_CDCL_SOLVER_HPP
#define ARIADNE_CDCL_SOLVER_HPP

#include <chrono>
#include <functional>
#include <optional>
#include <stop_token>
#include <vector>

#include "cdcl/cdcl_state.hpp"
#include "cdcl/cdcl_theory.hpp"

namespace Ariadne {

class ThreadPool;
class CdclClauseExchange;
class CdclWorkDistributor;

//! The complete-assignment callback must certify a model to return CERTIFIED.
//! REJECTED means proven infeasible; UNKNOWN means inconclusive.
enum class CdclCompletionStatus { CERTIFIED,
                                  REJECTED,
                                  UNKNOWN };
/** @brief Distinguish a certified satisfying assignment, unsatisfiability and inconclusive search. */
enum class CdclSolveStatus { SAT,
                             UNSAT,
                             UNKNOWN };

/** @brief Callback that validates whether a complete assignment is a model. */
using CdclCompletionCallback =
    std::function<CdclCompletionStatus(const CdclAssignment&)>;

//! Complete DPLL-style Boolean search with 1-UIP learning and backjumping.
//! The optional theory oracle may return only sound explanations for CONFLICT.
//! Without a theory oracle or completion callback this solves pure Boolean CNF.
class CdclSolver : protected CdclState {
  public:
    /** @brief Initialize a solver from a fixed Boolean formula and a learned-clause limit. */
    CdclSolver(SizeType variable_count,
               const std::vector<BooleanClause>& original_clauses,
               SizeType learned_clause_limit = std::numeric_limits<SizeType>::max());

    /** @brief Search for a model using optional theory consistency and completion checks. */
    CdclSolveStatus solve(
        CdclTheory* theory = nullptr,
        const CdclCompletionCallback& complete = {});

    /** @brief Solve pure CNF with cancellation and a rotated decision order.
     *  @details Cancellation returns UNKNOWN, never UNSAT. The solver is single-shot.
     */
    CdclSolveStatus solve_boolean(std::stop_token stop = {},
                                  SizeType decision_offset = 0u,
                                  Bool positive_first = false);

    /** @brief Return the current Boolean assignment after search. */
    CdclAssignment assignment() const;
    /** @brief Return counters collected during the solver's search. */
    const CdclStatistics& statistics() const { return _cdcl_statistics; }

  protected:
    // Provided for theory adapters requiring trail and decision-level order.
    using CdclState::_assignment;
    using CdclState::_cdcl_statistics;
    using CdclState::_trail;
    using CdclState::AssignmentInfo;
    using CdclState::ConflictAnalysis;

  private:
    friend class CdclClauseExchange;
    friend class CdclWorkDistributor;
    CdclWorkDistributor* _distributor = nullptr;
    //! Check the provenance of a clause in the restricted formula.
    bool _globally_derived(SizeType clause_index) const;
    //! Import globally derived clauses only at the root decision level.
    void _import_shared_clauses();

    CdclClauseExchange* _exchange = nullptr;
    SizeType _global_original_count = 0u;
    SizeType _exchange_job = 0u;
    SizeType _exchange_cursor = 0u;
    std::vector<unsigned char> _global_learned;

    /** @brief Describe whether recursive search succeeded or requires backjumping. */
    struct SearchOutcome {
        Bool found = false;
        std::optional<SizeType> backjump_level;
        Bool restart_at_root = false;
        /** @brief Represent a branch with no satisfying model. */
        static SearchOutcome exhausted() { return {}; }
        /** @brief Represent a branch containing a satisfying assignment. */
        static SearchOutcome satisfied() { return {true, std::nullopt}; }
        /** @brief Request a backjump to an earlier decision level. */
        static SearchOutcome backjump(SizeType level) { return {false, level}; }
        /** @brief Unwind all search frames after a donated cube is excluded. */
        static SearchOutcome restart() { return {false, std::nullopt, true}; }
    };

    /** @brief Search Boolean assignments with learning and backtracking. */
    SearchOutcome _search_boolean();
    /** @brief Analyze a Boolean or theory conflict and determine the backjump. */
    SearchOutcome _handle_conflict(SizeType clause_index, Bool theory_conflict);
    /** @brief Propagate a child search outcome toward its parent decision level. */
    std::optional<SearchOutcome> _propagate_child_outcome(
        const SearchOutcome& outcome, SizeType parent_level);

    /** @brief Choose the next variable in the configured cyclic decision order. */
    SizeType _select_decision_variable() const;

    std::stop_token _stop;
    SizeType _decision_offset = 0u;
    Bool _positive_first = false;
    CdclTheory* _theory = nullptr;
    CdclCompletionCallback _complete;
    Bool _encountered_unknown = false;
    Bool _already_solved = false;
};

/** @brief Additive diagnostics across all started CDCL searches, including cancelled ones.
 *  @details Construction includes prefix formula copying when applicable.
 *  Elapsed times are summed across searches, not CPU times; they can exceed
 *  overall wall time. Preparation, model extraction and destruction are not
 *  included. The longest search includes construction and solving.
 */
struct CdclWorkStatistics {
    SizeType searches = 0u;
    SizeType sat = 0u;
    SizeType unsat = 0u;
    SizeType unknown = 0u;
    SizeType decisions = 0u;
    SizeType propagations = 0u;
    SizeType conflicts = 0u;
    SizeType learned_clauses = 0u; //!< Locally learned, excluding imports.
    SizeType shared_published = 0u;
    SizeType shared_imported = 0u;
    SizeType shared_local = 0u;
    SizeType donated_exclusions = 0u;
    std::chrono::nanoseconds construction_time{};
    std::chrono::nanoseconds search_time{};
    std::chrono::nanoseconds longest_search_time{};

    /** @brief Accumulate a completed or interrupted search (not thread-safe). */
    void record(const CdclStatistics& statistics, CdclSolveStatus status,
                std::chrono::nanoseconds construction, std::chrono::nanoseconds search);
};

// Optional work outputs on parallel APIs are reset at entry and aggregated
// after each job. The caller must not access the output until return or share
// it across concurrent invocations. A null output disables timing/aggregation.
// A positive shared_clause_width enables an invocation-local, bounded exchange
// of globally derived clauses up to that many literals. Zero disables it.
// Import is at root only; no theory callbacks or sharing between invocations.

/** @brief Result of an independent pure-CNF portfolio search. */
struct CdclPortfolioResult {
    CdclSolveStatus status = CdclSolveStatus::UNKNOWN;
    CdclAssignment assignment;
    CdclStatistics statistics;
    std::optional<SizeType> winning_lane;
};

/** @brief Race complete independent CNF solvers on an existing Threading pool.
 *  @details Zero lanes uses pool capacity plus the calling thread. Each lane
 *  owns its trail, watches and learned clauses. Statistics describe only the
 *  winning lane; a cancelled portfolio has no winner. The formula must remain
 *  immutable until return. No theory callback is used.
 */
CdclPortfolioResult solve_cdcl_portfolio(
    ThreadPool& pool, SizeType variable_count,
    const std::vector<BooleanClause>& clauses, SizeType lanes = 0u,
    SizeType learned_clause_limit = std::numeric_limits<SizeType>::max(),
    std::stop_token stop = {}, CdclWorkStatistics* work = nullptr,
    SizeType shared_clause_width = 0u);

/** @brief Result of a disjoint decision-prefix search. */
struct CdclPartitionResult {
    CdclSolveStatus status = CdclSolveStatus::UNKNOWN;
    CdclAssignment assignment;
    SizeType partition_count = 0u;
    SizeType unsatisfiable_partitions = 0u;
    std::optional<SizeType> winning_partition;
};

/** @brief Search all assignments of the first split_depth variables as disjoint CNFs.
 *  @details Each of the 2^split_depth prefixes is a separate complete search.
 *  Workers dynamically acquire prefixes. A SAT model cancels other searches;
 *  UNSAT requires proof of every prefix. Cancellation without a conclusive
 *  result returns UNKNOWN. Zero lanes uses pool capacity plus the caller.
 *  A zero depth represents one unsplit search. Depth must not exceed the
 *  variable count and must be smaller than the bit width of SizeType.
 *  The input CNF must remain immutable until return. No theory callbacks or
 *  learned-clause sharing is enabled by default.
 */
CdclPartitionResult solve_cdcl_partitioned(
    ThreadPool& pool, SizeType variable_count,
    const std::vector<BooleanClause>& clauses, SizeType split_depth,
    SizeType lanes = 0u,
    SizeType learned_clause_limit = std::numeric_limits<SizeType>::max(),
    std::stop_token stop = {}, CdclWorkStatistics* work = nullptr,
    SizeType shared_clause_width = 0u);

/** @brief Result and preparation diagnostics for propagation-guided partitioning. */
struct CdclAdaptivePartitionResult {
    CdclSolveStatus status = CdclSolveStatus::UNKNOWN;
    CdclAssignment assignment;
    SizeType partition_count = 0u;          //!< Viable prefixes submitted to search.
    SizeType pruned_partitions = 0u;        //!< Prefixes refuted during preparation.
    SizeType unsatisfiable_partitions = 0u; //!< Scheduled prefixes proved UNSAT.
    SizeType propagation_probes = 0u;       //!< Number of preparation propagation calls.
    std::chrono::nanoseconds preparation_time{};
};

/** @brief Generate and solve disjoint, propagation-guided decision prefixes.
 *  @details Split the viable prefix with most unassigned variables until
 *  target_partitions is reached, a model is found, or all prefixes are refuted.
 *  Each child is checked by unit propagation before being retained. The target
 *  must be positive. The sequential preparation phase is included in total
 *  search time; its duration is also reported separately. A SAT model can be
 *  found during preparation, before any partitions are scheduled. Workers
 *  dynamically acquire retained prefixes. Cancellation returns UNKNOWN unless
 *  a conclusive result has already been established. No theory callbacks or
 *  clause sharing is enabled by default; input CNF must remain immutable until return.
 */
CdclAdaptivePartitionResult solve_cdcl_adaptive_partitioned(
    ThreadPool& pool, SizeType variable_count,
    const std::vector<BooleanClause>& clauses, SizeType target_partitions,
    SizeType lanes = 0u,
    SizeType learned_clause_limit = std::numeric_limits<SizeType>::max(),
    std::stop_token stop = {}, CdclWorkStatistics* work = nullptr,
    SizeType shared_clause_width = 0u);

/** @brief Result of demand-driven splitting of running pure-CNF searches. */
struct CdclDynamicPartitionResult {
    CdclSolveStatus status = CdclSolveStatus::UNKNOWN;
    CdclAssignment assignment;
    SizeType donations = 0u;
    SizeType started_jobs = 0u;
    SizeType unsatisfiable_jobs = 0u;
    SizeType inherited_clauses = 0u; //!< Sum of donor learned/exclusion clauses copied to recipients.
};

/** @brief Run CDCL with cooperative donation of decision cubes to idle lanes.
 *  @details Begin with one job. When queued plus running jobs are fewer than
 *  available lanes, an active solver may donate the opposite branch at a
 *  decision point. The recipient inherits the donor's current restricted
 *  formula and learned clauses, plus units for the donated cube. The donor
 *  adds the negation of the cube as a local exclusion and restarts at root,
 *  retaining its learned clauses. The resulting jobs have disjoint model
 *  spaces. At most max_donations splits occur (zero disables donation).
 *  UNSAT requires proof of all jobs; cancellation without a published model
 *  or complete exhaustion returns UNKNOWN. No cross-job clause exchange or
 *  theory callbacks are used. Zero lanes uses pool capacity plus the caller.
 */
CdclDynamicPartitionResult solve_cdcl_dynamic_partitioned(
    ThreadPool& pool, SizeType variable_count,
    const std::vector<BooleanClause>& clauses, SizeType max_donations,
    SizeType lanes = 0u,
    SizeType learned_clause_limit = std::numeric_limits<SizeType>::max(),
    std::stop_token stop = {}, CdclWorkStatistics* work = nullptr);

} // namespace Ariadne
#endif // ARIADNE_CDCL_SOLVER_HPP
