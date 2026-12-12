/***************************************************************************
 *            tests/test_cdcl_solver.cpp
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

/** @file tests/test_cdcl_solver.cpp
 *  @brief Ariadne CDCL regression tests.
 */

#include <cstdint>
#include <stdexcept>
#include <vector>

#include "cdcl/cdcl_solver.hpp"
#include "logging/test_runner.hpp"
#include "threading/thread_manager.hpp"
#include "threading/thread_pool.hpp"

#include "ariadne-testing.hpp"

using namespace Ariadne;

namespace {
using Clause = BooleanClause;
class ExclusionTheory : public CdclTheory {
  public:
    CdclTheoryFeedback check_partial(const CdclAssignment &assignment) override {
        if (assignment[0] == std::optional<Bool>(true)) {
            return CdclTheoryFeedback::conflict({BooleanLiteral(0, false)});
        }
        return CdclTheoryFeedback::consistent();
    }
};
class UnknownTheory : public CdclTheory {
  public:
    CdclTheoryFeedback check_partial(const CdclAssignment &) override {
        return CdclTheoryFeedback::unknown();
    }
};
// The theory requires x0 OR x2, independently of x1. A conflict at
// level three must jump past x1 and assert x2 at level one.
class DisjunctionTheory : public CdclTheory {
  public:
    CdclTheoryFeedback check_partial(const CdclAssignment &assignment) override {
        if (assignment[0] == std::optional<Bool>(false) and assignment[2] == std::optional<Bool>(false)) {
            return CdclTheoryFeedback::conflict({BooleanLiteral(0u), BooleanLiteral(2u)});
        }
        return CdclTheoryFeedback::consistent();
    }
};
} // namespace
class TestCdclSolver : public Ariadne::Testing::ContextFixture {
  public:
    using ContextFixture::ContextFixture;

