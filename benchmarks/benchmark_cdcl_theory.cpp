/***************************************************************************
 *            benchmarks/benchmark_cdcl_theory.cpp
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

/** @file benchmark_cdcl_theory.cpp
 *  @brief Baseline for CDCL with a controlled finite polynomial theory.
 */
#include <array>
#include <optional>
#include <stdexcept>
#include <string>

#include "ariadne-benchmarking.hpp"
#include "cdcl_benchmark_deadline.hpp"
#include "cdcl_benchmark_theory.hpp"

using namespace Ariadne;
using namespace Ariadne::CdclBenchmark;
namespace Bench = Ariadne::Benchmarking;

int main(int argc, const char* argv[]) {
    try {
        Bench::Parameter<unsigned> side("side", "Finite grid side", {16u, 32u});
        Bench::Parameter<unsigned> atoms("atoms", "Number of quadratic theory atoms", {8u, 16u});
        Bench::Parameter<unsigned> seed("seed", "Instance seed", {1u});
        Bench::Parameter<unsigned> planted("planted", "1=known witness, 0=random formula", {0u, 1u});
        Bench::Parameter<unsigned> eager("eager", "1=check partial assignments, 0=complete only", {0u, 1u});
        Bench::Parameter<unsigned> samples("samples", "Measured runs", {5u});
        Bench::Parameter<unsigned> timeout("timeout-ms", "Cooperative search deadline (0=unlimited)", {3000u});
        Bench::Matrix matrix;
        matrix.add(side).add(atoms).add(seed).add(planted).add(eager).add(samples).add(timeout);
        Bench::CommandLine cli;
        cli.add_parameters(matrix);
        if (not cli.acquire(Bench::arguments(argc, argv))) {
            return 0;
        }
        Bench::Runner runner(cli, matrix.combinations());
        Bench::Report report("CDCL finite theory (construction + solve, nanoseconds)", cli.summary_fields());
        report.set_parameter_header(matrix.header());
        report.set_dimension_columns({{"Side"}, {"Atoms"}, {"Seed"}, {"Planted"}, {"Eager"}, {"Expected"}, {"Samples"}, {"Timeout (ms)"}});
        report.set_table_options(Bench::TableOptions::ruled());
        Bench::Table work({{"Side"}, {"Atoms"}, {"Seed"}, {"Planted"}, {"Eager"}, {"Expected"}, {"Samples"}, {"Timeout (ms)"},
                           {"Calls"}, {"Scans"}, {"Points"}, {"Evaluations"}, {"Theory conflicts"},
                           {"Decisions"}, {"Boolean conflicts"}, {"Theory learned"}, {"Scan (ns)"}},
                          Bench::TableOptions::ruled());
        bool any_completed = false;
        matrix.for_each([&](const Bench::Configuration& configuration) {
            const unsigned p = configuration.value(planted);
            const unsigned e = configuration.value(eager);
            const unsigned n = configuration.value(samples);
            const unsigned limit = configuration.value(timeout);
            if (p > 1u || e > 1u || n == 0u) {
                throw std::invalid_argument("Invalid finite theory benchmark parameters");
            }
            const auto instance = make_grid_instance(configuration.value(side), configuration.value(atoms),
                                                     configuration.value(seed), p != 0u);
            const auto reference = instance.reference();
            if (p != 0u && not reference) {
                throw std::logic_error("Planted grid instance has no witness");
            }
            const auto expected = reference ? CdclSolveStatus::SAT : CdclSolveStatus::UNSAT;
            const std::vector<std::string> dimensions{std::to_string(instance.side),
                std::to_string(instance.atoms.size()), std::to_string(configuration.value(seed)),
                std::to_string(p), std::to_string(e), reference ? "SAT" : "UNSAT",
                std::to_string(n), std::to_string(limit)};
            std::optional<Deadline> deadline;
            std::optional<GridTheory> theory;
            std::optional<CdclSolver> solver;
            CdclSolveStatus status = CdclSolveStatus::UNKNOWN;
            std::array<Bench::Samples, 9u> measurements;
            unsigned round = 0u;
            runner.configuration_started(configuration);
            try {
                const auto durations = runner.run(configuration.label(), n,
                    [&] {
                        solver.reset();
                        theory.reset();
                        deadline.emplace(limit);
                    },
                    [&] {
                        theory.emplace(instance, e != 0u, deadline->token());
                        solver.emplace(instance.atoms.size(), instance.clauses);
                        status = solver->solve(&*theory, [&](const CdclAssignment&) {
                            return theory->witness ? CdclCompletionStatus::CERTIFIED : CdclCompletionStatus::UNKNOWN;
                        });
                    },
                    [&] {
                        deadline.reset();
                        if (status != expected ||
                            (status == CdclSolveStatus::SAT && (not theory->witness ||
                                not instance.satisfies(solver->assignment(), *theory->witness) ||
                                not instance.formula_at(*theory->witness)))) {
                            throw std::logic_error("Finite theory result disagrees with direct enumeration");
                        }
                        if (round >= runner.warmups()) {
                            const auto& stats = solver->statistics();
                            const std::array<double, 9u> values{
                                static_cast<double>(theory->calls), static_cast<double>(theory->scans),
                                static_cast<double>(theory->points), static_cast<double>(theory->evaluations),
                                static_cast<double>(theory->conflicts), static_cast<double>(stats.boolean_decisions),
                                static_cast<double>(stats.boolean_conflicts), static_cast<double>(stats.theory_learned_clauses),
                                static_cast<double>(theory->elapsed.count())};
                            for (SizeType i = 0u; i < values.size(); ++i) {
                                measurements[i].add(values[i]);
                            }
                        }
                        ++round;
                    });
                report.add_row(dimensions, Bench::summarize(durations));
                auto row = dimensions;
                for (const auto& measurement: measurements) {
                    row.push_back(Bench::Table::number(Bench::summarize(measurement).median));
                }
                work.add_row(row);
                any_completed = true;
            } catch (const GridTimeout&) {
                deadline.reset();
                LOGGING_PRINTLN("TIMEOUT: " << configuration.label() << " completed rounds=" << round)
            }
            runner.configuration_completed(configuration);
        });
        if (any_completed) {
            report.print();
            LOGGING_PRINTLN("CDCL finite theory work (medians, scan time excludes explanation construction)")
            LOGGING_PRINTLN(work.str())
        }
        return 0;
    } catch (const std::exception& error) {
        LOGGING_PRINTLN("benchmark_cdcl_theory: " << error.what())
        return 1;
    }
}
