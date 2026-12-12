/***************************************************************************
 *            benchmarks/benchmark_cdcl_portfolio.cpp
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

/** @file benchmarks/benchmark_cdcl_portfolio.cpp
 *  @brief Independent CDCL portfolio versus sequential search.
 */

#include <array>
#include <chrono>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "cdcl/cdcl_solver.hpp"
#include "threading/thread_pool.hpp"
#include "threading/thread_manager.hpp"
#include "threading/threading_command_line_interface.hpp"

#include "ariadne-benchmarking.hpp"

using namespace Ariadne;
namespace Bench = Ariadne::Benchmarking;

namespace {

std::vector<BooleanClause> make_pigeonhole(SizeType pigeons, SizeType holes) {
    std::vector<BooleanClause> clauses;
    for (SizeType p = 0u; p < pigeons; ++p) {
        BooleanClause choice;
        for (SizeType h = 0u; h < holes; ++h) {
            choice.emplace_back(p * holes + h);
            for (SizeType other = h + 1u; other < holes; ++other) {
                clauses.push_back({BooleanLiteral(p * holes + h, false),
                                   BooleanLiteral(p * holes + other, false)});
            }
        }
        clauses.push_back(std::move(choice));
    }
    for (SizeType h = 0u; h < holes; ++h) {
        for (SizeType p = 0u; p < pigeons; ++p) {
            for (SizeType q = p + 1u; q < pigeons; ++q) {
                clauses.push_back({BooleanLiteral(p * holes + h, false),
                                   BooleanLiteral(q * holes + h, false)});
            }
        }
    }
    return clauses;
}

Bool satisfies(const std::vector<BooleanClause>& clauses, const CdclAssignment& model) {
    for (const auto& clause: clauses) {
        Bool any = false;
        for (auto literal: clause) {
            any = any or (model.at(literal.variable()) == std::optional<Bool>(literal.positive()));
        }
        if (not any) {
            return false;
        }
    }
    return true;
}

} // namespace