    Void test_cdcl_portfolio() {
        // This formula previously watched x1 twice and could reach a conflict
        // with two occurrences of the same unreasoned decision literal.
        const std::vector<Clause> repeated{
            {BooleanLiteral(1u), BooleanLiteral(1u), BooleanLiteral(0u)}
        };
        CdclSolver sequential(2u, repeated);
        ARIADNE_TESTING_PROVE(sequential.solve() == CdclSolveStatus::SAT);
        const auto repeated_model = sequential.assignment();
        ARIADNE_TESTING_PROVE(repeated_model == CdclAssignment({false, true}));
        for (SizeType workers: {0u, 3u}) {
            ARIADNE_TESTING_NOTE("Portfolio pool workers: " << workers);
            ThreadPool pool(workers);
            ARIADNE_TESTING_PROVE(pool.num_threads() == workers);
            for (SizeType seed = 0u; seed < 128u; ++seed) {
                std::vector<Clause> clauses;
                for (SizeType j = 0u; j < 9u; ++j) {
                    SizeType code = (seed * 29u + j * 17u + seed * j * 3u) % 512u;
                    Clause clause;
                    for (SizeType k = 0u; k < 3u; ++k) {
                        clause.emplace_back((code >> (3u * k)) % 4u,
                                            ((code >> (3u * k + 2u)) & 1u) != 0u);
                    }
                    clauses.push_back(clause);
                }
                Bool expected_sat = false;
                for (SizeType bits = 0u; bits < 16u; ++bits) {
                    Bool all = true;
                    for (const auto &clause: clauses) {
                        Bool any = false;
                        for (auto literal: clause) {
                            any = any or ((((bits >> literal.variable()) & 1u) != 0u) == literal.positive());
                        }
                        all = all and any;
                    }
                    expected_sat = expected_sat or all;
                }
                const auto result = solve_cdcl_portfolio(pool, 4u, clauses);
                ARIADNE_TESTING_PROVE(result.status == (expected_sat ? CdclSolveStatus::SAT : CdclSolveStatus::UNSAT));
                ARIADNE_TESTING_PROVE(result.winning_lane.has_value());
                if (expected_sat) {
                    ARIADNE_TESTING_PROVE(result.assignment.size() == 4u);
                    for (const auto &clause: clauses) {
                        Bool any = false;
                        for (auto literal: clause) {
                            any = any or (result.assignment[literal.variable()] == std::optional<Bool>(literal.positive()));
                        }
                        ARIADNE_TESTING_PROVE(any);
                    }
                } else {
                    ARIADNE_TESTING_PROVE(result.assignment.empty());
                }
                const auto dynamic = solve_cdcl_dynamic_partitioned(pool, 4u, clauses, 8u);
                ARIADNE_TESTING_PROVE(dynamic.status == (expected_sat ? CdclSolveStatus::SAT : CdclSolveStatus::UNSAT));
                ARIADNE_TESTING_PROVE(dynamic.donations <= 8u);
                if (expected_sat) {
                    ARIADNE_TESTING_PROVE(dynamic.assignment.size() == 4u);
                    for (const auto &clause: clauses) {
                        Bool any = false;
                        for (auto literal: clause) {
                            any = any or (dynamic.assignment[literal.variable()] == std::optional<Bool>(literal.positive()));
                        }
                        ARIADNE_TESTING_PROVE(any);
                    }
                } else {
                    ARIADNE_TESTING_PROVE(dynamic.unsatisfiable_jobs == dynamic.donations + 1u);
                    ARIADNE_TESTING_PROVE(dynamic.assignment.empty());
                }
                for (SizeType depth: {1u, 3u}) {
                    const auto partitioned = solve_cdcl_partitioned(pool, 4u, clauses, depth);
                    ARIADNE_TESTING_PROVE(partitioned.status == (expected_sat ? CdclSolveStatus::SAT : CdclSolveStatus::UNSAT));
                    if (expected_sat) {
                        ARIADNE_TESTING_PROVE(partitioned.assignment.size() == 4u);
                        for (const auto &clause: clauses) {
                            Bool any = false;
                            for (auto literal: clause) {
                                any = any or (partitioned.assignment[literal.variable()] == std::optional<Bool>(literal.positive()));
                            }
                            ARIADNE_TESTING_PROVE(any);
                        }
                    } else {
                        ARIADNE_TESTING_PROVE(partitioned.unsatisfiable_partitions == partitioned.partition_count);
                        ARIADNE_TESTING_PROVE(partitioned.assignment.empty());
                    }
                }
                // Run the same truth-table oracle with clause sharing enabled.
                for (SizeType strategy: {0u, 1u, 2u}) {
                    CdclSolveStatus shared_status;
                    CdclAssignment shared_model;
                    if (strategy == 0u) {
                        auto shared = solve_cdcl_portfolio(pool, 4u, clauses, 0u,
                                                           std::numeric_limits<SizeType>::max(), {}, nullptr, 3u);
                        shared_status = shared.status;
                        shared_model = std::move(shared.assignment);
                    } else if (strategy == 1u) {
                        auto shared = solve_cdcl_partitioned(pool, 4u, clauses, 2u, 0u,
                                                             std::numeric_limits<SizeType>::max(), {}, nullptr, 3u);
                        shared_status = shared.status;
                        shared_model = std::move(shared.assignment);
                    } else {
                        auto shared = solve_cdcl_adaptive_partitioned(pool, 4u, clauses, 3u, 0u,
                                                                      std::numeric_limits<SizeType>::max(), {}, nullptr, 3u);
                        shared_status = shared.status;
                        shared_model = std::move(shared.assignment);
                    }
                    ARIADNE_TESTING_PROVE(shared_status == (expected_sat ? CdclSolveStatus::SAT : CdclSolveStatus::UNSAT));
                    if (expected_sat) {
                        ARIADNE_TESTING_PROVE(shared_model.size() == 4u);
                        for (const auto &clause: clauses) {
                            Bool any = false;
                            for (auto literal: clause) {
                                any = any or (shared_model[literal.variable()] == std::optional<Bool>(literal.positive()));
                            }
                            ARIADNE_TESTING_PROVE(any);
                        }
                    } else {
                        ARIADNE_TESTING_PROVE(shared_model.empty());
                    }
                }
                for (SizeType target: {1u, 3u, 8u}) {
                    const auto adaptive = solve_cdcl_adaptive_partitioned(pool, 4u, clauses, target);
                    ARIADNE_TESTING_PROVE(adaptive.status == (expected_sat ? CdclSolveStatus::SAT : CdclSolveStatus::UNSAT));
                    if (expected_sat) {
                        ARIADNE_TESTING_PROVE(adaptive.assignment.size() == 4u);
                        for (const auto &clause: clauses) {
                            Bool any = false;
                            for (auto literal: clause) {
                                any = any or (adaptive.assignment[literal.variable()] == std::optional<Bool>(literal.positive()));
                            }
                            ARIADNE_TESTING_PROVE(any);
                        }
                    } else {
                        ARIADNE_TESTING_PROVE(adaptive.unsatisfiable_partitions == adaptive.partition_count);
                        ARIADNE_TESTING_PROVE(adaptive.assignment.empty());
                    }
                }
            }
            const std::vector<Clause> empty;
            const std::vector<Clause> contradiction{{}};
            ARIADNE_TESTING_PROVE(solve_cdcl_portfolio(pool, 0u, empty).status == CdclSolveStatus::SAT);
            ARIADNE_TESTING_PROVE(solve_cdcl_portfolio(pool, 0u, contradiction).status == CdclSolveStatus::UNSAT);
            std::stop_source stop;
            stop.request_stop();
            const auto cancelled = solve_cdcl_portfolio(pool, 1u, empty, 0u,
                                                        std::numeric_limits<SizeType>::max(), stop.get_token());
            ARIADNE_TESTING_PROVE(cancelled.status == CdclSolveStatus::UNKNOWN);
            ARIADNE_TESTING_PROVE(not cancelled.winning_lane.has_value());
            CdclSolver cancelled_solver(1u, empty);
            ARIADNE_TESTING_PROVE(cancelled_solver.solve_boolean(stop.get_token()) == CdclSolveStatus::UNKNOWN);
            CdclSolver positive_solver(2u, empty);
            ARIADNE_TESTING_PROVE(positive_solver.solve_boolean({}, 1u, true) == CdclSolveStatus::SAT);
            const auto positive_model = positive_solver.assignment();
            ARIADNE_TESTING_PROVE(positive_model == CdclAssignment({true, true}));
        }
    }

