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
#include <fstream>
#include <map>
#include <optional>
#include <stdexcept>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

#include "cdcl/cdcl_solver.hpp"
#include "cdcl_benchmark_deadline.hpp"
#include "cdcl_benchmark_instances.hpp"
#include "threading/thread_manager.hpp"
#include "threading/thread_pool.hpp"
#include "threading/threading_command_line_interface.hpp"

#include "ariadne-benchmarking.hpp"

using namespace Ariadne;
namespace Bench = Ariadne::Benchmarking;

namespace {

// Only abort the current configuration; do not summarize censored samples.
struct BenchmarkTimeout {};

struct ReferenceVerdict {
    CdclSolveStatus sequential = CdclSolveStatus::UNKNOWN;
    CdclSolveStatus observed = CdclSolveStatus::UNKNOWN;
};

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
        Bench::Parameter<std::string> family("family", "pigeonhole, tseitin, planted, random or dimacs", {"pigeonhole"});
        Bench::Parameter<unsigned> holes("holes", "Instance size (legacy axis name)", {3u, 4u, 5u});
        Bench::Parameter<unsigned> excess("excess", "Variant: pigeonhole/Tseitin 0=SAT 1=UNSAT; random/planted 0=4.0 1=4.3 clauses per variable", {0u, 1u});
        Bench::Parameter<unsigned> seed("seed", "Reproducible synthetic instance seed", {1u});
        Bench::Parameter<std::string> cnf("cnf", "Plain DIMACS file for family=dimacs", {"-"});
        Bench::Parameter<std::string> expected("expected", "DIMACS expected status: auto, sat or unsat", {"auto"});
        Bench::Parameter<unsigned> lanes("lanes", "Portfolio lanes including caller (0=baseline)", {0u, 1u, 2u, 4u, 8u, 16u});
        Bench::Parameter<unsigned> depth("depth", "0=portfolio, positive=decision-prefix partition depth", {0u});
        Bench::Parameter<unsigned> target("target", "Positive=adaptive target prefixes (requires depth=0)", {0u});
        Bench::Parameter<unsigned> samples("samples", "Measured runs", {5u});
        Bench::Parameter<unsigned> work("work", "1=collect aggregate CDCL work diagnostics", {0u});
        Bench::Parameter<unsigned> share("share", "Maximum shared clause width (0=disabled)", {0u});
        Bench::Parameter<unsigned> donate("donate", "Positive=dynamic maximum donations (depth=target=share=0)", {0u});
        Bench::Parameter<unsigned> timeout("timeout-ms", "Cooperative wall-clock limit per search in milliseconds (0=unlimited)", {0u});
        Bench::Matrix matrix;
        matrix.add(family).add(holes).add(excess).add(seed).add(cnf).add(expected).add(lanes).add(depth).add(target).add(samples).add(work).add(share).add(donate).add(timeout);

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
        report.set_dimension_columns({{"Family"}, {"Size"}, {"Variant"}, {"Seed"}, {"CNF"}, {"Expected"}, {"Lanes"}, {"Depth"}, {"Target"}, {"Samples"}, {"Work"}, {"Share"}, {"Donate"}, {"Timeout (ms)"}});
        Bench::Table work_table({{"Family"}, {"Size"}, {"Variant"}, {"Seed"}, {"CNF"}, {"Expected"}, {"Lanes"}, {"Depth"}, {"Target"}, {"Samples"}, {"Share"}, {"Donate"}, {"Timeout (ms)"}, {"Searches"}, {"SAT"}, {"UNSAT"}, {"UNKNOWN"}, {"Decisions"}, {"Propagations"}, {"Conflicts"}, {"Learned"}, {"Published"}, {"Imported"}, {"Local rejected"}, {"Donations"}, {"Inherited"}, {"Sum construct (ns)"}, {"Sum solve (ns)"}, {"Longest job (ns)"}},
                                Bench::TableOptions::ruled());
        bool has_work = false;
        Bench::Table timeout_table({{"Family"}, {"Size"}, {"Variant"}, {"Seed"}, {"CNF"}, {"Expected"}, {"Lanes"}, {"Depth"}, {"Target"}, {"Work"}, {"Share"}, {"Donate"}, {"Timeout (ms)"}, {"Warm-up"}, {"Measured completed"}, {"Requested"}},
                                   Bench::TableOptions::ruled());
        bool has_timeouts = false;
        bool has_completed = false;
        Bench::Report preparation("CDCL adaptive preparation (nanoseconds; counts from last sample)", cli.summary_fields());
        preparation.set_parameter_header(matrix.header());
        preparation.set_dimension_columns({{"Family"}, {"Size"}, {"Variant"}, {"Seed"}, {"CNF"}, {"Expected"}, {"Lanes"}, {"Target"}, {"Work"}, {"Share"}, {"Timeout (ms)"}, {"Retained"}, {"Pruned"}, {"Probes"}});
        preparation.set_table_options(Bench::TableOptions::ruled());
        bool has_preparation = false;
        report.set_table_options(Bench::TableOptions::ruled());
        // Cache untimed reference verdicts of unlabelled instances.
        using ReferenceKey = std::tuple<std::string, SizeType, SizeType, unsigned, std::string, unsigned>;
        std::map<ReferenceKey, ReferenceVerdict> references;
        matrix.for_each([&](const Bench::Configuration& configuration) {
            const auto& kind = configuration.value(family);
            const auto& path = configuration.value(cnf);
            const auto& label = configuration.value(expected);
            const unsigned instance_seed = configuration.value(seed);
            const SizeType h = configuration.value(holes);
            const SizeType e = configuration.value(excess);
            const SizeType l = configuration.value(lanes);
            const SizeType split = configuration.value(depth);
            const SizeType requested = configuration.value(target);
            const unsigned n = configuration.value(samples);
            const unsigned diagnostics = configuration.value(work);
            const SizeType width = configuration.value(share);
            const SizeType donation_limit = configuration.value(donate);
            const unsigned timeout_ms = configuration.value(timeout);
            if (donation_limit > 4096u ||
                (donation_limit != 0u && (l == 0u || split != 0u || requested != 0u || width != 0u)) ||
                width > 64u || (width != 0u && l == 0u) || diagnostics > 1u || e > 1u || l > 64u || n == 0u || split > 16u ||
                requested > 4096u || (requested > 0u && (split != 0u || l == 0u))) {
                throw std::invalid_argument("Invalid portfolio benchmark parameters");
            }
            using namespace Ariadne::CdclBenchmark;
            Instance instance;
            if (kind == "pigeonhole") {
                if (h == 0u || h > 32u) {
                    throw std::invalid_argument("Pigeonhole size must be in [1,32]");
                }
                instance = {(h + e) * h, make_pigeonhole(h + e, h),
                            e == 0u ? CdclSolveStatus::SAT : CdclSolveStatus::UNSAT};
            } else if (kind == "tseitin") {
                instance = make_tseitin(h, e != 0u, instance_seed);
            } else if (kind == "planted" || kind == "random") {
                instance = make_random_3sat(h, e != 0u, kind == "planted", instance_seed);
            } else if (kind == "dimacs") {
                if (path == "-") {
                    throw std::invalid_argument("DIMACS family requires --cnf");
                }
                std::ifstream input(path);
                if (not input) {
                    throw std::runtime_error("Cannot open DIMACS input: " + path);
                }
                instance = read_dimacs(input);
                if (label == "sat") {
                    instance.expected = CdclSolveStatus::SAT;
                } else if (label == "unsat") {
                    instance.expected = CdclSolveStatus::UNSAT;
                } else if (label != "auto") {
                    throw std::invalid_argument("DIMACS expected status must be auto, sat or unsat");
                }
            } else {
                throw std::invalid_argument("Unknown CNF benchmark family: " + kind);
            }
            if (kind != "dimacs" && (path != "-" || label != "auto")) {
                throw std::invalid_argument("--cnf and --expected apply only to DIMACS");
            }
            const auto& clauses = instance.clauses;
            const SizeType variables = instance.variables;
            auto verdict = instance.expected;
            ReferenceVerdict* reference_verdict = nullptr;
            if (not verdict) {
                const ReferenceKey key{kind, h, e, instance_seed, path, timeout_ms};
                const auto [found, inserted] = references.try_emplace(key);
                reference_verdict = &found->second;
                if (inserted) {
                    Deadline reference_deadline(timeout_ms);
                    CdclSolver reference(variables, clauses);
                    const auto reference_status = timeout_ms == 0u
                                                    ? reference.solve()
                                                    : reference.solve_boolean(reference_deadline.token());
                    if ((reference_status == CdclSolveStatus::UNKNOWN &&
                         not reference_deadline.token().stop_requested()) ||
                        (reference_status == CdclSolveStatus::SAT &&
                         (reference.assignment().size() != variables || not satisfies(clauses, reference.assignment())))) {
                        throw std::runtime_error("Invalid sequential reference result");
                    }
                    reference_verdict->sequential = reference_status;
                }
                if (reference_verdict->sequential != CdclSolveStatus::UNKNOWN) {
                    verdict = reference_verdict->sequential;
                } else if (reference_verdict->observed != CdclSolveStatus::UNKNOWN) {
                    verdict = reference_verdict->observed;
                }
            }
            const auto verdict_text = [&]() -> std::string {
                if (not verdict) {
                    return "UNKNOWN (ref timeout)";
                }
                std::string result = *verdict == CdclSolveStatus::SAT ? "SAT" : "UNSAT";
                if (reference_verdict != nullptr) {
                    if (reference_verdict->sequential != CdclSolveStatus::UNKNOWN) {
                        result += " (ref)";
                    } else {
                        result += *verdict == CdclSolveStatus::SAT
                                    ? " (witness; ref timeout)"
                                    : " (unverified; ref timeout)";
                    }
                }
                return result;
            };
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
            std::optional<Deadline> deadline;
            runner.configuration_started(configuration);
            Bench::Samples durations;
            try {
                durations = runner.run(
                    "construct-and-solve", n,
                    [&] {
                        status = CdclSolveStatus::UNKNOWN;
                        model.clear();
                        if (timeout_ms != 0u) {
                            deadline.emplace(timeout_ms);
                        }
                    },
                    [&] {
                        const auto token = deadline ? deadline->token() : std::stop_token{};
                        if (l == 0u) {
                            using Clock = std::chrono::steady_clock;
                            const auto start = work_output ? Clock::now() : Clock::time_point{};
                            CdclSolver solver(variables, clauses);
                            const auto search_start = work_output ? Clock::now() : Clock::time_point{};
                            status = timeout_ms == 0u ? solver.solve() : solver.solve_boolean(token);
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
                                                                     std::numeric_limits<SizeType>::max(), token, work_output);
                            status = dynamic.status;
                            model = std::move(dynamic.assignment);
                        } else if (requested > 0u) {
                            adaptive = solve_cdcl_adaptive_partitioned(pool, variables, clauses, requested, l,
                                                                       std::numeric_limits<SizeType>::max(), token, work_output, width);
                            status = adaptive.status;
                            model = std::move(adaptive.assignment);
                        } else if (split == 0u) {
                            auto result = solve_cdcl_portfolio(pool, variables, clauses, l,
                                                               std::numeric_limits<SizeType>::max(), token, work_output, width);
                            status = result.status;
                            model = std::move(result.assignment);
                        } else {
                            auto result = solve_cdcl_partitioned(pool, variables, clauses, split, l,
                                                                 std::numeric_limits<SizeType>::max(), token, work_output, width);
                            status = result.status;
                            model = std::move(result.assignment);
                        }
                    },
                    [&] {
                        const bool expired = deadline && deadline->token().stop_requested();
                        deadline.reset();
                        if (status == CdclSolveStatus::UNKNOWN && expired) {
                            throw BenchmarkTimeout{};
                        }
                        if (status == CdclSolveStatus::UNKNOWN ||
                            (verdict && status != *verdict) ||
                            (status == CdclSolveStatus::SAT && (model.size() != variables || not satisfies(clauses, model)))) {
                            throw std::runtime_error("Invalid CDCL portfolio result");
                        }
                        if (not verdict) {
                            verdict = status;
                            reference_verdict->observed = status;
                        }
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
                                static_cast<double>(work_stats.longest_search_time.count())};
                            for (SizeType i = 0u; i < values.size(); ++i) {
                                work_samples[i].add(values[i]);
                            }
                        }
                        ++round;
                    });
            } catch (const BenchmarkTimeout&) {
                has_timeouts = true;
                const bool warmup = round < runner.warmups();
                const unsigned completed = warmup ? 0u : round - runner.warmups();
                timeout_table.add_row({kind, std::to_string(h), std::to_string(e), std::to_string(instance_seed), path, verdict_text(),
                                       std::to_string(l), std::to_string(split), std::to_string(requested), std::to_string(diagnostics), std::to_string(width),
                                       std::to_string(donation_limit), std::to_string(timeout_ms), warmup ? "yes" : "no",
                                       std::to_string(completed), std::to_string(n)});
                LOGGING_PRINTLN("TIMEOUT: " << configuration.label())
                runner.configuration_completed(configuration);
                return;
            }
            const auto expected_text = verdict_text();
            has_completed = true;
            report.add_row({kind, std::to_string(h), std::to_string(e), std::to_string(instance_seed), path, expected_text, std::to_string(l), std::to_string(split), std::to_string(requested), std::to_string(n), std::to_string(diagnostics), std::to_string(width), std::to_string(donation_limit), std::to_string(timeout_ms)},
                           Bench::summarize(durations));
            if (work_output) {
                has_work = true;
                std::vector<std::string> row{kind, std::to_string(h), std::to_string(e), std::to_string(instance_seed), path, expected_text, std::to_string(l),
                                             std::to_string(split), std::to_string(requested), std::to_string(n), std::to_string(width), std::to_string(donation_limit), std::to_string(timeout_ms)};
                for (const auto& metric: work_samples) {
                    row.push_back(Bench::Table::number(Bench::summarize(metric).median));
                }
                work_table.add_row(std::move(row));
            }
            if (requested > 0u) {
                has_preparation = true;
                preparation.add_row({kind, std::to_string(h), std::to_string(e), std::to_string(instance_seed), path, expected_text, std::to_string(l),
                                     std::to_string(requested), std::to_string(diagnostics), std::to_string(width), std::to_string(timeout_ms), std::to_string(adaptive.partition_count),
                                     std::to_string(adaptive.pruned_partitions), std::to_string(adaptive.propagation_probes)},
                                    Bench::summarize(preparation_samples));
            }
            runner.configuration_completed(configuration);
        });
        if (has_completed) {
            report.print();
        }
        if (has_timeouts) {
            LOGGING_PRINTLN("CDCL timed-out configurations (no timing summary; aborted at first timeout)")
            LOGGING_PRINTLN(timeout_table.str())
        }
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
