/**
 * @file noise_processor.hpp
 * @brief Lightweight noise metrics processor with two simple interfaces
 *
 * v3.1 — Streaming architecture: zero heap allocation in hot path.
 * A/C weighting and 1/3 octave bandpass filters are persistent across
 * process_segment() calls, maintaining state for continuous audio streams.
 *
 * Interface 1 (per-segment): process_segment(buffer_start, buffer_end, duration_s)
 *   - Call with raw PCM buffer pointers and desired processing duration
 *   - Default duration_s = 0.01f (10 ms)
 *   - Returns SecondMetrics
 *
 * Interface 2 (aggregation): aggregate_metrics(metrics, count, unit_duration_s)
 *   - Call with an array of valid SecondMetrics
 *   - Weights are supplied by each block’s duration_s
 *   - Returns MinuteMetrics (aggregated indicators)
 */

#pragma once

#include "noise_metrics.hpp"
#include "dose_calculator.hpp"
#include "iir_filter.hpp"
#include "filter_coefficients_48k.hpp"
#include "bandpass_coefficients_48k.hpp"
#include <array>

namespace noise_toolkit {

//==============================================================================
// Noise Processor - Two-Interface Design
//==============================================================================

class NoiseProcessor {
public:
    /**
     * @brief Constructor
     * @param sample_rate Audio sample rate (default 48000 Hz)
     * @param reference_pressure Reference sound pressure (default 20 μPa)
     */
    explicit NoiseProcessor(int sample_rate = 48000,
                            float reference_pressure = REFERENCE_PRESSURE);

    ~NoiseProcessor() = default;

    //==========================================================================
    // Interface 1: Per-Segment Processing
    //==========================================================================

    /**
     * @brief Process audio segment from raw PCM buffer (float)
     *
     * Streaming implementation: A/C weighting and bandpass filters process
     * each sample in-place with zero heap allocation. Filter state persists
     * across calls for continuous audio streams.
     *
     * @param buffer_start Pointer to start of PCM buffer (float samples)
     * @param buffer_end Pointer to end of PCM buffer
     * @param duration_s Duration of audio segment in seconds (default 0.01f = 10ms)
     * @return SecondMetrics containing sound levels, dose and band statistics
     *
     * @note buffer must contain exactly sample_rate_ * duration_s samples
     *       Unsupported sample rate, invalid length or non-finite input returns n_samples == 0.
     *       Use one instance per stream. Call reset() before an unrelated recording.
     */
    SecondMetrics process_segment(const float* buffer_start,
                                   const float* buffer_end,
                                   float duration_s = 0.01f) noexcept;

    //==========================================================================
    // Interface 2: Aggregation
    //==========================================================================

    /**
     * @brief Aggregate multiple metrics into aggregated metrics
     *
     * @param metrics Pointer to array of SecondMetrics
     * @param count Number of metrics to aggregate
     * @param unit_duration_s Retained for compatibility. Uses each valid block’s duration_s.
     * @return MinuteMetrics containing aggregated indicators
     *
     * @note Total time covered is the sum of valid durations. n_samples == 0 is ignored.
     *       Example: unit_duration_s=0.01f, count=6000 -> 60 seconds total
     */
    MinuteMetrics aggregate_metrics(const SecondMetrics* metrics,
                                     int count,
                                     float unit_duration_s = 1.0f) noexcept;

    /**
     * @brief Aggregate from std::array of SecondMetrics
     */
    template<size_t N>
    MinuteMetrics aggregate_metrics(
        const std::array<SecondMetrics, N>& metrics_array,
        float unit_duration_s = 1.0f) noexcept {
        return aggregate_metrics(metrics_array.data(), static_cast<int>(N), unit_duration_s);
    }

    //==========================================================================
    // Utility
    //==========================================================================

    /** Only 48 kHz has validated weighting and band coefficients. */
    bool supported() const noexcept { return sample_rate_ == 48000; }

    /** @brief Get configured sample rate */
    int sample_rate() const { return sample_rate_; }

    /** @brief Get configured reference pressure */
    float reference_pressure() const { return reference_pressure_; }

    /**
     * @brief Reset all persistent state (filters + time weighting)
     *
     * v3.3.2: 因为滤波器状态现在跨 process_segment() 调用持续保留（为了低频正确），
     * 当需要开始一段全新的独立测量时（如设备重新部署、校准后），应显式调用本方法。
     *
     * 重置内容：
     *   - A/C 加权 biquad 状态
     *   - 9 × 1/3 倍频程带通滤波器状态
     *   - LAF/LAS 指数时间计权状态
     */
    void reset() noexcept {
        a_weight_chain_.reset();
        c_weight_chain_.reset();
        for (auto& bf : band_filters_) bf.reset();
        reset_time_weighting();
    }

private:
    int sample_rate_;
    float reference_pressure_;

    // === Persistent filter state (v3.1 streaming architecture) ===

    // A/C weighting biquad chains (pre-computed for 48kHz)
    BiquadChain<A_WEIGHTING_SECTIONS> a_weight_chain_;
    BiquadChain<C_WEIGHTING_SECTIONS> c_weight_chain_;

    // v3.2.1: 1kHz normalization factors applied AFTER biquad chain output
    // (separate from biquad b/a coefficients — see weighting_coefficients_multirate.hpp)
    float a_weight_gain_ = 1.0f;
    float c_weight_gain_ = 1.0f;

    // === v3.3.2/v3.3.3: Exponential time weighting state (IEC 61672-1 §7) ===
    // A/C 加权各两个时间常数（Fast/Slow）= 4 个状态变量
    // Memory cost: 4 × 4 bytes = 16 bytes (almost zero RAM overhead)
    //
    // v3.3.3（方案 C）：删除 Z 加权的时间计权状态——Z 无加权，其瞬时时间计权实用价值低，
    // 避免每样本 4 组乘加浪费。A/C 保留（C 有低频评估 / LCpeak 配套用途）。
    //
    // Formula: state = α · state + (1−α) · y²
    //   α_F = exp(−1 / (0.125 · fs))  // Fast time constant τ=125ms
    //   α_S = exp(−1 / (1.0   · fs))  // Slow time constant τ=1s
    //
    // Initialized to 0; first process_segment() builds up from zero (transient period ~τ).
    // 滤波器状态跨调用持续保留（不重置），与商用 Class 1 声级计一致。
    float laf_sq_a_{0.0f};   // A-weighted Fast time-weighted power state (τ=125ms)
    float las_sq_a_{0.0f};   // A-weighted Slow time-weighted power state (τ=1s)
    float laf_sq_c_{0.0f};   // C-weighted Fast time-weighted power state
    float las_sq_c_{0.0f};   // C-weighted Slow time-weighted power state

    // 9 × 1/3 octave bandpass filters (persistent)
    BiquadFilter band_filters_[9] = {
        BiquadFilter(1.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f),
        BiquadFilter(1.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f),
        BiquadFilter(1.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f),
        BiquadFilter(1.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f),
        BiquadFilter(1.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f),
        BiquadFilter(1.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f),
        BiquadFilter(1.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f),
        BiquadFilter(1.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f),
        BiquadFilter(1.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f)
    };

    /** @brief Reset all time-weighting state (call on power-on or sample-rate change) */
    void reset_time_weighting() noexcept {
        laf_sq_a_ = las_sq_a_ = laf_sq_c_ = las_sq_c_ = 0.0f;
    }
};

} // namespace noise_toolkit