    Void test_cdcl_partitioned() {
        for (SizeType workers: {0u, 3u}) {
            ThreadPool pool(workers);
            for (SizeType depth: {0u, 1u, 2u, 4u}) {
                // All earlier prefixes can be UNSAT; a single SAT prefix must
                // still win, and its model must satisfy the original formula.
                const std::vector<Clause> last_prefix{
                    {BooleanLiteral(0u)}, {BooleanLiteral(1u)}, {BooleanLiteral(2u)}, {BooleanLiteral(3u)}};
                const auto sat = solve_cdcl_partitioned(pool, 4u, last_prefix, depth);
                ARIADNE_TESTING_PROVE(sat.status == CdclSolveStatus::SAT);
                ARIADNE_TESTING_PROVE(sat.assignment == CdclAssignment({true, true, true, true}));
                ARIADNE_TESTING_PROVE(sat.partition_count == (SizeType{1u} << depth));
                ARIADNE_TESTING_PROVE(sat.winning_partition == sat.partition_count - 1u);
                ARIADNE_TESTING_PROVE(sat.unsatisfiable_partitions < sat.partition_count);

                // No root contradiction: the four clauses exhaust all
                // assignments of two variables in every prefix.
                const std::vector<Clause> unsat_formula{
                    {BooleanLiteral(0u), BooleanLiteral(1u)},
                    {BooleanLiteral(0u, false), BooleanLiteral(1u)},
                    {BooleanLiteral(0u), BooleanLiteral(1u, false)},
                    {BooleanLiteral(0u, false), BooleanLiteral(1u, false)}
                };
                const auto unsat = solve_cdcl_partitioned(pool, 4u, unsat_formula, depth);
                ARIADNE_TESTING_PROVE(unsat.status == CdclSolveStatus::UNSAT);
                ARIADNE_TESTING_PROVE(unsat.unsatisfiable_partitions == unsat.partition_count);
                ARIADNE_TESTING_PROVE(unsat.assignment.empty());
                ARIADNE_TESTING_PROVE(not unsat.winning_partition.has_value());
            }
            const std::vector<Clause> empty;
            const auto zero = solve_cdcl_partitioned(pool, 0u, empty, 0u);
            ARIADNE_TESTING_PROVE(zero.status == CdclSolveStatus::SAT);
            ARIADNE_TESTING_PROVE(zero.assignment.empty());
            ARIADNE_TESTING_EXPECT_THROWS(std::invalid_argument, solve_cdcl_partitioned(pool, 0u, empty, 1u));
            ARIADNE_TESTING_EXPECT_THROWS(std::invalid_argument,
                                          solve_cdcl_partitioned(pool, std::numeric_limits<SizeType>::digits, empty,
                                                                 std::numeric_limits<SizeType>::digits));
            std::stop_source stop;
            stop.request_stop();
            const auto cancelled = solve_cdcl_partitioned(pool, 4u, empty, 4u, 0u,
                                                          std::numeric_limits<SizeType>::max(), stop.get_token());
            ARIADNE_TESTING_PROVE(cancelled.status == CdclSolveStatus::UNKNOWN);
            ARIADNE_TESTING_PROVE(cancelled.unsatisfiable_partitions == 0u);
            ARIADNE_TESTING_PROVE(not cancelled.winning_partition.has_value());
        }
    }

