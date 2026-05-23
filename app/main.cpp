// app/main.cpp

#include <dans/development_markers.hpp>  // IWYU pragma: keep
#include <dans/types.hpp>
//
#include <array>
#include <bit>
#include <cmath>
#include <concepts>
#include <exception>  // IWYU pragma: keep
#include <optional>
#include <print>
#include <variant>

namespace dans::cuemu
{
struct Config
{
    usize warp_threads;
    usize compute_unit_count_i32;
    usize compute_unit_count_f32;
    usize compute_unit_count_f64;
    usize compute_unit_pipeline_steps_i32;
    usize compute_unit_pipeline_steps_f32;
    usize compute_unit_pipeline_steps_f64;
    usize resident_warps;
    usize register_file_entries;
};
constexpr Config k_config{
    .warp_threads = 4,
    .compute_unit_count_i32 = 2,
    .compute_unit_count_f32 = 2,
    .compute_unit_count_f64 = 1,
    .compute_unit_pipeline_steps_i32 = 4,
    .compute_unit_pipeline_steps_f32 = 4,
    .compute_unit_pipeline_steps_f64 = 8,
    .resident_warps = 4,
    .register_file_entries = 256,
};

[[maybe_unused]] constexpr usize k_dispatch_cycles_f32{
    k_config.warp_threads / k_config.compute_unit_count_f32
};
[[maybe_unused]] constexpr usize k_registers_per_lane{
    k_config.register_file_entries / (k_config.resident_warps * k_config.warp_threads)
};

static_assert(k_config.warp_threads % k_config.compute_unit_count_f32 == 0);
static_assert(k_config.warp_threads >= k_config.compute_unit_count_f32);
static_assert(
    k_config.register_file_entries % (k_config.resident_warps * k_config.warp_threads) == 0
);
static_assert(
    k_config.resident_warps * k_dispatch_cycles_f32 >= k_config.compute_unit_pipeline_steps_f32
);

using Cycle = u64;

template <typename T>
concept IntegerOperand = std::same_as<T, i32>;

template <typename T>
concept FloatingOperand = std::same_as<T, f32> || std::same_as<T, f64>;

template <typename T>
concept ComputeOperand = IntegerOperand<T> || FloatingOperand<T>;

struct LaneAddress
{
    u8 warp_id{};
    u8 lane_id{};
    u8 reg_index{};
};
static_assert(sizeof(LaneAddress) == 3);
static_assert(alignof(LaneAddress) == 1);

constexpr auto to_flat_index(LaneAddress addr) -> usize
{
    const auto lane_flat_id = addr.warp_id * k_config.warp_threads + addr.lane_id;
    return lane_flat_id * k_registers_per_lane + addr.reg_index;
}

template <ComputeOperand T>
struct PipeSlot
{
    alignas(4) LaneAddress dest{};
    T in1{};
    T in2{};
    T out{};
};

template <ComputeOperand T>
inline constexpr usize k_pipeline_stages_for = 0;
template <>
inline constexpr usize k_pipeline_stages_for<i32>{k_config.compute_unit_pipeline_steps_i32};
template <>
inline constexpr usize k_pipeline_stages_for<f32>{k_config.compute_unit_pipeline_steps_f32};
template <>
inline constexpr usize k_pipeline_stages_for<f64>{k_config.compute_unit_pipeline_steps_f64};

using RegisterFile = std::array<u32, k_config.register_file_entries>;

template <ComputeOperand T>
struct ComputeUnit
{
    static constexpr usize k_stages{k_pipeline_stages_for<T>};
    std::array<std::optional<PipeSlot<T>>, k_stages> stages{};
};

using AnyComputeUnit = std::variant<ComputeUnit<i32>, ComputeUnit<f32>, ComputeUnit<f64>>;

// scheduler-side helpers: bit-cast operand values into and out of the 32-bit register slots
template <ComputeOperand T>
auto read_operand(const RegisterFile& rf, LaneAddress addr) -> T
    requires(sizeof(T) == sizeof(u32))
{
    return std::bit_cast<T>(rf[to_flat_index(addr)]);
}

template <ComputeOperand T>
auto write_operand(mut RegisterFile& rf, LaneAddress addr, T value) -> void
    requires(sizeof(T) == sizeof(u32))
{
    rf[to_flat_index(addr)] = std::bit_cast<u32>(value);
}

// drain stage[k-1], shift down, leave stage[0] empty for the scheduler
template <FloatingOperand T>
auto step(mut ComputeUnit<T>& cu, mut RegisterFile& rf) -> void
{
    constexpr auto k_last = ComputeUnit<T>::k_stages - 1;
    if (mut auto& last = cu.stages[k_last]; last.has_value())
    {
        last->out = std::fma(last->in1, last->in2, last->out);
        if constexpr (sizeof(T) == sizeof(u32))
        {
            write_operand<T>(rf, last->dest, last->out);
        }
    }
    for (mut usize i = ComputeUnit<T>::k_stages - 1; i > 0; --i)
    {
        cu.stages[i] = cu.stages[i - 1];
    }
    cu.stages[0].reset();
}

auto step(mut ComputeUnit<i32>& cu, mut RegisterFile& rf) -> void
{
    (void) cu;
    (void) rf;
    // integer pipeline not implemented yet
}

// scheduler entry point: read operands from the register file, drop the op into stage[0]
template <FloatingOperand T>
auto issue_fma(
    mut ComputeUnit<T>& cu,
    const RegisterFile& rf,
    LaneAddress src_a,
    LaneAddress src_b,
    LaneAddress src_c,
    LaneAddress dest
) -> void
{
    cu.stages[0] = PipeSlot<T>{
        .dest = dest,
        .in1 = read_operand<T>(rf, src_a),
        .in2 = read_operand<T>(rf, src_b),
        .out = read_operand<T>(rf, src_c),
    };
}

struct SMSP
{
    RegisterFile register_file{};
    std::array<ComputeUnit<i32>, k_config.compute_unit_count_i32> cu_i32{};
    std::array<ComputeUnit<f32>, k_config.compute_unit_count_f32> cu_fp32{};
    std::array<ComputeUnit<f64>, k_config.compute_unit_count_f64> cu_fp64{};
};

auto step(mut SMSP& smsp) -> void
{
    for (mut auto& cu : smsp.cu_i32)
    {
        step(cu, smsp.register_file);
    }
    for (mut auto& cu : smsp.cu_fp32)
    {
        step(cu, smsp.register_file);
    }
    for (mut auto& cu : smsp.cu_fp64)
    {
        step(cu, smsp.register_file);
    }
}

struct SMContext
{
    Cycle cycle{0};
    SMSP smsp{};  // Later: std::array<SMSP, 4> smsps{};
};

auto step(mut SMContext& ctx) -> void
{
    step(ctx.smsp);
    ++ctx.cycle;
}

}  // namespace dans::cuemu

