/***************************************************************************
 *            benchmarks/cdcl_benchmark_instances.hpp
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

/** @file cdcl_benchmark_instances.hpp
 *  @brief Reproducible CNF generators and DIMACS input for benchmarks.
 */
#ifndef ARIADNE_CDCL_BENCHMARK_INSTANCES_HPP
#define ARIADNE_CDCL_BENCHMARK_INSTANCES_HPP

#include <algorithm>
#include <array>
#include <istream>
#include <limits>
#include <optional>
#include <random>
#include <sstream>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "cdcl/cdcl_solver.hpp"

namespace Ariadne::CdclBenchmark {

struct Instance {
    SizeType variables = 0u;
    std::vector<BooleanClause> clauses;
    std::optional<CdclSolveStatus> expected;
};

inline std::vector<BooleanClause> make_pigeonhole(SizeType pigeons, SizeType holes) {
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


// Connected cubic graph: cycle on 2*size vertices plus a seeded perfect
// matching between its halves. At most two rotations collide with cycle
// edges, so a valid rotation exists for size >= 3.
inline Instance make_tseitin(SizeType size, Bool inconsistent, unsigned seed) {
    if (size < 3u || size > 512u) {
        throw std::invalid_argument("Tseitin size must be in [3,512]");
    }
    std::mt19937 rng(seed);
    const SizeType vertices = 2u * size;
    std::vector<SizeType> matching;
    for (SizeType i = 0u; i < size; ++i) {
        matching.push_back(size + i);
    }
    for (SizeType i = size; i > 1u; --i) {
        std::swap(matching[i - 1u], matching[static_cast<SizeType>(rng()) % i]);
    }
    while (matching.front() == vertices - 1u || matching.back() == size) {
        std::rotate(matching.begin(), matching.begin() + 1, matching.end());
    }
    std::vector<SizeType> matching_edge(vertices);
    for (SizeType i = 0u; i < size; ++i) {
        matching_edge[i] = vertices + i;
        matching_edge[matching[i]] = vertices + i;
    }
    Instance instance{3u * size, {}, inconsistent ? CdclSolveStatus::UNSAT : CdclSolveStatus::SAT};
    std::vector<Bool> planted(instance.variables);
    std::vector<SizeType> labels(instance.variables);
    for (SizeType i = 0u; i < instance.variables; ++i) {
        planted[i] = (rng() & 1u) != 0u;
        labels[i] = i;
    }
    for (SizeType i = labels.size(); i > 1u; --i) {
        std::swap(labels[i - 1u], labels[static_cast<SizeType>(rng()) % i]);
    }
    for (SizeType vertex = 0u; vertex < vertices; ++vertex) {
        const std::array<SizeType, 3u> edges{
            (vertex + vertices - 1u) % vertices, vertex, matching_edge[vertex]};
        Bool charge = false;
        for (auto edge: edges) {
            charge = charge != planted[edge];
        }
        // Every edge occurs in two equations. Flipping one charge makes
        // their XOR inconsistent; otherwise the planted model is a witness.
        if (inconsistent && vertex == 0u) {
            charge = not charge;
        }
        for (SizeType mask = 0u; mask < 8u; ++mask) {
            Bool parity = false;
            BooleanClause forbidden;
            for (SizeType k = 0u; k < edges.size(); ++k) {
                const Bool bit = ((mask >> k) & 1u) != 0u;
                parity = parity != bit;
                forbidden.emplace_back(labels[edges[k]], not bit);
            }
            if (parity != charge) {
                instance.clauses.push_back(std::move(forbidden));
            }
        }
    }
    return instance;
}

// Explicit modulo sampling gives reproducible sequences across standard
// libraries (with small modulo bias). Clauses have three distinct variables.
inline Instance make_random_3sat(SizeType variables, Bool dense, Bool plant, unsigned seed) {
    if (variables < 3u || variables > 10000u) {
        throw std::invalid_argument("Random 3-SAT size must be in [3,10000]");
    }
    std::mt19937 rng(seed);
    Instance instance{variables, {}, std::nullopt};
    std::vector<Bool> planted(variables);
    if (plant) {
        instance.expected = CdclSolveStatus::SAT;
        for (SizeType i = 0u; i < variables; ++i) {
            planted[i] = (rng() & 1u) != 0u;
        }
    }
    const SizeType count = dense ? (43u * variables + 5u) / 10u : 4u * variables;
    instance.clauses.reserve(count);
    for (SizeType i = 0u; i < count; ++i) {
        std::array<SizeType, 3u> vars{};
        for (SizeType k = 0u; k < vars.size(); ++k) {
            SizeType variable;
            do {
                variable = static_cast<SizeType>(rng()) % variables;
            } while ((k >= 1u && variable == vars[0u]) ||
                     (k >= 2u && variable == vars[1u]));
            vars[k] = variable;
        }
        std::array<Bool, 3u> positive{};
        Bool satisfied = false;
        for (SizeType k = 0u; k < vars.size(); ++k) {
            positive[k] = (rng() & 1u) != 0u;
            satisfied = satisfied || (positive[k] == planted[vars[k]]);
        }
        if (plant && not satisfied) {
            const SizeType k = static_cast<SizeType>(rng()) % vars.size();
            positive[k] = planted[vars[k]];
        }
        BooleanClause clause;
        for (SizeType k = 0u; k < vars.size(); ++k) {
            clause.emplace_back(vars[k], positive[k]);
        }
        instance.clauses.push_back(std::move(clause));
    }
    return instance;
}

/** @brief Read plain-text DIMACS CNF, including multiline and empty clauses.
 *  @details Validate header, literal range, zero terminators and clause count.
 *  An optional percent end marker is accepted.
 */
inline Instance read_dimacs(std::istream& input) {
    Instance instance;
    bool header_seen = false;
    SizeType declared_clauses = 0u;
    BooleanClause current;
    std::string line;
    while (std::getline(input, line)) {
        std::istringstream stream(line);
        std::string token;
        if (not (stream >> token) || token == "c") {
            continue;
        }
        if (token == "%") {
            break;
        }
        if (token == "p") {
            std::string format;
            std::string extra;
            long long variable_count = 0;
            long long clause_count = 0;
            if (header_seen || not (stream >> format >> variable_count >> clause_count) ||
                format != "cnf" || (stream >> extra) || variable_count < 0 ||
                variable_count > std::numeric_limits<Int>::max() || clause_count < 0 ||
                static_cast<unsigned long long>(clause_count) > std::numeric_limits<SizeType>::max()) {
                throw std::invalid_argument("Invalid DIMACS CNF header");
            }
            instance.variables = static_cast<SizeType>(variable_count);
            declared_clauses = static_cast<SizeType>(clause_count);
            header_seen = true;
            continue;
        }
        if (not header_seen) {
            throw std::invalid_argument("Missing DIMACS CNF header");
        }
        do {
            std::istringstream literal_stream(token);
            Int literal = 0;
            char extra;
            if (not (literal_stream >> literal) || (literal_stream >> extra)) {
                throw std::invalid_argument("Invalid DIMACS literal");
            }
            if (literal == 0) {
                instance.clauses.push_back(std::move(current));
                current.clear();
                if (instance.clauses.size() > declared_clauses) {
                    throw std::invalid_argument("Too many DIMACS clauses");
                }
            } else {
                const auto decoded = BooleanLiteral::from_dimacs(literal);
                if (decoded.variable() >= instance.variables) {
                    throw std::invalid_argument("DIMACS variable exceeds header");
                }
                current.push_back(decoded);
            }
        } while (stream >> token);
    }
    if (input.bad() || not header_seen || not current.empty() ||
        instance.clauses.size() != declared_clauses) {
        throw std::invalid_argument("Incomplete DIMACS CNF");
    }
    return instance;
}

} // namespace Ariadne::CdclBenchmark
#endif // ARIADNE_CDCL_BENCHMARK_INSTANCES_HPP