    Void test_cdcl_adaptive_partitioned() {
        for (SizeType workers: {0u, 3u}) {
            ThreadPool pool(workers);
            const std::vector<Clause> empty;
            const auto zero = solve_cdcl_adaptive_partitioned(pool, 0u, empty, 8u);
            ARIADNE_TESTING_PROVE(zero.status == CdclSolveStatus::SAT);
            ARIADNE_TESTING_PROVE(zero.assignment.empty());
            ARIADNE_TESTING_PROVE(zero.partition_count == 0u);
            ARIADNE_TESTING_PROVE(zero.propagation_probes == 1u);
            const std::vector<Clause> contradiction{{}};
            const auto root_unsat = solve_cdcl_adaptive_partitioned(pool, 0u, contradiction, 8u);
            ARIADNE_TESTING_PROVE(root_unsat.status == CdclSolveStatus::UNSAT);
            ARIADNE_TESTING_PROVE(root_unsat.pruned_partitions == 1u);
            ARIADNE_TESTING_PROVE(root_unsat.partition_count == 0u);

            // x0=false is refuted by propagation, x0=true leaves x1 free.
            // A second split produces a complete satisfying assignment.
            const std::vector<Clause> forced{
                {BooleanLiteral(0u), BooleanLiteral(1u)},
                {BooleanLiteral(0u), BooleanLiteral(1u, false)}
            };
            const auto early = solve_cdcl_adaptive_partitioned(pool, 2u, forced, 4u);
            ARIADNE_TESTING_PROVE(early.status == CdclSolveStatus::SAT);
            ARIADNE_TESTING_PROVE(early.assignment == CdclAssignment({true, false}));
            ARIADNE_TESTING_PROVE(early.pruned_partitions == 1u);
            ARIADNE_TESTING_PROVE(early.partition_count == 0u);

            const std::vector<Clause> unsat_formula{
                {BooleanLiteral(0u), BooleanLiteral(1u)},
                {BooleanLiteral(0u, false), BooleanLiteral(1u)},
                {BooleanLiteral(0u), BooleanLiteral(1u, false)},
                {BooleanLiteral(0u, false), BooleanLiteral(1u, false)}
            };
            const auto exhausted = solve_cdcl_adaptive_partitioned(pool, 2u, unsat_formula, 8u);
            ARIADNE_TESTING_PROVE(exhausted.status == CdclSolveStatus::UNSAT);
            ARIADNE_TESTING_PROVE(exhausted.pruned_partitions == 2u);
            ARIADNE_TESTING_PROVE(exhausted.partition_count == 0u);
            ARIADNE_TESTING_PROVE(exhausted.propagation_probes == 3u);

            // Free leading variables create three disjoint viable prefixes.
            // The contradiction on the last two variables is not a root unit.
            const std::vector<Clause> late_unsat{
                {BooleanLiteral(2u), BooleanLiteral(3u)},
                {BooleanLiteral(2u, false), BooleanLiteral(3u)},
                {BooleanLiteral(2u), BooleanLiteral(3u, false)},
                {BooleanLiteral(2u, false), BooleanLiteral(3u, false)}
            };
            CdclWorkStatistics work;
            const auto scheduled = solve_cdcl_adaptive_partitioned(pool, 4u, late_unsat, 3u, 0u,
                                                                   std::numeric_limits<SizeType>::max(), {}, &work);
            ARIADNE_TESTING_PROVE(scheduled.status == CdclSolveStatus::UNSAT);
            ARIADNE_TESTING_PROVE(scheduled.partition_count == 3u);
            ARIADNE_TESTING_PROVE(scheduled.unsatisfiable_partitions == 3u);
            ARIADNE_TESTING_PROVE(scheduled.pruned_partitions == 0u);
            ARIADNE_TESTING_PROVE(work.searches == 3u);
            ARIADNE_TESTING_PROVE(work.unsat == 3u);
            ARIADNE_TESTING_PROVE(work.sat == 0u && work.unknown == 0u);
            ARIADNE_TESTING_PROVE(work.conflicts > 0u && work.propagations > 0u);
            ARIADNE_TESTING_PROVE(work.longest_search_time <= work.construction_time + work.search_time);
            const auto fixed = solve_cdcl_partitioned(pool, 4u, late_unsat, 2u, 0u,
                                                      std::numeric_limits<SizeType>::max(), {}, &work);
            ARIADNE_TESTING_PROVE(fixed.status == CdclSolveStatus::UNSAT);
            ARIADNE_TESTING_PROVE(work.searches == 4u && work.unsat == 4u);
            const auto portfolio = solve_cdcl_portfolio(pool, 4u, late_unsat, 1u,
                                                        std::numeric_limits<SizeType>::max(), {}, &work);
            ARIADNE_TESTING_PROVE(portfolio.status == CdclSolveStatus::UNSAT);
            ARIADNE_TESTING_PROVE(work.searches == 1u && work.unsat == 1u);
            ARIADNE_TESTING_PROVE(work.decisions == portfolio.statistics.boolean_decisions);
            ARIADNE_TESTING_PROVE(work.learned_clauses == portfolio.statistics.learned_clauses);
            ARIADNE_TESTING_PROVE(work.conflicts == portfolio.statistics.boolean_conflicts);

            ARIADNE_TESTING_EXPECT_THROWS(std::invalid_argument,
                                          solve_cdcl_adaptive_partitioned(pool, 4u, empty, 0u));
            std::stop_source stop;
            stop.request_stop();
            const auto cancelled = solve_cdcl_adaptive_partitioned(pool, 4u, empty, 8u, 0u,
                                                                   std::numeric_limits<SizeType>::max(), stop.get_token(), &work);
            ARIADNE_TESTING_PROVE(work.searches == 0u && work.conflicts == 0u);
            ARIADNE_TESTING_PROVE(cancelled.status == CdclSolveStatus::UNKNOWN);
            ARIADNE_TESTING_PROVE(cancelled.propagation_probes == 0u);
            ARIADNE_TESTING_PROVE(cancelled.unsatisfiable_partitions == 0u);
        }
    }

