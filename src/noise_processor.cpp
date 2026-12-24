/**
 * @file noise_processor.cpp
 * @brief NoiseProcessor implementation — v3.1 streaming architecture
 *
 * Zero heap allocation in hot path. A/C weighting and bandpass filters
 * process each sample in-place. Filter state persists across calls.
 */

#include "noise_processor.hpp"
#include "signal_utils.hpp"
#include "iir_filter.hpp"
#include "math_constants.hpp"
#include "weighting_coefficients_multirate.hpp"
#include <algorithm>
#include <cmath>

namespace noise_toolkit {

namespace {

inline float db_to_power(float db) {
    if (db <= -100.0f) return 0.0f;
    return std::pow(10.0f, db / 10.0f);
}

inline float power_to_db(float power) {
    if (power <= 0.0f) return -INFINITY;
    return 10.0f * std::log10(power);
}

} // anonymous namespace

NoiseProcessor::NoiseProcessor(int sample_rate, float reference_pressure)
    : sample_rate_(sample_rate),
      reference_pressure_(reference_pressure) {

    const auto* entry = find_weighting_entry(sample_rate_);
    if (!entry) return;  // Unsupported configuration. No fallback to an unverified filter.
    static_assert(WEIGHTING_TABLE[0].a_count == A_WEIGHTING_SECTIONS);
    static_assert(WEIGHTING_TABLE[0].c_count == C_WEIGHTING_SECTIONS);
    for (int i = 0; i < entry->a_count && i < static_cast<int>(A_WEIGHTING_SECTIONS); ++i) {
        a_weight_chain_.sections[i].b0 = entry->a[i].b0;
        a_weight_chain_.sections[i].b1 = entry->a[i].b1;
        a_weight_chain_.sections[i].b2 = entry->a[i].b2;
        a_weight_chain_.sections[i].a0 = 1.0f;
        a_weight_chain_.sections[i].a1 = entry->a[i].a1;
        a_weight_chain_.sections[i].a2 = entry->a[i].a2;
    }
    for (int i = 0; i < entry->c_count && i < static_cast<int>(C_WEIGHTING_SECTIONS); ++i) {
        c_weight_chain_.sections[i].b0 = entry->c[i].b0;
        c_weight_chain_.sections[i].b1 = entry->c[i].b1;
        c_weight_chain_.sections[i].b2 = entry->c[i].b2;
        c_weight_chain_.sections[i].a0 = 1.0f;
        c_weight_chain_.sections[i].a1 = entry->c[i].a1;
        c_weight_chain_.sections[i].a2 = entry->c[i].a2;
    }
    // v3.2.1: store 1kHz gain factor separately (applied post-filter)
    a_weight_gain_ = entry->a_gain;
    c_weight_gain_ = entry->c_gain;
    for (size_t i = 0; i < 9; ++i) {
        const auto& c = BANDPASS_COEFFS_48K[i];
        band_filters_[i] = BiquadFilter(c.b0, c.b1, c.b2, 1.0f, c.a1, c.a2);
    }
    reset();
}

SecondMetrics NoiseProcessor::process_segment(const float* buffer_start,
                                                const float* buffer_end,
                                                float duration_s) noexcept {
    if (!supported() || !buffer_start || !buffer_end || buffer_end <= buffer_start ||
        !(duration_s > 0.0f) || !std::isfinite(duration_s)) return {};
    const auto n = static_cast<size_t>(buffer_end - buffer_start);
    // Keep the original floor(fs*duration) contract for fractional cycles.
    // Also accept a duration reconstructed from the integer sample count.
    const float exact = sample_rate_ * duration_s;
    if (n > INT32_MAX || (std::floor(exact) != static_cast<float>(n) &&
                          duration_s != static_cast<float>(n) / sample_rate_))
        return {};
    // Reject a corrupt block before advancing any persistent filter.
    for (size_t i = 0; i < n; ++i)
        if (!std::isfinite(buffer_start[i])) return {};

    SecondMetrics m;
    m.duration_s = duration_s;
    m.n_samples = static_cast<int32_t>(n);

    // ---------------------------------------------------------------
    // Power states persist across calls. Only the per-block maxima restart.
    const float alpha_F = std::exp(-1.0f / (0.125f * static_cast<float>(sample_rate_)));  // Fast τ=125ms
    const float alpha_S = std::exp(-1.0f / (1.0f   * static_cast<float>(sample_rate_)));  // Slow τ=1s
    const float one_minus_alpha_F = 1.0f - alpha_F;
    const float one_minus_alpha_S = 1.0f - alpha_S;

    // One pass for weighting, moments, peaks and exponential time weighting.
    float sum_x = 0.0f, sum_x2 = 0.0f, sum_x3 = 0.0f, sum_x4 = 0.0f;
    float sum_a1 = 0.0f, sum_a2 = 0.0f, sum_a3 = 0.0f, sum_a4 = 0.0f;
    float sum_c1 = 0.0f, sum_c2 = 0.0f, sum_c3 = 0.0f, sum_c4 = 0.0f;
    float sum_a_sq = 0.0f, sum_c_sq = 0.0f, sum_z_sq = 0.0f;
    float max_fa = 0.0f, max_sa = 0.0f, max_sc = 0.0f;
    float peak_z = 0.0f, peak_c = 0.0f, peak_a = 0.0f;   // v3.3.0: track A-weighted peak

    for (size_t i = 0; i < n; ++i) {
        float z = buffer_start[i];
        float a = a_weight_chain_.process(z) * a_weight_gain_;
        float c = c_weight_chain_.process(z) * c_weight_gain_;

        // Raw moments (Z signal)
        float z2 = z * z;
        sum_x += z;
        sum_x2 += z2;
        sum_x3 += z2 * z;
        sum_x4 += z2 * z2;

        // A-weighted moments (for kurtosis)
        float a2 = a * a;
        sum_a1 += a;
        sum_a2 += a2;
        sum_a3 += a2 * a;
        sum_a4 += a2 * a2;

        // C-weighted moments (for kurtosis)
        float c2 = c * c;
        sum_c1 += c;
        sum_c2 += c2;
        sum_c3 += c2 * c;
        sum_c4 += c2 * c2;

        // Energy accumulators for Leq
        sum_a_sq += a2;
        sum_c_sq += c2;
        sum_z_sq += z2;

        // === v3.3.2/v3.3.3: Exponential time weighting state update ===
        // state = α·state + (1−α)·y²
        // This gives LAF/LAS/LCF/LCS readings that are time-weighted SPL (IEC 61672-1 §7).
        // The state persists across process_segment() calls, so readings are continuous.
        // v3.3.3（方案 C）：仅 A/C 保持时间计权，Z 已移除（无加权，实用价值低）。
        laf_sq_a_ = alpha_F * laf_sq_a_ + one_minus_alpha_F * a2;
        las_sq_a_ = alpha_S * las_sq_a_ + one_minus_alpha_S * a2;
        laf_sq_c_ = alpha_F * laf_sq_c_ + one_minus_alpha_F * c2;
        las_sq_c_ = alpha_S * las_sq_c_ + one_minus_alpha_S * c2;

        max_fa = std::max(max_fa, laf_sq_a_);
        max_sa = std::max(max_sa, las_sq_a_);
        max_sc = std::max(max_sc, las_sq_c_);

        // Peak tracking (v3.3.0: +peak_a for A-weighted peak level)
        float abs_z = std::abs(z);
        float abs_c = std::abs(c);
        float abs_a = std::abs(a);
        if (abs_z > peak_z) peak_z = abs_z;
        if (abs_c > peak_c) peak_c = abs_c;
        if (abs_a > peak_a) peak_a = abs_a;
    }

    // Store raw moments
    m.sum_x = sum_x;
    m.sum_x2 = sum_x2;
    m.sum_x3 = sum_x3;
    m.sum_x4 = sum_x4;

    // Kurtosis from raw moments (all three weightings)
    m.beta_kurtosis = calculate_kurtosis_from_moments(m.n_samples, sum_x, sum_x2, sum_x3, sum_x4);
    m.kurtosis_total = m.beta_kurtosis;  // Z-weighted kurtosis (same as beta)
    m.kurtosis_a_weighted = calculate_kurtosis_from_moments(m.n_samples, sum_a1, sum_a2, sum_a3, sum_a4);
    m.kurtosis_c_weighted = calculate_kurtosis_from_moments(m.n_samples, sum_c1, sum_c2, sum_c3, sum_c4);

    // Leq calculations
    auto calc_leq_from_sum_sq = [this](float sum_sq, size_t n_) -> float {
        if (n_ == 0) return -INFINITY;
        float rms = std::sqrt(sum_sq / n_);
        if (rms <= 0) return -INFINITY;
        return 20.0f * std::log10(rms / reference_pressure_);
    };

    m.LAeq = calc_leq_from_sum_sq(sum_a_sq, n);
    m.LCeq = calc_leq_from_sum_sq(sum_c_sq, n);
    m.LZeq = calc_leq_from_sum_sq(sum_z_sq, n);

    // Peak calculations (v3.3.0: +LAPeak for A-weighted peak level)
    m.LZPeak  = (peak_z > 0) ? (20.0f * std::log10(peak_z / reference_pressure_)) : -INFINITY;
    m.LCPeak  = (peak_c > 0) ? (20.0f * std::log10(peak_c / reference_pressure_)) : -INFINITY;
    m.LAPeak  = (peak_a > 0) ? (20.0f * std::log10(peak_a / reference_pressure_)) : -INFINITY;

    // v3.3.2: LAF/LAS readings from exponential time weighting state
    // LAF = 10·log10(laf_sq_a_) → A-weighted Fast (τ=125ms) time-weighted SPL
    // LAS = 10·log10(las_sq_a_) → A-weighted Slow (τ=1s) time-weighted SPL
    //
    // 换算常数推导：LAeq = 10·log10(state / p_ref²) = 10·log10(state) − 20·log10(p_ref)
    // 当 p_ref = 20 μPa 时，−20·log10(20e-6) = +93.9794 dB
    const float ref_sq_db = -20.0f * std::log10(reference_pressure_);   // ≈ 93.9794 dB
    auto state_to_db = [ref_sq_db](float state_sq) -> float {
        if (state_sq <= 0) return -INFINITY;
        return 10.0f * std::log10(state_sq) + ref_sq_db;
    };

    m.LAF  = state_to_db(laf_sq_a_);   // Fast time-weighted SPL (τ=125ms)
    m.LAS  = state_to_db(las_sq_a_);   // Slow time-weighted SPL (τ=1s)
    // v3.3.3（方案 C）：C 计权同步输出 LCF/LCS（C 在低频同样有建立时间问题，且为 LCpeak 配套）
    m.LCF  = state_to_db(laf_sq_c_);   // C-weighted Fast (τ=125ms)
    m.LCS  = state_to_db(las_sq_c_);   // C-weighted Slow (τ=1s)

    // Track maxima within this block while keeping the weighting states continuous.
    m.LAFmax = state_to_db(max_fa);
    m.LASmax = state_to_db(max_sa);
    m.LCSmax = state_to_db(max_sc);

    // Dose calculations
    if (m.LAeq > 0) {
        const auto& prof_n = DoseCalculator::get_profile(DoseStandard::NIOSH);
        const auto& prof_p = DoseCalculator::get_profile(DoseStandard::OSHA_PEL);
        const auto& prof_h = DoseCalculator::get_profile(DoseStandard::OSHA_HCA);
        const auto& prof_e = DoseCalculator::get_profile(DoseStandard::EU_ISO);

        m.dose_frac_niosh    = DoseCalculator::calculate_dose_increment(m.LAeq, duration_s, prof_n) / 100.0f;
        m.dose_frac_osha_pel = DoseCalculator::calculate_dose_increment(m.LAeq, duration_s, prof_p) / 100.0f;
        m.dose_frac_osha_hca = DoseCalculator::calculate_dose_increment(m.LAeq, duration_s, prof_h) / 100.0f;
        m.dose_frac_eu_iso   = DoseCalculator::calculate_dose_increment(m.LAeq, duration_s, prof_e) / 100.0f;
    }

    // QC flags (per IEC 61672-1 Class 1: OVERLOAD = LZPeak > 140 dB)
    m.overload_flag = (m.LZPeak > OVERLOAD_THRESHOLD);
    m.underrange_flag = (m.LAeq < UNDERRANGE_THRESHOLD);
    m.wearing_state = (m.LAeq > 40.0f);

    // ---------------------------------------------------------------
    // Phase 4: 1/3 octave band analysis — streaming (zero heap alloc)
    // Each band filter processes each sample and accumulates moments inline
    // ---------------------------------------------------------------
    FreqBandMoments band_moments[9] = {};

    for (int b = 0; b < 9; ++b) {
        // Reset only at a stream boundary via NoiseProcessor::reset().
        float sum_sq_band = 0.0f;
        band_moments[b].n = static_cast<int32_t>(n);

        for (size_t i = 0; i < n; ++i) {
            // Filter each sample in-place through the bandpass filter
            float x = band_filters_[b].process(buffer_start[i]);
            float x2 = x * x;
            sum_sq_band += x2;
            band_moments[b].s1 += x;
            band_moments[b].s2 += x2;
            band_moments[b].s3 += x2 * x;
            band_moments[b].s4 += x2 * x2;
        }

        float band_rms = std::sqrt(sum_sq_band / n);
        // Apply v3.2 Bug A peak-gain correction (multiply RMS by correction
        // factor before converting to dB; equivalent to adding 20·log10(corr) to SPL)
        float corrected_rms = band_rms * BANDPASS_COEFFS_48K[b].peak_gain_correction;
        float spl = (corrected_rms > 0) ? (20.0f * std::log10(corrected_rms / reference_pressure_)) : -INFINITY;

        switch (b) {
            case 0: m.freq_63hz_spl = spl; break;
            case 1: m.freq_125hz_spl = spl; break;
            case 2: m.freq_250hz_spl = spl; break;
            case 3: m.freq_500hz_spl = spl; break;
            case 4: m.freq_1khz_spl = spl; break;
            case 5: m.freq_2khz_spl = spl; break;
            case 6: m.freq_4khz_spl = spl; break;
            case 7: m.freq_8khz_spl = spl; break;
            case 8: m.freq_16khz_spl = spl; break;
        }
    }

    // Store band moments
    for (int i = 0; i < 9; ++i) {
        *band_moments_ptr(m, i) = band_moments[i];
    }

    return m;
}

MinuteMetrics NoiseProcessor::aggregate_metrics(const SecondMetrics* second_metrics,
                                                   int count,
                                                   float unit_duration_s) noexcept {
    MinuteMetrics result;
    if (count <= 0 || second_metrics == nullptr) return result;

    result.timestamp = second_metrics[0].timestamp;
    result.duration_s = 0.0f;
    // The historic field counts valid input blocks, including subsecond ones.
    result.valid_seconds = 0;
    (void)unit_duration_s;  // kept for source compatibility, use actual durations

    float sum_power_laeq = 0.0f, sum_power_lceq = 0.0f, sum_power_lzeq = 0.0f;
    result.LAFmax = -INFINITY;
    result.LASmax = -INFINITY;       // v3.3.2: +LASmax max aggregation
    result.LCSmax = -INFINITY;       // v3.3.3: +LCSmax max aggregation
    result.LZPeak = -INFINITY;
    result.LCPeak = -INFINITY;       // v3.3.0: +LCPeak max aggregation
    result.LAPeak = -INFINITY;       // v3.3.0: +LAPeak max aggregation

    int64_t total_n = 0;
    float total_s1 = 0.0f, total_s2 = 0.0f, total_s3 = 0.0f, total_s4 = 0.0f;

    FreqBandMoments agg_band_moments[9] = {};

    float band_power[9] = {0.0f};

    for (int i = 0; i < count; ++i) {
        const SecondMetrics& m = second_metrics[i];

        if (m.n_samples <= 0 || !(m.duration_s > 0) || !std::isfinite(m.duration_s))
            continue;
        if (!result.valid_seconds) result.timestamp = m.timestamp;
        ++result.valid_seconds;
        result.duration_s += m.duration_s;

        sum_power_laeq += m.duration_s * db_to_power(m.LAeq);
        sum_power_lceq += m.duration_s * db_to_power(m.LCeq);
        sum_power_lzeq += m.duration_s * db_to_power(m.LZeq);

        result.LAFmax = std::max(result.LAFmax, m.LAFmax);
        result.LASmax = std::max(result.LASmax, m.LASmax);   // v3.3.2
        result.LCSmax = std::max(result.LCSmax, m.LCSmax);   // v3.3.3
        result.LZPeak = std::max(result.LZPeak, m.LZPeak);
        result.LCPeak = std::max(result.LCPeak, m.LCPeak);   // v3.3.0
        result.LAPeak = std::max(result.LAPeak, m.LAPeak);   // v3.3.0

        result.dose_frac_niosh    += m.dose_frac_niosh;
        result.dose_frac_osha_pel += m.dose_frac_osha_pel;
        result.dose_frac_osha_hca += m.dose_frac_osha_hca;
        result.dose_frac_eu_iso   += m.dose_frac_eu_iso;

        if (m.overload_flag) result.overload_count++;
        if (m.underrange_flag) result.underrange_count++;

        // v3.3.3: 事件分级计数（由 EventDetector::check_metrics() 回写到 m.event_type）
        switch (m.event_type) {
            case 1: result.event_minor_count++;    break;  // EventType::MINOR
            case 2: result.event_moderate_count++; break;  // EventType::MODERATE
            case 3: result.event_severe_count++;   break;  // EventType::SEVERE
            default: break;                                  // NONE
        }

        if (m.n_samples > 0) {
            total_s1 += m.sum_x;
            total_s2 += m.sum_x2;
            total_s3 += m.sum_x3;
            total_s4 += m.sum_x4;
            total_n += m.n_samples;
        }

        for (int b = 0; b < 9; ++b) {
            const FreqBandMoments* mp = band_moments_ptr(m, b);
            if (mp && mp->n > 0) {
                agg_band_moments[b].n += mp->n;
                agg_band_moments[b].s1 += mp->s1;
                agg_band_moments[b].s2 += mp->s2;
                agg_band_moments[b].s3 += mp->s3;
                agg_band_moments[b].s4 += mp->s4;
            }
        }

        band_power[0] += m.duration_s * db_to_power(m.freq_63hz_spl);
        band_power[1] += m.duration_s * db_to_power(m.freq_125hz_spl);
        band_power[2] += m.duration_s * db_to_power(m.freq_250hz_spl);
        band_power[3] += m.duration_s * db_to_power(m.freq_500hz_spl);
        band_power[4] += m.duration_s * db_to_power(m.freq_1khz_spl);
        band_power[5] += m.duration_s * db_to_power(m.freq_2khz_spl);
        band_power[6] += m.duration_s * db_to_power(m.freq_4khz_spl);
        band_power[7] += m.duration_s * db_to_power(m.freq_8khz_spl);
        band_power[8] += m.duration_s * db_to_power(m.freq_16khz_spl);
    }

    if (!result.valid_seconds) return result;
    result.LAeq = power_to_db(sum_power_laeq / result.duration_s);
    result.LCeq = power_to_db(sum_power_lceq / result.duration_s);
    result.LZeq = power_to_db(sum_power_lzeq / result.duration_s);

    result.freq_63hz_spl  = power_to_db(band_power[0] / result.duration_s);
    result.freq_125hz_spl = power_to_db(band_power[1] / result.duration_s);
    result.freq_250hz_spl = power_to_db(band_power[2] / result.duration_s);
    result.freq_500hz_spl = power_to_db(band_power[3] / result.duration_s);
    result.freq_1khz_spl  = power_to_db(band_power[4] / result.duration_s);
    result.freq_2khz_spl  = power_to_db(band_power[5] / result.duration_s);
    result.freq_4khz_spl  = power_to_db(band_power[6] / result.duration_s);
    result.freq_8khz_spl  = power_to_db(band_power[7] / result.duration_s);
    result.freq_16khz_spl = power_to_db(band_power[8] / result.duration_s);

    result.n_samples = static_cast<int32_t>(total_n);
    result.sum_x = total_s1;
    result.sum_x2 = total_s2;
    result.sum_x3 = total_s3;
    result.sum_x4 = total_s4;

    if (total_n > 0) {
        result.kurtosis_total = calculate_kurtosis_from_moments(
            result.n_samples, total_s1, total_s2, total_s3, total_s4);
    }

    *band_moments_ptr(result, 0) = agg_band_moments[0];
    *band_moments_ptr(result, 1) = agg_band_moments[1];
    *band_moments_ptr(result, 2) = agg_band_moments[2];
    *band_moments_ptr(result, 3) = agg_band_moments[3];
    *band_moments_ptr(result, 4) = agg_band_moments[4];
    *band_moments_ptr(result, 5) = agg_band_moments[5];
    *band_moments_ptr(result, 6) = agg_band_moments[6];
    *band_moments_ptr(result, 7) = agg_band_moments[7];
    *band_moments_ptr(result, 8) = agg_band_moments[8];

    return result;
}

} // namespace noise_toolkit
