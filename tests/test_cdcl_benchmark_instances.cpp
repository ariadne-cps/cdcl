/***************************************************************************
 *            tests/test_cdcl_benchmark_instances.cpp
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

/** @file test_cdcl_benchmark_instances.cpp
 *  @brief Independent small-instance checks of benchmark CNF generation.
 */
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <sstream>

#include "../benchmarks/cdcl_benchmark_deadline.hpp"
#include "../benchmarks/cdcl_benchmark_instances.hpp"
#include "../benchmarks/cdcl_benchmark_theory.hpp"
#include "logging/test_runner.hpp"

#include "ariadne-testing.hpp"

using namespace Ariadne;
using namespace Ariadne::CdclBenchmark;

namespace {
bool exhaustive_sat(const Instance& instance) {
    for (SizeType mask = 0u; mask < (SizeType{1u} << instance.variables); ++mask) {
        bool all = true;
        for (const auto& clause: instance.clauses) {
            bool any = false;
            for (auto literal: clause) {
                any = any || ((((mask >> literal.variable()) & 1u) != 0u) == literal.positive());
            }
            all = all && any;
        }
        if (all) {
            return true;
        }
    }
    return false;
}
} // namespace

class TestCdclBenchmarkInstances : public Ariadne::Testing::ContextFixture {
  public:
    using ContextFixture::ContextFixture;

    Void test_generators() {
        for (unsigned seed: {1u, 2u, 3u, 19u}) {
            for (SizeType size: {3u, 4u}) {
                const auto sat = make_tseitin(size, false, seed);
                const auto unsat = make_tseitin(size, true, seed);
                ARIADNE_TESTING_PROVE(sat.variables == 3u * size);
                ARIADNE_TESTING_PROVE(sat.clauses.size() == 8u * size);
                ARIADNE_TESTING_PROVE(unsat.clauses.size() == sat.clauses.size());
                ARIADNE_TESTING_PROVE(exhaustive_sat(sat));
                ARIADNE_TESTING_PROVE(not exhaustive_sat(unsat));
                ARIADNE_TESTING_PROVE(sat.clauses == make_tseitin(size, false, seed).clauses);
            }
            for (bool dense: {false, true}) {
                const auto planted = make_random_3sat(6u, dense, true, seed);
                const auto random = make_random_3sat(6u, dense, false, seed);
                ARIADNE_TESTING_PROVE(exhaustive_sat(planted));
                ARIADNE_TESTING_PROVE(not random.expected.has_value());
                ARIADNE_TESTING_PROVE(random.clauses.size() == (dense ? 26u : 24u));
                ARIADNE_TESTING_PROVE(random.clauses == make_random_3sat(6u, dense, false, seed).clauses);
                for (const auto& clause: random.clauses) {
                    ARIADNE_TESTING_PROVE(clause.size() == 3u);
                    ARIADNE_TESTING_PROVE(clause[0u].variable() != clause[1u].variable());
                    ARIADNE_TESTING_PROVE(clause[0u].variable() != clause[2u].variable());
                    ARIADNE_TESTING_PROVE(clause[1u].variable() != clause[2u].variable());
                }
            }
        }
    }

    Void test_deadline() {
        const Deadline unlimited(0u);
        ARIADNE_TESTING_PROVE(not unlimited.token().stop_possible());
        {
            const Deadline disarmed(60000u);
            ARIADNE_TESTING_PROVE(disarmed.token().stop_possible());
        }
        Deadline limited(1u);
        std::mutex mutex;
        std::condition_variable changed;
        bool cancelled = false;
        std::stop_callback notify(limited.token(), [&] {
            std::lock_guard callback_lock(mutex);
            cancelled = true;
            changed.notify_all();
        });
        {
            std::unique_lock lock(mutex);
            ARIADNE_TESTING_PROVE(changed.wait_for(lock, std::chrono::seconds(5), [&] { return cancelled; }));
        }
        ARIADNE_TESTING_PROVE(limited.token().stop_requested());
        const std::vector<BooleanClause> empty;
        CdclSolver solver(1u, empty);
        ARIADNE_TESTING_PROVE(solver.solve_boolean(limited.token()) == CdclSolveStatus::UNKNOWN);
    }