    Void test_cdcl_clause_exchange() {
        const auto unlimited = std::numeric_limits<SizeType>::max();
        ThreadPool serial(0u);
        // The negative x0 partition is UNSAT, but the positive partition
        // is SAT. Any learned clause transferred must be valid in both.
        const std::vector<Clause> conditional{
            {BooleanLiteral(0u), BooleanLiteral(1u), BooleanLiteral(2u)},
            {BooleanLiteral(0u), BooleanLiteral(1u), BooleanLiteral(2u, false)},
            {BooleanLiteral(0u), BooleanLiteral(1u, false), BooleanLiteral(2u)},
            {BooleanLiteral(0u), BooleanLiteral(1u, false), BooleanLiteral(2u, false)}
        };
        CdclWorkStatistics work;
        const auto conditional_result = solve_cdcl_adaptive_partitioned(
            serial, 3u, conditional, 2u, 1u, unlimited, {}, &work, 4u);
        ARIADNE_TESTING_PROVE(conditional_result.status == CdclSolveStatus::SAT);
        ARIADNE_TESTING_PROVE(conditional_result.assignment[0u] == std::optional<Bool>(true));
        ARIADNE_TESTING_PROVE(work.searches == 2u && work.unsat == 1u && work.sat == 1u);
        ARIADNE_TESTING_PROVE(work.shared_published > 0u && work.shared_imported > 0u);

        // A contradiction independent of the first variable produces a
        // globally valid learned unit, usable in a disjoint later prefix.
        const std::vector<Clause> unsat_formula{
            {BooleanLiteral(1u), BooleanLiteral(2u)},
            {BooleanLiteral(1u, false), BooleanLiteral(2u)},
            {BooleanLiteral(1u), BooleanLiteral(2u, false)},
            {BooleanLiteral(1u, false), BooleanLiteral(2u, false)}
        };
        const auto fixed = solve_cdcl_partitioned(serial, 3u, unsat_formula, 1u, 1u,
                                                  unlimited, {}, &work, 1u);
        ARIADNE_TESTING_PROVE(fixed.status == CdclSolveStatus::UNSAT);
        ARIADNE_TESTING_PROVE(fixed.unsatisfiable_partitions == 2u);
        ARIADNE_TESTING_PROVE(work.shared_published > 0u && work.shared_imported > 0u);
        ARIADNE_TESTING_PROVE(work.decisions == 1u);
        const auto unshared = solve_cdcl_partitioned(serial, 3u, unsat_formula, 1u, 1u,
                                                     unlimited, {}, &work);
        ARIADNE_TESTING_PROVE(unshared.status == CdclSolveStatus::UNSAT);
        ARIADNE_TESTING_PROVE(work.shared_published == 0u && work.shared_imported == 0u);
        ARIADNE_TESTING_PROVE(work.decisions == 2u);
    }