int main(int argc, const char* argv[]) {
    try {
        Bench::Parameter<unsigned> holes("holes", "Pigeonhole size", {3u, 4u, 5u});
        Bench::Parameter<unsigned> excess("excess", "Extra pigeons (0=SAT, 1=UNSAT)", {0u, 1u});
        Bench::Parameter<unsigned> lanes("lanes", "Portfolio lanes including caller (0=baseline)", {0u, 1u, 2u, 4u, 8u, 16u});
        Bench::Parameter<unsigned> depth("depth", "0=portfolio, positive=decision-prefix partition depth", {0u});
        Bench::Parameter<unsigned> target("target", "Positive=adaptive target prefixes (requires depth=0)", {0u});
        Bench::Parameter<unsigned> samples("samples", "Measured runs", {5u});
        Bench::Parameter<unsigned> work("work", "1=collect aggregate CDCL work diagnostics", {0u});
        Bench::Parameter<unsigned> share("share", "Maximum shared clause width (0=disabled)", {0u});
        Bench::Parameter<unsigned> donate("donate", "Positive=dynamic maximum donations (depth=target=share=0)", {0u});
        Bench::Matrix matrix;
        matrix.add(holes).add(excess).add(lanes).add(depth).add(target).add(samples).add(work).add(share).add(donate);

        Bench::CommandLine cli;
        ThreadManager::instance();
        cli.add(threading_command_line_contribution());
        cli.add_parameters(matrix);
        if (not cli.acquire(Bench::arguments(argc, argv))) {
            return 0;
        }

        Bench::Runner runner(cli, matrix.combinations());
        Bench::Report report("CDCL parallel strategies (construction + solve, nanoseconds)", cli.summary_fields());
        report.set_parameter_header(matrix.header());
        report.set_dimension_columns({{"Holes"}, {"Excess"}, {"Lanes"}, {"Depth"}, {"Target"}, {"Samples"}, {"Work"}, {"Share"}, {"Donate"}});
        Bench::Table work_table({{"Holes"}, {"Excess"}, {"Lanes"}, {"Depth"}, {"Target"}, {"Samples"}, {"Share"}, {"Donate"},
                               {"Searches"}, {"SAT"}, {"UNSAT"}, {"UNKNOWN"},
                               {"Decisions"}, {"Propagations"}, {"Conflicts"}, {"Learned"},
                               {"Published"}, {"Imported"}, {"Local rejected"}, {"Donations"}, {"Inherited"},
                               {"Sum construct (ns)"}, {"Sum solve (ns)"}, {"Longest job (ns)"}},
                              Bench::TableOptions::ruled());
        bool has_work = false;
        Bench::Report preparation("CDCL adaptive preparation (nanoseconds; counts from last sample)", cli.summary_fields());
        preparation.set_parameter_header(matrix.header());
        preparation.set_dimension_columns({{"Holes"}, {"Excess"}, {"Lanes"}, {"Target"}, {"Work"}, {"Share"}, {"Retained"}, {"Pruned"}, {"Probes"}});
        preparation.set_table_options(Bench::TableOptions::ruled());
        bool has_preparation = false;
        report.set_table_options(Bench::TableOptions::ruled());
        matrix.for_each([&](const Bench::Configuration& configuration) {
            const SizeType h = configuration.value(holes);
            const SizeType e = configuration.value(excess);
            const SizeType l = configuration.value(lanes);
            const SizeType split = configuration.value(depth);
            const SizeType requested = configuration.value(target);
            const unsigned n = configuration.value(samples);
            const unsigned diagnostics = configuration.value(work);
            const SizeType width = configuration.value(share);
            const SizeType donation_limit = configuration.value(donate);
            if (donation_limit > 4096u ||
                (donation_limit != 0u && (l == 0u || split != 0u || requested != 0u || width != 0u)) ||
                width > 64u || (width != 0u && l == 0u) || diagnostics > 1u || h == 0u || h > 32u || e > 1u || l > 64u || n == 0u || split > 16u ||
                requested > 4096u || (requested > 0u && (split != 0u || l == 0u))) {
                throw std::invalid_argument("Invalid portfolio benchmark parameters");
            }
            const auto clauses = make_pigeonhole(h + e, h);
            const SizeType variables = (h + e) * h;
            if (split > variables) {
                throw std::invalid_argument("Partition depth exceeds variable count");
            }
            ThreadPool pool(l == 0u ? 0u : l - 1u);
            CdclSolveStatus status = CdclSolveStatus::UNKNOWN;
            CdclAssignment model;
            CdclAdaptivePartitionResult adaptive;
            CdclDynamicPartitionResult dynamic;
            Bench::Samples preparation_samples;
            CdclWorkStatistics work_stats;
            auto* work_output = diagnostics != 0u ? &work_stats : nullptr;
            std::array<Bench::Samples, 16u> work_samples;
            unsigned round = 0u;
            runner.configuration_started(configuration);
            const Bench::Samples durations = runner.run(
                "construct-and-solve", n,
                [&] {
                    status = CdclSolveStatus::UNKNOWN;
                    model.clear();
                },
                [&] {
                    if (l == 0u) {
                        using Clock = std::chrono::steady_clock;
                        const auto start = work_output ? Clock::now() : Clock::time_point{};
                        CdclSolver solver(variables, clauses);
                        const auto search_start = work_output ? Clock::now() : Clock::time_point{};
                        status = solver.solve();
                        if (work_output) {
                            const auto finish = Clock::now();
                            work_stats = {};
                            work_stats.record(solver.statistics(), status,
                                std::chrono::duration_cast<std::chrono::nanoseconds>(search_start - start),
                                std::chrono::duration_cast<std::chrono::nanoseconds>(finish - search_start));
                        }
                        if (status == CdclSolveStatus::SAT) {
                            model = solver.assignment();
                        }
                    } else if (donation_limit > 0u) {
                        dynamic = solve_cdcl_dynamic_partitioned(pool, variables, clauses, donation_limit, l,
                            std::numeric_limits<SizeType>::max(), {}, work_output);
                        status = dynamic.status;
                        model = std::move(dynamic.assignment);
                    } else if (requested > 0u) {
                        adaptive = solve_cdcl_adaptive_partitioned(pool, variables, clauses, requested, l,
                            std::numeric_limits<SizeType>::max(), {}, work_output, width);
                        status = adaptive.status;
                        model = std::move(adaptive.assignment);
                    } else if (split == 0u) {
                        auto result = solve_cdcl_portfolio(pool, variables, clauses, l,
                            std::numeric_limits<SizeType>::max(), {}, work_output, width);
                        status = result.status;
                        model = std::move(result.assignment);
                    } else {
                        auto result = solve_cdcl_partitioned(pool, variables, clauses, split, l,
                            std::numeric_limits<SizeType>::max(), {}, work_output, width);
                        status = result.status;
                        model = std::move(result.assignment);
                    }
                },
                [&] {
                    if (requested > 0u && round >= runner.warmups()) {
                        preparation_samples.add(static_cast<double>(adaptive.preparation_time.count()));
                    }
                    if (work_output && round >= runner.warmups()) {
                        const std::array<double, 16u> values{
                            static_cast<double>(work_stats.searches), static_cast<double>(work_stats.sat),
                            static_cast<double>(work_stats.unsat), static_cast<double>(work_stats.unknown),
                            static_cast<double>(work_stats.decisions), static_cast<double>(work_stats.propagations),
                            static_cast<double>(work_stats.conflicts), static_cast<double>(work_stats.learned_clauses),
                            static_cast<double>(work_stats.shared_published),
                            static_cast<double>(work_stats.shared_imported),
                            static_cast<double>(work_stats.shared_local),
                            static_cast<double>(work_stats.donated_exclusions),
                            static_cast<double>(dynamic.inherited_clauses),
                            static_cast<double>(work_stats.construction_time.count()),
                            static_cast<double>(work_stats.search_time.count()),
                            static_cast<double>(work_stats.longest_search_time.count())
                        };
                        for (SizeType i = 0u; i < values.size(); ++i) {
                            work_samples[i].add(values[i]);
                        }
                    }
                    ++round;
                    const auto expected = e == 0u ? CdclSolveStatus::SAT : CdclSolveStatus::UNSAT;
                    if (status != expected ||
                        (status == CdclSolveStatus::SAT && (model.size() != variables || not satisfies(clauses, model)))) {
                        throw std::runtime_error("Invalid CDCL portfolio result");
                    }
                });
            report.add_row({std::to_string(h), std::to_string(e), std::to_string(l), std::to_string(split), std::to_string(requested), std::to_string(n), std::to_string(diagnostics), std::to_string(width), std::to_string(donation_limit)},
                           Bench::summarize(durations));
            if (work_output) {
                has_work = true;
                std::vector<std::string> row{std::to_string(h), std::to_string(e), std::to_string(l),
                    std::to_string(split), std::to_string(requested), std::to_string(n), std::to_string(width), std::to_string(donation_limit)};
                for (const auto& metric: work_samples) {
                    row.push_back(Bench::Table::number(Bench::summarize(metric).median));
                }
                work_table.add_row(std::move(row));
            }
            if (requested > 0u) {
                has_preparation = true;
                preparation.add_row({std::to_string(h), std::to_string(e), std::to_string(l),
                                     std::to_string(requested), std::to_string(diagnostics), std::to_string(width), std::to_string(adaptive.partition_count),
                                     std::to_string(adaptive.pruned_partitions), std::to_string(adaptive.propagation_probes)},
                                    Bench::summarize(preparation_samples));
            }
            runner.configuration_completed(configuration);
        });
        report.print();
        if (has_preparation) {
            preparation.print();
        }
        if (has_work) {
            LOGGING_PRINTLN("CDCL aggregate search work (median across measured samples; excludes preparation)")
            LOGGING_PRINTLN(work_table.str())
        }
        return 0;
    } catch (const std::exception& error) {
        LOGGING_PRINTLN("benchmark_cdcl_portfolio: " << error.what())
        return 1;
    }
}
