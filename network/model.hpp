#pragma once
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <istream>
#include <optional>
#include <string>
#include <vector>

namespace handoff {

using Time = std::int64_t;
using Rate = std::int64_t;
constexpr Time ticks_per_second = 1000000;
constexpr std::size_t max_cells = 262144;
constexpr double max_concentration = 1000000;

struct Node {
    std::string name;
};

struct Pipe {
    std::string name;
    std::size_t from{}, to{}, cells{};
    double length{}, litres{}, initial{};
    double cell_volume() const noexcept { return litres / cells; }
};

enum class PortKind { supply, outlet };
struct Port {
    std::string name;
    std::size_t node{};
    PortKind kind{};
};

struct PortFlow {
    Rate rate{};
    double concentration{};
};

// Inclusive integer flow interval [low, high] in mL/s. A pipe interval used by
// the certificate feature must straddle zero (the direction is the unknown);
// terminal intervals stay non-negative because terminal rates are non-negative.
struct RateRange {
    Rate low{};
    Rate high{};

    std::size_t integer_count() const noexcept {
        return static_cast<std::size_t>(high - low + 1);
    }
    Rate largest_abs() const noexcept {
        return std::max(std::abs(low), std::abs(high));
    }
};

struct Period {
    std::string name;
    Time duration{};
    std::vector<Rate> pipe_flows;
    std::vector<PortFlow> port_flows;
    Time max_step{};
    // Parallel to pipe_flows/port_flows: engaged only when the row was declared
    // as an interval. Empty optional means the meter is a trusted fixed value.
    std::vector<std::optional<RateRange>> pipe_ranges{};
    std::vector<std::optional<RateRange>> port_ranges{};
};

struct Window {
    std::string name;
    std::size_t port{};
    Time begin{}, end{};
    double minimum_volume{}, maximum_assay{};
};

struct Seed {
    std::size_t pipe{}, first{}, limit{};
    double assay{};
};

struct Event {
    Time at{};
    std::vector<std::size_t> closing;
    std::vector<std::size_t> opening;
};

struct Plan {
    Time requested_step{};
    std::vector<Node> nodes;
    std::vector<Pipe> pipes;
    std::vector<Port> ports;
    std::vector<Period> periods;
    std::vector<Window> windows;
    std::vector<Seed> seeds;
    std::vector<std::size_t> offsets;
    std::vector<Time> period_ends;
    std::vector<Event> events;
    std::size_t cell_count() const noexcept { return offsets.back(); }
    Time duration() const noexcept { return period_ends.back(); }
};

double seconds(Time duration) noexcept;
double litres_per_second(Rate rate) noexcept;
long double planned_volume(const Plan& plan, const Window& window);
void compile(Plan& plan);
Plan read_plan(std::istream& input);
Plan load_plan(const std::filesystem::path& input);

}