    Void test_cdcl_dynamic_partitioned() {
        const auto unlimited = std::numeric_limits<SizeType>::max();
        const std::vector<Clause> conditional{
            {BooleanLiteral(0u), BooleanLiteral(1u), BooleanLiteral(2u)},
            {BooleanLiteral(0u), BooleanLiteral(1u), BooleanLiteral(2u, false)},
            {BooleanLiteral(0u), BooleanLiteral(1u, false), BooleanLiteral(2u)},
            {BooleanLiteral(0u), BooleanLiteral(1u, false), BooleanLiteral(2u, false)}
        };
        // Only the donated positive x0 branch can be SAT.
        const std::vector<Clause> late_unsat{
            {BooleanLiteral(4u), BooleanLiteral(5u)},
            {BooleanLiteral(4u, false), BooleanLiteral(5u)},
            {BooleanLiteral(4u), BooleanLiteral(5u, false)},
            {BooleanLiteral(4u, false), BooleanLiteral(5u, false)}
        };
        for (SizeType workers: {0u, 3u}) {
            ThreadPool pool(workers);
            for (SizeType limit: {0u, 1u, 8u}) {
                CdclWorkStatistics work;
                const auto sat = solve_cdcl_dynamic_partitioned(pool, 3u, conditional,
                                                                limit, 0u, unlimited, {}, &work);
                ARIADNE_TESTING_PROVE(sat.status == CdclSolveStatus::SAT);
                ARIADNE_TESTING_PROVE(sat.assignment.size() == 3u);
                ARIADNE_TESTING_PROVE(sat.assignment[0u] == std::optional<Bool>(true));
                ARIADNE_TESTING_PROVE(sat.donations <= limit);
                ARIADNE_TESTING_PROVE(work.donated_exclusions == sat.donations);
                if (workers == 0u || limit == 0u) {
                    ARIADNE_TESTING_PROVE(sat.donations == 0u);
                } else {
                    ARIADNE_TESTING_PROVE(sat.donations > 0u);
                }
                const auto unsat = solve_cdcl_dynamic_partitioned(pool, 6u, late_unsat,
                                                                  limit, 0u, unlimited, {}, &work);
                ARIADNE_TESTING_PROVE(unsat.status == CdclSolveStatus::UNSAT);
                ARIADNE_TESTING_PROVE(unsat.unsatisfiable_jobs == unsat.donations + 1u);
                ARIADNE_TESTING_PROVE(unsat.started_jobs == unsat.unsatisfiable_jobs);
                ARIADNE_TESTING_PROVE(work.searches == unsat.started_jobs);
                ARIADNE_TESTING_PROVE(work.donated_exclusions == unsat.donations);
                ARIADNE_TESTING_PROVE(unsat.donations <= limit);
                if (workers != 0u && limit != 0u) {
                    ARIADNE_TESTING_PROVE(unsat.donations > 0u);
                }
            }
            const std::vector<Clause> empty;
            const std::vector<Clause> contradiction{{}};
            ARIADNE_TESTING_PROVE(solve_cdcl_dynamic_partitioned(pool, 0u, empty, 8u).status == CdclSolveStatus::SAT);
            const auto root_unsat = solve_cdcl_dynamic_partitioned(pool, 0u, contradiction, 8u);
            ARIADNE_TESTING_PROVE(root_unsat.status == CdclSolveStatus::UNSAT);
            ARIADNE_TESTING_PROVE(root_unsat.donations == 0u);
            std::stop_source stop;
            stop.request_stop();
            const auto cancelled = solve_cdcl_dynamic_partitioned(pool, 6u, late_unsat,
                                                                  8u, 0u, unlimited, stop.get_token());
            ARIADNE_TESTING_PROVE(cancelled.status == CdclSolveStatus::UNKNOWN);
            ARIADNE_TESTING_PROVE(cancelled.started_jobs == 0u);
            const std::vector<Clause> invalid{{BooleanLiteral(6u)}};
            ARIADNE_TESTING_EXPECT_THROWS(std::out_of_range,
                                          solve_cdcl_dynamic_partitioned(pool, 6u, invalid, 8u));
        }
    }

