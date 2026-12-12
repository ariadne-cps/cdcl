/***************************************************************************
 *            benchmarks/cdcl_benchmark_theory.hpp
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

/** @file cdcl_benchmark_theory.hpp
 *  @brief Exact finite-domain polynomial theory for CDCL(T) experiments.
 */
#ifndef ARIADNE_CDCL_BENCHMARK_THEORY_HPP
#define ARIADNE_CDCL_BENCHMARK_THEORY_HPP

#include <array>
#include <chrono>
#include <cstdint>
#include <optional>
#include <random>
#include <stdexcept>
#include <stop_token>
#include <utility>
#include <vector>

#include "cdcl/cdcl_solver.hpp"
#include "cdcl_benchmark_instances.hpp"

namespace Ariadne::CdclBenchmark {

/** @brief Integer quadratic predicate on a bounded two-dimensional grid. */
struct GridAtom {
    std::array<std::int64_t, 6u> coefficients{};
    bool evaluate(std::int64_t x, std::int64_t y) const {
        const auto& c = coefficients;
        return c[0] * x * x + c[1] * x * y + c[2] * y * y +
                   c[3] * x + c[4] * y + c[5] >=
               0;
    }
};

using GridPoint = std::pair<std::int64_t, std::int64_t>;

/** @brief Formula over shared polynomial atoms; grid is an exact finite theory. */
struct GridInstance {
    unsigned side;
    std::vector<GridAtom> atoms;
    std::vector<BooleanClause> clauses;

    bool satisfies(const CdclAssignment& assignment, GridPoint point) const {
        for (SizeType i = 0u; i < atoms.size(); ++i) {
            if (assignment.at(i) && *assignment[i] != atoms[i].evaluate(point.first, point.second)) {
                return false;
            }
        }
        return true;
    }

    bool formula_at(GridPoint point) const {
        for (const auto& clause: clauses) {
            bool any = false;
            for (const auto literal: clause) {
                any = any || (atoms.at(literal.variable()).evaluate(point.first, point.second) == literal.positive());
            }
            if (not any) {
                return false;
            }
        }
        return true;
    }

    /** @brief Independent of CDCL: evaluate CNF directly at each finite point. */
    std::optional<GridPoint> reference() const {
        for (unsigned y = 0u; y < side; ++y) {
            for (unsigned x = 0u; x < side; ++x) {
                const GridPoint point{x, y};
                if (formula_at(point)) {
                    return point;
                }
            }
        }
        return std::nullopt;
    }
};

inline GridInstance make_grid_instance(unsigned side, unsigned atoms, unsigned seed, bool planted) {
    if (side == 0u || side > 512u || atoms < 3u || atoms > 128u) {
        throw std::invalid_argument("Grid side must be in [1,512], atoms in [3,128]");
    }
    std::mt19937 rng(seed);
    GridInstance result{side, {}, {}};
    const GridPoint witness{rng() % side, rng() % side};
    for (unsigned i = 0u; i < atoms; ++i) {
        GridAtom atom;
        for (SizeType k = 0u; k < 5u; ++k) {
            atom.coefficients[k] = static_cast<std::int64_t>(rng() % 9u) - 4;
        }
        const std::int64_t x = static_cast<std::int64_t>(rng() % side);
        const std::int64_t y = static_cast<std::int64_t>(rng() % side);
        const auto& c = atom.coefficients;
        // Select a threshold at a seeded point so atoms are not all constant.
        atom.coefficients[5] = -(c[0] * x * x + c[1] * x * y + c[2] * y * y + c[3] * x + c[4] * y);
        result.atoms.push_back(atom);
    }
    result.clauses = make_random_3sat(atoms, false, false, seed).clauses;
    if (planted) {
        for (auto& clause: result.clauses) {
            bool any = false;
            for (const auto literal: clause) {
                any = any || (result.atoms[literal.variable()].evaluate(witness.first, witness.second) == literal.positive());
            }
            if (not any) {
                const SizeType k = static_cast<SizeType>(rng()) % clause.size();
                const SizeType variable = clause[k].variable();
                clause[k] = BooleanLiteral(variable, result.atoms[variable].evaluate(witness.first, witness.second));
            }
        }
    }
    return result;
}

/** @brief Benchmark-only cooperative interruption; not a theory conflict. */
struct GridTimeout {};

/** @brief Exact oracle scanning finite points, with sound blocking explanations.
 *  @details Eager checks every partial assignment; lazy checks only complete
 *  assignments. Failure returns the negation of the assigned literals, which
 *  is a globally valid theory clause. This is not a continuous-real solver.
 */
class GridTheory : public CdclTheory {
  public:
    GridTheory(const GridInstance& instance, bool eager, std::stop_token stop = {})
        : _instance(instance), _eager(eager), _stop(stop) {}

    SizeType calls = 0u;
    SizeType scans = 0u;
    SizeType points = 0u;
    SizeType evaluations = 0u;
    SizeType conflicts = 0u;
    std::chrono::nanoseconds elapsed{};
    std::optional<GridPoint> witness;

    CdclTheoryFeedback check_partial(const CdclAssignment& assignment) override {
        if (_stop.stop_requested()) {
            throw GridTimeout{};
        }
        ++calls;
        BooleanClause explanation;
        for (SizeType i = 0u; i < assignment.size(); ++i) {
            if (assignment[i]) {
                explanation.emplace_back(i, not *assignment[i]);
            }
        }
        witness.reset();
        if (explanation.empty() || (not _eager && explanation.size() != assignment.size())) {
            return CdclTheoryFeedback::consistent();
        }
        const auto start = std::chrono::steady_clock::now();
        ++scans;
        for (unsigned y = 0u; y < _instance.side; ++y) {
            if (_stop.stop_requested()) {
                throw GridTimeout{};
            }
            for (unsigned x = 0u; x < _instance.side; ++x) {
                ++points;
                bool matches = true;
                for (auto literal: explanation) {
                    ++evaluations;
                    if (_instance.atoms[literal.variable()].evaluate(x, y) == literal.positive()) {
                        matches = false;
                        break;
                    }
                }
                if (matches) {
                    witness = GridPoint{x, y};
                    elapsed += std::chrono::steady_clock::now() - start;
                    return CdclTheoryFeedback::consistent();
                }
            }
        }
        elapsed += std::chrono::steady_clock::now() - start;
        ++conflicts;
        return CdclTheoryFeedback::conflict(std::move(explanation));
    }

  private:
    const GridInstance& _instance;
    bool _eager;
    std::stop_token _stop;
};

} // namespace Ariadne::CdclBenchmark
#endif