def main() -> int
{
    using namespace dans;
    using namespace dans::cuemu;

    mut SMContext sm{};

    constexpr LaneAddress a_addr{.warp_id = 0, .lane_id = 0, .reg_index = 0};
    constexpr LaneAddress b_addr{.warp_id = 0, .lane_id = 0, .reg_index = 1};
    constexpr LaneAddress c_addr{.warp_id = 0, .lane_id = 0, .reg_index = 2};

    // 1.0f * 1.0f + 2.0f = 3.0f
    write_operand<f32>(sm.smsp.register_file, a_addr, 1.0f);
    write_operand<f32>(sm.smsp.register_file, b_addr, 1.0f);
    write_operand<f32>(sm.smsp.register_file, c_addr, 2.0f);

    std::println(
        "cycle {:>3}: rf[0..2] = {:08x} {:08x} {:08x}",
        sm.cycle,
        sm.smsp.register_file[0],
        sm.smsp.register_file[1],
        sm.smsp.register_file[2]
    );

    issue_fma<f32>(sm.smsp.cu_fp32[0], sm.smsp.register_file, a_addr, b_addr, c_addr, c_addr);

    for (mut usize i = 0; i < ComputeUnit<f32>::k_stages; ++i)
    {
        step(sm);
        std::println(
            "cycle {:>3}: rf[0..2] = {:08x} {:08x} {:08x}",
            sm.cycle,
            sm.smsp.register_file[0],
            sm.smsp.register_file[1],
            sm.smsp.register_file[2]
        );
    }

    std::println("expected   rf[2]    = {:08x}  (bit pattern of 3.0f)", std::bit_cast<u32>(3.0f));
}