    Void test_cdcl_solver() {
        {
            ARIADNE_TESTING_NOTE("Root propagation and single-shot solve");
            std::vector<Clause> clauses{
                {BooleanLiteral(0)},
                {BooleanLiteral(0, false), BooleanLiteral(1)}
            };
            CdclSolver solver(2u, clauses);
            ARIADNE_TESTING_PROVE(solver.solve() == CdclSolveStatus::SAT);
            auto model = solver.assignment();
            ARIADNE_TESTING_PROVE(model[0].value() and model[1].value());
            ARIADNE_TESTING_PROVE(solver.statistics().boolean_propagations == 2u);
            ARIADNE_TESTING_EXPECT_THROWS(std::logic_error, solver.solve());
            ARIADNE_TESTING_PROVE(solver.assignment() == model);
        }
        {
            ARIADNE_TESTING_NOTE("Contradictory root units");
            std::vector<Clause> clauses{
                {BooleanLiteral(0)}, {BooleanLiteral(0, false)}};
            CdclSolver solver(1u, clauses);
            ARIADNE_TESTING_PROVE(solver.solve() == CdclSolveStatus::UNSAT);
        }
        {
            ARIADNE_TESTING_NOTE("Empty clause is UNSAT");
            std::vector<Clause> clauses{{}};
            CdclSolver solver(0u, clauses);
            ARIADNE_TESTING_PROVE(solver.solve() == CdclSolveStatus::UNSAT);
        }
        {
            ARIADNE_TESTING_NOTE("Empty zero-variable formula is SAT");
            std::vector<Clause> clauses;
            CdclSolver solver(0u, clauses);
            ARIADNE_TESTING_PROVE(solver.solve() == CdclSolveStatus::SAT);
        }
        {
            ARIADNE_TESTING_NOTE("Theory rejects a root assignment");
            std::vector<Clause> clauses{{BooleanLiteral(0)}};
            ExclusionTheory theory;
            CdclSolver solver(2u, clauses);
            ARIADNE_TESTING_PROVE(solver.solve(&theory) == CdclSolveStatus::UNSAT);
            ARIADNE_TESTING_PROVE(solver.statistics().theory_learned_clauses >= 1u);
        }
        {
            ARIADNE_TESTING_NOTE("Inconclusive theory and completion");
            std::vector<Clause> clauses;
            UnknownTheory theory;
            CdclSolver solver(1u, clauses);
            auto status = solver.solve(&theory,
                                       [](const CdclAssignment &) { return CdclCompletionStatus::UNKNOWN; });
            ARIADNE_TESTING_PROVE(status == CdclSolveStatus::UNKNOWN);
        }
        {
            ARIADNE_TESTING_NOTE("Completion certifies the second branch");
            std::vector<Clause> clauses;
            CdclSolver solver(1u, clauses);
            auto status = solver.solve(nullptr,
                                       [](const CdclAssignment &model) {
                                           return model[0].value()
                                                    ? CdclCompletionStatus::CERTIFIED
                                                    : CdclCompletionStatus::REJECTED;
                                       });
            ARIADNE_TESTING_PROVE(status == CdclSolveStatus::SAT);
            // assignment() returns by value. Keep the model alive while the
            // testing check captures the value() result by reference.
            const CdclAssignment model = solver.assignment();
            ARIADNE_TESTING_PROVE(model[0].value());
        }
        {
            ARIADNE_TESTING_NOTE("Exhaustive completion rejection visits every leaf");
            // All four leaves must be visited. A broken nested backtrack can
            // erase the parent decision and recurse indefinitely here.
            std::vector<Clause> clauses;
            CdclSolver solver(2u, clauses);
            SizeType completed_models = 0u;
            auto status = solver.solve(nullptr,
                                       [this, &completed_models](const CdclAssignment &assignment) {
                                           ARIADNE_TESTING_PROVE(assignment[0].has_value());
                                           ARIADNE_TESTING_PROVE(assignment[1].has_value());
                                           ++completed_models;
                                           return CdclCompletionStatus::REJECTED;
                                       });
            ARIADNE_TESTING_PROVE(status == CdclSolveStatus::UNSAT);
            ARIADNE_TESTING_PROVE(completed_models == 4u);
        }
        {
            ARIADNE_TESTING_NOTE("Root propagation survives exhaustive completion rejection");
            // Root propagation is kept after exploring both branches of the
            // unrelated decision variable. Only two completions are possible.
            std::vector<Clause> clauses{{BooleanLiteral(0u)}};
            CdclSolver solver(2u, clauses);
            SizeType completed_models = 0u;
            auto status = solver.solve(nullptr,
                                       [this, &completed_models](const CdclAssignment &assignment) {
                                           ARIADNE_TESTING_PROVE(assignment[0] == std::optional<Bool>(true));
                                           ARIADNE_TESTING_PROVE(assignment[1].has_value());
                                           ++completed_models;
                                           return CdclCompletionStatus::REJECTED;
                                       });
            ARIADNE_TESTING_PROVE(status == CdclSolveStatus::UNSAT);
            ARIADNE_TESTING_PROVE(completed_models == 2u);
            ARIADNE_TESTING_PROVE(solver.statistics().boolean_propagations == 1u);
        }
        {
            ARIADNE_TESTING_NOTE("Truth-table differential oracle");
            // Differential oracle against complete truth-table enumeration:
            // every generated instance is checked for both status and witness.
            // Include empty, repeated, tautological, and ternary clauses.
            for (SizeType seed = 0u; seed < 256u; ++seed) {
                ARIADNE_TESTING_NOTE("Truth-table CNF seed " << seed);
                std::vector<Clause> clauses;
                for (SizeType j = 0u; j < 7u; ++j) {
                    SizeType code = (seed * 29u + j * 17u + seed * j * 3u) % 343u;
                    Clause clause;
                    SizeType length = code % 4u;
                    code /= 4u;
                    for (SizeType k = 0u; k < length; ++k) {
                        SizeType v = (code + 2u * k) % 3u;
                        Bool positive = ((code >> (k + 1u)) & 1u) != 0u;
                        clause.emplace_back(v, positive);
                    }
                    clauses.push_back(clause);
                }
                Bool expected_sat = false;
                for (SizeType bits = 0u; bits < 8u; ++bits) {
                    Bool all_clauses = true;
                    for (const Clause &clause: clauses) {
                        Bool clause_true = false;
                        for (BooleanLiteral literal: clause) {
                            Bool value = ((bits >> literal.variable()) & 1u) != 0u;
                            clause_true = clause_true or value == literal.positive();
                        }
                        all_clauses = all_clauses and clause_true;
                    }
                    expected_sat = expected_sat or all_clauses;
                }
                CdclSolver solver(3u, clauses);
                auto status = solver.solve();
                ARIADNE_TESTING_PROVE((status == CdclSolveStatus::SAT) == expected_sat);
                if (status == CdclSolveStatus::SAT) {
                    CdclAssignment assignment = solver.assignment();
                    for (const Clause &clause: clauses) {
                        Bool clause_true = false;
                        for (BooleanLiteral literal: clause) {
                            ARIADNE_TESTING_PROVE(assignment[literal.variable()].has_value());
                            clause_true = clause_true or
                                          (*assignment[literal.variable()] == literal.positive());
                        }
                        ARIADNE_TESTING_PROVE(clause_true);
                    }
                }
            }
        }
        {
            ARIADNE_TESTING_NOTE("Theory conflict backjumps past an unrelated decision");
            std::vector<Clause> clauses;
            DisjunctionTheory theory;
            CdclSolver solver(3u, clauses);
            ARIADNE_TESTING_PROVE(solver.assignment() == CdclAssignment(3u));
            ARIADNE_TESTING_PROVE(solver.solve(&theory) == CdclSolveStatus::SAT);
            auto model = solver.assignment();
            ARIADNE_TESTING_PROVE(model == CdclAssignment({false, false, true}));
            const auto &stats = solver.statistics();
            ARIADNE_TESTING_PROVE(stats.boolean_conflicts_analyzed == 1u);
            ARIADNE_TESTING_PROVE(stats.nonchronological_backjumps == 1u);
            ARIADNE_TESTING_PROVE(stats.last_backjump_level == 1u);
            ARIADNE_TESTING_PROVE(stats.last_learned_current_level_literals == 1u);
            ARIADNE_TESTING_PROVE(stats.last_learned_clause_literals == 2u);
            ARIADNE_TESTING_PROVE(stats.theory_learned_clauses == 1u);
            ARIADNE_TESTING_PROVE(stats.theory_learned_clause_propagations == 1u);
        }
        {
            ARIADNE_TESTING_NOTE("Undeclared original variable is rejected");
            std::vector<Clause> clauses{{BooleanLiteral(1)}};
            ARIADNE_TESTING_EXPECT_THROWS(std::out_of_range, CdclSolver(1u, clauses));
        }
    }
};

int main(int argc, char **argv) {
    (void)ThreadManager::instance();
    ARIADNE_TESTING_SUITE("test_cdcl_solver");
    ARIADNE_TESTING_ADD_TEST(TestCdclSolver, test_cdcl_solver);
    ARIADNE_TESTING_ADD_TEST(TestCdclSolver, test_cdcl_portfolio);
    ARIADNE_TESTING_ADD_TEST(TestCdclSolver, test_cdcl_partitioned);
    ARIADNE_TESTING_ADD_TEST(TestCdclSolver, test_cdcl_adaptive_partitioned);
    ARIADNE_TESTING_ADD_TEST(TestCdclSolver, test_cdcl_clause_exchange);
    ARIADNE_TESTING_ADD_TEST(TestCdclSolver, test_cdcl_dynamic_partitioned);
    return Ariadne::Testing::run_logging_suite(ariadne_test_suite, argc, argv);
}