    Void test_grid_theory() {
        for (unsigned seed: {1u, 2u, 3u}) {
            for (bool planted: {false, true}) {
                const auto instance = make_grid_instance(5u, 6u, seed, planted);
                const auto reference = instance.reference();
                ARIADNE_TESTING_PROVE(not planted || reference.has_value());
                for (bool eager: {false, true}) {
                    GridTheory theory(instance, eager);
                    CdclSolver solver(instance.atoms.size(), instance.clauses);
                    const auto status = solver.solve(&theory, [&](const CdclAssignment&) {
                        return theory.witness ? CdclCompletionStatus::CERTIFIED : CdclCompletionStatus::UNKNOWN;
                    });
                    ARIADNE_TESTING_PROVE(status == (reference ? CdclSolveStatus::SAT : CdclSolveStatus::UNSAT));
                    if (status == CdclSolveStatus::SAT) {
                        ARIADNE_TESTING_PROVE(theory.witness.has_value());
                        ARIADNE_TESTING_PROVE(instance.formula_at(*theory.witness));
                        ARIADNE_TESTING_PROVE(instance.satisfies(solver.assignment(), *theory.witness));
                    }
                }
            }
        }
        // Identical polynomial atoms cannot have opposite truth values.
        const GridAtom atom{
            {0, 0, 0, 1, 0, -2}
        };
        const GridInstance instance{
            5u, {atom, atom, atom},
             {}
        };
        GridTheory eager(instance, true);
        GridTheory lazy(instance, false);
        const CdclAssignment partial{true, false, std::nullopt};
        const auto feedback = eager.check_partial(partial);
        ARIADNE_TESTING_PROVE(feedback.status() == CdclTheoryStatus::CONFLICT);
        ARIADNE_TESTING_EXPECT_NO_THROW(validate_cdcl_theory_feedback(feedback, partial));
        ARIADNE_TESTING_PROVE(feedback.explanation().size() == 2u);
        ARIADNE_TESTING_PROVE(lazy.check_partial(partial).status() == CdclTheoryStatus::CONSISTENT);
        const CdclAssignment full{true, false, true};
        ARIADNE_TESTING_PROVE(lazy.check_partial(full).status() == CdclTheoryStatus::CONFLICT);
        std::stop_source stop;
        stop.request_stop();
        GridTheory cancelled(instance, true, stop.get_token());
        ARIADNE_TESTING_EXPECT_THROWS(GridTimeout, cancelled.check_partial(full));
    }

    Void test_dimacs() {
        std::istringstream input("c comment\np cnf 3 3\n1 -2\n3 0 -1 0\n0\n");
        const auto instance = read_dimacs(input);
        ARIADNE_TESTING_PROVE(instance.variables == 3u);
        ARIADNE_TESTING_PROVE(instance.clauses.size() == 3u);
        ARIADNE_TESTING_PROVE(instance.clauses[0u].size() == 3u);
        ARIADNE_TESTING_PROVE(instance.clauses[0u][1u].dimacs() == -2);
        ARIADNE_TESTING_PROVE(instance.clauses[2u].empty());
        ARIADNE_TESTING_PROVE(not exhaustive_sat(instance));
        for (const char* malformed: {"1 0\n", "p cnf 2 1\n3 0\n",
                                     "p cnf 2 1\n1\n", "p cnf 2 2\n1 0\n",
                                     "p cnf -1 0\n", "p cnf 2 0\n1 0\n"}) {
            std::istringstream bad(malformed);
            ARIADNE_TESTING_EXPECT_THROWS(std::invalid_argument, read_dimacs(bad));
        }
    }
};

int main(int argc, char** argv) {
    ARIADNE_TESTING_SUITE("test_cdcl_benchmark_instances");
    ARIADNE_TESTING_ADD_TEST(TestCdclBenchmarkInstances, test_generators);
    ARIADNE_TESTING_ADD_TEST(TestCdclBenchmarkInstances, test_dimacs);
    ARIADNE_TESTING_ADD_TEST(TestCdclBenchmarkInstances, test_grid_theory);
    ARIADNE_TESTING_ADD_TEST(TestCdclBenchmarkInstances, test_deadline);
    return Ariadne::Testing::run_logging_suite(ariadne_test_suite, argc, argv);
}
