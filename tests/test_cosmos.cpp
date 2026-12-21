#include <cassert>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <vector>
#include <algorithm>
#include <string>

#include "cosmos/cosmos_core.h"

using namespace spotykach;

static constexpr size_t kSR = 48000;
static constexpr float kTwoPi = 6.283185307179586f;

static void write_wav_16bit_stereo(const std::string& path,
                                   const std::vector<float>& left,
                                   const std::vector<float>& right)
{
    FILE* f = std::fopen(path.c_str(), "wb");
    if (!f) return;

    const uint32_t num_frames = static_cast<uint32_t>(left.size());
    const uint16_t channels = 2;
    const uint16_t bits = 16;
    const uint32_t byte_rate = static_cast<uint32_t>(kSR) * channels * (bits / 8);
    const uint16_t block_align = channels * (bits / 8);
    const uint32_t data_size = num_frames * block_align;
    const uint32_t riff_size = 36 + data_size;
    const uint32_t fmt_size = 16;
    const uint16_t audio_fmt = 1;
    const uint32_t sr = static_cast<uint32_t>(kSR);

    std::fwrite("RIFF", 1, 4, f);
    std::fwrite(&riff_size, 4, 1, f);
    std::fwrite("WAVE", 1, 4, f);
    std::fwrite("fmt ", 1, 4, f);
    std::fwrite(&fmt_size, 4, 1, f);
    std::fwrite(&audio_fmt, 2, 1, f);
    std::fwrite(&channels, 2, 1, f);
    std::fwrite(&sr, 4, 1, f);
    std::fwrite(&byte_rate, 4, 1, f);
    std::fwrite(&block_align, 2, 1, f);
    std::fwrite(&bits, 2, 1, f);
    std::fwrite("data", 1, 4, f);
    std::fwrite(&data_size, 4, 1, f);

    std::vector<int16_t> pcm(num_frames * 2);
    for (size_t i = 0; i < num_frames; ++i) {
        auto to_i16 = [](float x) -> int16_t {
            x = std::clamp(x, -1.0f, 1.0f);
            return static_cast<int16_t>(std::lrintf(x * 32767.0f));
        };
        pcm[i * 2]     = to_i16(left[i]);
        pcm[i * 2 + 1] = to_i16(right[i]);
    }
    std::fwrite(pcm.data(), sizeof(int16_t), pcm.size(), f);
    std::fclose(f);
}

static float compute_rms_buf(const StereoFrame* buf, size_t len)
{
    double s = 0.0;
    for (size_t i = 0; i < len; ++i) {
        s += 0.5 * (double(buf[i].l) * double(buf[i].l) + double(buf[i].r) * double(buf[i].r));
    }
    return static_cast<float>(std::sqrt(s / double(len)));
}

static float freq_mag(const float* sig, size_t n, float hz)
{
    double re = 0.0, im = 0.0;
    const double w = kTwoPi * double(hz) / double(kSR);
    for (size_t i = 0; i < n; ++i) {
        re += double(sig[i]) * std::cos(w * double(i));
        im -= double(sig[i]) * std::sin(w * double(i));
    }
    return static_cast<float>(std::sqrt(re * re + im * im) / double(n));
}

static void fill_chord(StereoFrame* buf, size_t len, const float* freqs, size_t nfreq, float amp = 0.35f)
{
    for (size_t i = 0; i < len; ++i) {
        const float t = float(i) / float(kSR);
        float s = 0.0f;
        for (size_t k = 0; k < nfreq; ++k) {
            s += std::sin(kTwoPi * freqs[k] * t);
        }
        s = (s / float(nfreq)) * amp;
        // Subtle stereo warmth
        buf[i].l = s * (0.92f + 0.08f * std::sin(kTwoPi * 0.5f * t));
        buf[i].r = s * (0.92f - 0.08f * std::sin(kTwoPi * 0.5f * t));
    }
}

int main()
{
    std::setvbuf(stdout, nullptr, _IONBF, 0);

    // 1. Verify strictly unitary energy preservation of BlurMatrix (2x2 & 4x4)
    {
        const StereoFrame a0{ 0.7f, -0.3f }, a1{ -0.4f, 0.5f };
        const StereoFrame b0{ 0.2f,  0.8f }, b1{ -0.6f, -0.1f };
        const float e2_in = a0.l*a0.l + a0.r*a0.r + a1.l*a1.l + a1.r*a1.r;
        const float e4_in = e2_in + b0.l*b0.l + b0.r*b0.r + b1.l*b1.l + b1.r*b1.r;

        for (float b = 0.0f; b <= 1.001f; b += 0.1f) {
            StereoFrame o0, o1;
            BlurMatrix::mix2(b, a0, a1, o0, o1);
            const float e2_out = o0.l*o0.l + o0.r*o0.r + o1.l*o1.l + o1.r*o1.r;
            assert(std::fabs(e2_out - e2_in) < 1e-5f);

            StereoFrame oa0, oa1, ob0, ob1;
            BlurMatrix::mix4(b, 1.0f - b, 0.5f * b, a0, a1, b0, b1, oa0, oa1, ob0, ob1);
            const float e4_out = oa0.l*oa0.l + oa0.r*oa0.r + oa1.l*oa1.l + oa1.r*oa1.r
                               + ob0.l*ob0.l + ob0.r*ob0.r + ob1.l*ob1.l + ob1.r*ob1.r;
            assert(std::fabs(e4_out - e4_in) < 1e-5f);
        }
        std::printf("[PASS] BlurMatrix 2x2 Givens & 4x4 Givens-Hadamard strictly unitary (<1e-5).\n");
    }

    // Allocate backing buffers (8 seconds per line for fast native test execution)
    static constexpr size_t kLineCap = kSR * 8;
    std::vector<StereoFrame> line_bufs[kTotalLines];
    for (auto& v : line_bufs) v.resize(kLineCap);
    std::vector<float> hall_bufs[kDecksCount];
    for (auto& v : hall_bufs) v.resize(GiantHall::kRequiredFloats);
    std::vector<StereoFrame> smear_bufs[kDecksCount];
    for (auto& v : smear_bufs) v.resize(SmearEngine::kRequiredFrames);

    CosmosCore core;
    CosmosCore::Params p{};
    p.sample_rate = float(kSR);
    for (size_t i = 0; i < kTotalLines; ++i) p.line_bufs[i] = line_bufs[i].data();
    p.line_capacity = kLineCap;
    for (size_t i = 0; i < kDecksCount; ++i) p.hall_bufs[i] = hall_bufs[i].data();
    for (size_t i = 0; i < kDecksCount; ++i) p.smear_bufs[i] = smear_bufs[i].data();
    core.init(p);

    const size_t blk = 96;
    std::vector<float> zero_l(blk, 0.0f), zero_r(blk, 0.0f);
    std::vector<float> out_l(blk, 0.0f), out_r(blk, 0.0f);
    const float* in_ptrs[2] = { zero_l.data(), zero_r.data() };
    float* out_ptrs[2] = { out_l.data(), out_r.data() };

    // 2. Test Strata Mode: shorter coprime Line 1 ages faster than longer Line 2
    {
        auto& da = core.deck(DeckRef::A);
        da.clear();
        core.set_coupling(CosmosCore::CouplingMode::Independent);
        core.set_crossfade(0.0f); // Solo Deck A

        // Seed Line 1 (1.5s) and Line 2 (4.5s — 3x longer) with identical 2-tone chord
        const float chord[3] = { 220.0f, 330.0f, 440.0f };
        fill_chord(da.line(0).raw(), kSR * 3 / 2, chord, 3, 0.55f);
        da.line(0).finalize_loaded_wav(kSR * 3 / 2);
        fill_chord(da.line(1).raw(), kSR * 9 / 2, chord, 3, 0.55f);
        da.line(1).finalize_loaded_wav(kSR * 9 / 2);

        da.set_feedback_norm(1.0f);
        da.set_blur_norm(0.0f); // Isolate lines to measure pure differential pass aging
        da.set_dry_wet_norm(1.0f);
        da.set_grit_mode(CosmosDeck::GritMode::Strata);
        da.set_grit_rate(0.60f);
        da.set_grit_patch(0.45f);
        da.set_grit_wear(0.50f);
        da.set_grit_on(true);

        const float init0 = compute_rms_buf(da.line(0).raw(), da.line(0).length());
        const float init1 = compute_rms_buf(da.line(1).raw(), da.line(1).length());

        // Run 12 seconds (8 passes on Line 1, 2.67 passes on Line 2)
        std::vector<float> rec_l, rec_r;
        rec_l.reserve(kSR * 12);
        rec_r.reserve(kSR * 12);
        for (size_t s = 0; s < kSR * 12; s += blk) {
            core.process(in_ptrs, out_ptrs, blk);
            rec_l.insert(rec_l.end(), out_l.begin(), out_l.end());
            rec_r.insert(rec_r.end(), out_r.begin(), out_r.end());
        }

        const float end0 = compute_rms_buf(da.line(0).raw(), da.line(0).length());
        const float end1 = compute_rms_buf(da.line(1).raw(), da.line(1).length());
        const float loss0 = init0 - end0;
        const float loss1 = init1 - end1;
        std::printf("Strata 12s: Line1(1.5s) RMS %.3f->%.3f (loss %.3f), Line2(4.5s) RMS %.3f->%.3f (loss %.3f)\n",
                    init0, end0, loss0, init1, end1, loss1);
        assert(end0 < end1 * 0.85f && loss0 > loss1 * 1.8f);
        write_wav_16bit_stereo("build/demo_strata.wav", rec_l, rec_r);
        std::printf("[PASS] Strata differential aging verified & saved build/demo_strata.wav.\n");
    }

    // 3. Test Phantom Bleed Mode: Line 2 is silent at Blur=0, surfaces into Line 1 at Blur>0
    {
        auto& da = core.deck(DeckRef::A);
        da.clear();
        core.set_coupling(CosmosCore::CouplingMode::Independent);
        core.set_crossfade(0.0f);

        // Line 1 = silent, Line 2 = 660 Hz tone
        const float f660[1] = { 660.0f };
        da.line(0).set_length(kSR * 2, true);
        fill_chord(da.line(1).raw(), kSR * 3, f660, 1, 0.50f);
        da.line(1).finalize_loaded_wav(kSR * 3);

        da.set_feedback_norm(1.0f);
        da.set_dry_wet_norm(1.0f);
        da.set_grit_mode(CosmosDeck::GritMode::PhantomBleed);
        da.set_grit_on(false); // Test pure clean Phantom Bleed first
        da.set_drift_rate_norm(0.65f);
        da.set_drift_depth_norm(0.80f);
        da.set_blur_norm(0.0f);

        // Let phantom mute smoother settle (~150 ms)
        for (size_t s = 0; s < kSR / 4; s += blk) core.process(in_ptrs, out_ptrs, blk);

        // Measure output with Blur=0 -> Line 2 must be completely silent in output!
        float max_silent = 0.0f;
        for (size_t s = 0; s < kSR / 2; s += blk) {
            core.process(in_ptrs, out_ptrs, blk);
            for (float x : out_l) max_silent = std::max(max_silent, std::fabs(x));
        }
        std::printf("Phantom Bleed (Blur=0): max output = %.6f\n", max_silent);
        assert(max_silent < 0.002f);

        // Now raise Blur=0.75 + engage Disintegration on Line 1 -> Line 2 ghosts must surface in Line 1!
        da.set_blur_norm(0.75f);
        da.set_grit_rate(0.35f);
        da.set_grit_on(true);

        std::vector<float> rec_l, rec_r;
        rec_l.reserve(kSR * 6);
        rec_r.reserve(kSR * 6);
        float max_ghost = 0.0f;
        for (size_t s = 0; s < kSR * 6; s += blk) {
            core.process(in_ptrs, out_ptrs, blk);
            for (float x : out_l) max_ghost = std::max(max_ghost, std::fabs(x));
            rec_l.insert(rec_l.end(), out_l.begin(), out_l.end());
            rec_r.insert(rec_r.end(), out_r.begin(), out_r.end());
        }
        std::printf("Phantom Bleed (Blur=0.75): max emerged ghost output = %.4f\n", max_ghost);
        assert(max_ghost > 0.05f);
        write_wav_16bit_stereo("build/demo_phantom_bleed.wav", rec_l, rec_r);
        std::printf("[PASS] Phantom Line subsurface bleed verified & saved build/demo_phantom_bleed.wav.\n");
    }

    // 4. Test Palimpsest (Oxide-Gate Cross-Deck VCA): Deck A decay reveals Deck B underneath!
    {
        auto& da = core.deck(DeckRef::A);
        auto& db = core.deck(DeckRef::B);
        da.clear();
        db.clear();

        // Deck A = warm low chord (220 + 330 Hz), Deck B = bright distinct 880 Hz shimmer
        const float sound_a[2] = { 220.0f, 330.0f };
        const float sound_b[1] = { 880.0f };
        fill_chord(da.line(0).raw(), kSR * 2, sound_a, 2, 0.55f);
        da.finalize_loaded_wav(kSR * 2, false);
        fill_chord(db.line(0).raw(), kSR * 3, sound_b, 1, 0.55f);
        db.finalize_loaded_wav(kSR * 3, false);

        da.set_feedback_norm(1.0f);
        db.set_feedback_norm(1.0f);
        da.set_blur_norm(0.15f);
        db.set_blur_norm(0.25f);
        da.set_dry_wet_norm(1.0f);
        db.set_dry_wet_norm(1.0f);
        da.set_grit_mode(CosmosDeck::GritMode::Strata);
        da.set_grit_rate(0.65f);
        da.set_grit_patch(0.50f);
        da.set_grit_wear(0.55f);
        da.set_grit_on(false);
        db.set_grit_on(false);

        core.set_coupling(CosmosCore::CouplingMode::Palimpsest);
        core.set_crossfade(1.0f); // Pure Cumulative Crater-Reveal

        // Before disintegration: Deck B (880 Hz) must stay completely hidden!
        std::vector<float> early_l;
        for (size_t s = 0; s < kSR / 2; s += blk) {
            core.process(in_ptrs, out_ptrs, blk);
            early_l.insert(early_l.end(), out_l.begin(), out_l.end());
        }
        const float early_880 = freq_mag(early_l.data(), early_l.size(), 880.0f);
        const float early_220 = freq_mag(early_l.data(), early_l.size(), 220.0f);
        std::printf("Palimpsest before decay: 220Hz(A)=%.4f, 880Hz(B)=%.6f, VCA=%.4f\n",
                    early_220, early_880, core.palimpsest_vca());
        assert(early_220 > 0.035f);
        assert(early_880 < 0.002f);

        // Engage disintegration on Deck A -> craters open VCA windows uncovering Deck B!
        da.set_grit_on(true);
        std::vector<float> rec_l, rec_r;
        rec_l.reserve(kSR * 10);
        rec_r.reserve(kSR * 10);
        float sum_late_vca = 0.0f;
        size_t cnt_late_vca = 0;
        for (size_t s = 0; s < kSR * 10; s += blk) {
            core.process(in_ptrs, out_ptrs, blk);
            rec_l.insert(rec_l.end(), out_l.begin(), out_l.end());
            rec_r.insert(rec_r.end(), out_r.begin(), out_r.end());
            if (s >= kSR * 8) {
                sum_late_vca += core.palimpsest_vca();
                ++cnt_late_vca;
            }
        }

        const float mean_late_vca = (cnt_late_vca > 0) ? (sum_late_vca / float(cnt_late_vca)) : 0.0f;
        const float late_220 = freq_mag(rec_l.data() + kSR * 8, kSR * 2, 220.0f);
        const float late_880 = freq_mag(rec_l.data() + kSR * 8, kSR * 2, 880.0f);
        std::printf("Palimpsest after 10s decay: 220Hz(A)=%.4f, 880Hz(B)=%.4f, meanVCA=%.4f (end=%.4f)\n",
                    late_220, late_880, mean_late_vca, core.palimpsest_vca());
        assert(late_220 < early_220 * 0.75f);
        assert(late_880 > 0.04f);
        assert(mean_late_vca > 0.25f);

        // Also verify Active Flake-Gate (crossfade = 0.0) responds to active shedding
        core.set_crossfade(0.0f);
        float max_flake_vca = 0.0f;
        for (size_t s = 0; s < kSR * 2; s += blk) {
            core.process(in_ptrs, out_ptrs, blk);
            max_flake_vca = std::max(max_flake_vca, core.palimpsest_vca());
        }
        std::printf("Palimpsest Flake-Gate (xf=0.0): peak active VCA=%.4f\n", max_flake_vca);
        assert(max_flake_vca > 0.15f);

        write_wav_16bit_stereo("build/demo_palimpsest_reveal.wav", rec_l, rec_r);
        std::printf("[PASS] Palimpsest Oxide-Gate (Crater-Reveal + Flake-Gate) verified & saved build/demo_palimpsest_reveal.wav.\n");
    }

    // 5. Stress test: Coupled 4-Line + 100% Feedback + 100% Blur + GiantHall + Max Disintegration
    {
        auto& da = core.deck(DeckRef::A);
        auto& db = core.deck(DeckRef::B);
        core.set_coupling(CosmosCore::CouplingMode::Coupled4Line);
        core.set_crossfade(0.5f);
        da.set_feedback_norm(1.0f);
        db.set_feedback_norm(1.0f);
        da.set_blur_norm(1.0f);
        db.set_blur_norm(1.0f);
        da.set_flux_mode(CosmosDeck::FluxMode::GiantHall);
        db.set_flux_mode(CosmosDeck::FluxMode::GiantHall);
        da.set_flux_param1(0.95f);
        db.set_flux_param1(0.95f);
        da.set_flux_on(true);
        db.set_flux_on(true);
        da.set_supcom_norm(0.85f); // Upward compressor active
        db.set_supcom_norm(0.15f); // Suppressor active
        da.set_grit_on(true);
        db.set_grit_on(true);
        da.set_reverse(true);
        db.set_pitch_norm(0.25f); // Half-speed varispeed!

        // Inject short impulse + run 2000 blocks (~4 seconds) checking finite & bounded [-1, 1]
        for (size_t b = 0; b < 2000; ++b) {
            for (size_t i = 0; i < blk; ++i) {
                zero_l[i] = (b < 10) ? 0.5f * std::sin(0.05f * float(b * blk + i)) : 0.0f;
                zero_r[i] = zero_l[i];
            }
            da.set_record(b < 10);
            core.process(in_ptrs, out_ptrs, blk);
            for (size_t i = 0; i < blk; ++i) {
                assert(std::isfinite(out_l[i]) && std::isfinite(out_r[i]));
                assert(std::fabs(out_l[i]) <= 1.001f && std::fabs(out_r[i]) <= 1.001f);
            }
        }
        std::printf("[PASS] Coupled 4-line + GiantHall + Reverse + Varispeed stress test finite & bounded.\n");
    }

    // 6. Test Micro-Tap Shimmer (Glow > 75%): loop energy stays intact & output stays click-free (Fwd & Rev)
    {
        auto& da = core.deck(DeckRef::A);
        da.clear();
        core.deck(DeckRef::B).clear();
        core.set_coupling(CosmosCore::CouplingMode::Independent);
        core.set_crossfade(0.0f);
        da.set_feedback_norm(1.0f);
        da.set_blur_norm(0.0f);
        da.set_dry_wet_norm(1.0f);
        da.set_grit_on(false);
        da.set_flux_on(false);
        da.set_supcom_norm(0.5f);
        da.set_pitch_norm(0.5f);
        da.set_drift_rate_norm(0.95f); // Fast shimmer modulation
        da.set_record(false);

        const float tone[1] = { 220.0f };
        fill_chord(da.line(0).raw(), kSR * 2, tone, 1, 0.45f);
        da.line(0).finalize_loaded_wav(kSR * 2);
        fill_chord(da.line(1).raw(), kSR * 3, tone, 1, 0.45f);
        da.line(1).finalize_loaded_wav(kSR * 3);

        std::fill(zero_l.begin(), zero_l.end(), 0.0f);
        std::fill(zero_r.begin(), zero_r.end(), 0.0f);

        const float init_rms = compute_rms_buf(da.line(0).raw(), da.line(0).length());
        float prev_l = 0.0f;
        float max_step = 0.0f;
        bool first = true;

        for (int rev = 0; rev < 2; ++rev) {
            da.set_reverse(rev == 1);
            // Let reverse crossfade finish before measuring step smoothness
            for (size_t s = 0; s < kSR / 8; s += blk) core.process(in_ptrs, out_ptrs, blk);
            first = true;

            // Sweep Glow across the 75% shimmer threshold: 0.5 -> 1.0 -> 0.5 over 3 seconds
            const size_t total_blks = (kSR * 3) / blk;
            for (size_t b = 0; b < total_blks; ++b) {
                const float frac = float(b) / float(total_blks);
                const float glow = (frac < 0.5f) ? (0.5f + frac) : (1.5f - frac);
                da.set_drift_depth_norm(glow);
                core.process(in_ptrs, out_ptrs, blk);
                for (size_t i = 0; i < blk; ++i) {
                    if (!first) max_step = std::max(max_step, std::fabs(out_l[i] - prev_l));
                    prev_l = out_l[i];
                    first = false;
                }
            }
        }

        const float end_rms = compute_rms_buf(da.line(0).raw(), da.line(0).length());
        std::printf("Shimmer sweep (Glow 0.5->1.0->0.5, Fwd+Rev): Line1 RMS %.3f->%.3f, max sample step=%.4f\n",
                    init_rms, end_rms, max_step);
        assert(end_rms > init_rms * 0.70f);
        assert(max_step < 0.08f);
        std::printf("[PASS] Micro-tap shimmer preserves loop audio without dropouts or clicks.\n");
    }

    // 7. Test Oxide Map Reset on Re-Record after eroding to silence + soft-signal overdub heal
    {
        auto& da = core.deck(DeckRef::A);
        da.clear();
        core.set_coupling(CosmosCore::CouplingMode::Independent);
        core.set_crossfade(0.0f);
        da.set_feedback_norm(0.85f);
        da.set_blur_norm(0.0f);
        da.set_dry_wet_norm(1.0f);
        da.set_grit_mode(CosmosDeck::GritMode::Strata);
        da.set_grit_rate(1.0f);
        da.set_grit_patch(0.5f);
        da.set_grit_wear(0.8f);
        da.set_grit_on(true);
        da.set_record(false);
        da.set_reverse(false);
        da.set_pitch_norm(0.5f);
        da.line(0).set_length(kSR / 2, true);
        da.line(1).set_length(kSR / 2, true);

        // Seed short audio and erode it all the way down to near-silence
        const float f220[1] = { 220.0f };
        fill_chord(da.line(0).raw(), kSR / 2, f220, 1, 0.30f);
        da.line(0).finalize_loaded_wav(kSR / 2);
        std::fill(zero_l.begin(), zero_l.end(), 0.0f);
        std::fill(zero_r.begin(), zero_r.end(), 0.0f);
        da.set_feedback_norm(0.60f);
        for (size_t s = 0; s < kSR * 16; s += blk) core.process(in_ptrs, out_ptrs, blk);

        const float eroded_h = da.line(0).disintegrator().mean_health();
        const float eroded_r = da.line(0).mean_rms();
        assert(eroded_h < 0.35f && eroded_r < 0.015f);

        // Arming Play on an eroded-to-silence deck must immediately reset tape health back to 1.0
        da.set_grit_on(false);
        da.set_record(true);
        core.process(in_ptrs, out_ptrs, blk);
        const float reset_h = da.line(0).disintegrator().mean_health();
        assert(reset_h > 0.99f);

        // Also verify soft-signal overdub heals partially worn tape even when audio is still present
        da.set_feedback_norm(0.95f);
        da.set_record(false);
        fill_chord(da.line(0).raw(), kSR / 2, f220, 1, 0.30f);
        da.line(0).finalize_loaded_wav(kSR / 2);
        da.set_grit_on(true);
        for (size_t s = 0; s < kSR * 5; s += blk) core.process(in_ptrs, out_ptrs, blk);
        const float mid_h = da.line(0).disintegrator().mean_health();
        assert(mid_h < 0.75f);

        da.set_grit_on(false);
        da.set_record(true);
        for (size_t i = 0; i < blk; ++i) { zero_l[i] = 0.005f; zero_r[i] = 0.005f; }
        for (size_t s = 0; s < kSR; s += blk) core.process(in_ptrs, out_ptrs, blk);
        const float healed_h = da.line(0).disintegrator().mean_health();
        std::printf("Oxide map restore: eroded=%.3f (rms=%.4f) -> re-record reset=%.3f, mid=%.3f -> soft overdub=%.3f\n",
                    eroded_h, eroded_r, reset_h, mid_h, healed_h);
        assert(healed_h > 0.95f);
        std::printf("[PASS] Oxide health map resets on re-record after silence and heals on soft overdubs.\n");
    }

    // 8. Test GiantHall Flux click-free wake-up & release (no 1-sample dry_amt step glitch)
    {
        auto& da = core.deck(DeckRef::A);
        da.clear();
        core.set_coupling(CosmosCore::CouplingMode::Independent);
        core.set_crossfade(0.0f);
        da.set_feedback_norm(1.0f);
        da.set_blur_norm(0.0f);
        da.set_dry_wet_norm(1.0f);
        da.set_grit_on(false);
        da.set_flux_mode(CosmosDeck::FluxMode::GiantHall);
        da.set_flux_param1(0.75f);
        da.set_flux_param2(0.45f);
        da.set_flux_mix(0.85f);
        da.set_flux_on(false);
        da.set_record(false);
        da.set_reverse(false);
        da.set_pitch_norm(0.5f);

        const float f220[1] = { 220.0f };
        fill_chord(da.line(0).raw(), kSR * 2, f220, 1, 0.50f);
        da.line(0).finalize_loaded_wav(kSR * 2);
        std::fill(zero_l.begin(), zero_l.end(), 0.0f);
        std::fill(zero_r.begin(), zero_r.end(), 0.0f);

        // Run 20 blocks asleep, then engage Flux mid-waveform and measure worst sample-to-sample jump
        float prev_l = 0.0f;
        float max_step_on = 0.0f;
        bool first = true;
        for (size_t b = 0; b < 120; ++b) {
            if (b == 20) da.set_flux_on(true);
            if (b == 70) da.set_flux_on(false);
            core.process(in_ptrs, out_ptrs, blk);
            for (size_t i = 0; i < blk; ++i) {
                if (!first) {
                    max_step_on = std::max(max_step_on, std::fabs(out_l[i] - prev_l));
                }
                prev_l = out_l[i];
                first = false;
            }
        }
        std::printf("GiantHall Flux toggle (mix=0.85): max sample step=%.4f\n", max_step_on);
        assert(max_step_on < 0.05f);
        std::printf("[PASS] GiantHall Flux wake-up and release are click-free.\n");
    }

    // 9. Test full-stereo Reel Mode: stereo preservation, Pos/Size windowing, 2x varispeed, reverse, retrigger
    {
        auto& da = core.deck(DeckRef::A);
        da.clear();
        core.set_coupling(CosmosCore::CouplingMode::Independent);
        core.set_crossfade(0.0f);
        da.set_engine_mode(CosmosDeck::EngineMode::Reel, true);
        da.set_feedback_norm(1.0f);
        da.set_dry_wet_norm(1.0f);
        da.set_drift_depth_norm(0.0f); // Pure stereo separation (zero drift pan)
        da.set_grit_on(false);
        da.set_flux_on(false);
        da.set_reverse(false);
        da.set_pitch_norm(0.5f);       // 1.0x speed
        da.set_reel_pos_norm(0.0f);
        da.set_reel_size_norm(1.0f);
        da.set_reel_env_norm(0.0f);
        da.set_reel_playing(true, true);
        da.set_reel_recording(true, true);

        // Record 2 seconds of distinct stereo tones: 220 Hz on L, 330 Hz on R
        std::vector<float> rec_l(blk), rec_r(blk);
        const float* rec_ptrs[2] = { rec_l.data(), rec_r.data() };
        size_t sample_idx = 0;
        for (size_t s = 0; s < kSR * 2; s += blk) {
            for (size_t i = 0; i < blk; ++i, ++sample_idx) {
                const float t = float(sample_idx) / float(kSR);
                rec_l[i] = 0.45f * std::sin(kTwoPi * 220.0f * t);
                rec_r[i] = 0.45f * std::sin(kTwoPi * 330.0f * t);
            }
            core.process(rec_ptrs, out_ptrs, blk);
        }

        // Stop recording and loop a 0.5-second window starting at pos=0.05
        da.set_reel_recording(false);
        da.set_reel_pos_norm(0.05f);
        da.set_reel_size_norm(0.45f);
        da.retrigger_reel();

        std::fill(zero_l.begin(), zero_l.end(), 0.0f);
        std::fill(zero_r.begin(), zero_r.end(), 0.0f);
        // Settle retrigger crossfade (100 ms)
        for (size_t s = 0; s < kSR / 10; s += blk) core.process(in_ptrs, out_ptrs, blk);

        // Capture 0.25s of playback and verify L=220 Hz, R=330 Hz with clean stereo isolation
        const size_t cap_n = kSR / 4;
        std::vector<float> cap_l(cap_n), cap_r(cap_n);
        for (size_t s = 0; s < cap_n; s += blk) {
            core.process(in_ptrs, out_ptrs, blk);
            for (size_t i = 0; i < blk && (s + i) < cap_n; ++i) {
                cap_l[s + i] = out_l[i];
                cap_r[s + i] = out_r[i];
            }
        }
        const float l_220 = freq_mag(cap_l.data(), cap_n, 220.0f);
        const float l_330 = freq_mag(cap_l.data(), cap_n, 330.0f);
        const float r_330 = freq_mag(cap_r.data(), cap_n, 330.0f);
        const float r_220 = freq_mag(cap_r.data(), cap_n, 220.0f);
        assert(l_220 > 0.12f && l_330 < 0.02f);
        assert(r_330 > 0.12f && r_220 < 0.02f);

        // Double tape speed (+1 oct: pitch_norm=1.0 -> 2.0x) and verify L shifts to 440 Hz, R to 660 Hz
        da.set_pitch_norm(1.0f);
        da.set_reel_size_norm(0.65f);
        for (size_t s = 0; s < kSR / 10; s += blk) core.process(in_ptrs, out_ptrs, blk);
        for (size_t s = 0; s < cap_n; s += blk) {
            core.process(in_ptrs, out_ptrs, blk);
            for (size_t i = 0; i < blk && (s + i) < cap_n; ++i) {
                cap_l[s + i] = out_l[i];
                cap_r[s + i] = out_r[i];
            }
        }
        const float l_440 = freq_mag(cap_l.data(), cap_n, 440.0f);
        const float r_660 = freq_mag(cap_r.data(), cap_n, 660.0f);
        assert(l_440 > 0.10f && r_660 > 0.10f);

        // Reverse and retrigger click-free check
        da.set_pitch_norm(0.5f);
        float prev_l = 0.0f, max_step = 0.0f;
        bool first = true;
        for (size_t b = 0; b < 80; ++b) {
            if (b == 15) da.set_reverse(true);
            if (b == 45) da.retrigger_reel();
            core.process(in_ptrs, out_ptrs, blk);
            for (size_t i = 0; i < blk; ++i) {
                if (!first) max_step = std::max(max_step, std::fabs(out_l[i] - prev_l));
                prev_l = out_l[i];
                first = false;
            }
        }
        std::printf("Stereo Reel Mode: L(220)=%.3f R(330)=%.3f | 2x L(440)=%.3f R(660)=%.3f | rev/retrig max_step=%.4f\n",
                    l_220, r_330, l_440, r_660, max_step);
        assert(max_step < 0.08f);
        std::printf("[PASS] Full-stereo Reel Mode preserves L/R, windowing, varispeed, reverse, and retrigger.\n");
    }

    // 10. Test click-free live switching Cosmos -> Reel -> Cosmos sharing Line 1 buffer
    {
        auto& da = core.deck(DeckRef::A);
        da.clear();
        core.set_coupling(CosmosCore::CouplingMode::Independent);
        core.set_crossfade(0.0f);
        da.set_engine_mode(CosmosDeck::EngineMode::Cosmos, true);
        da.set_feedback_norm(1.0f);
        da.set_blur_norm(0.0f);
        da.set_dry_wet_norm(1.0f);
        da.set_drift_depth_norm(0.0f);
        da.set_grit_on(false);
        da.set_flux_on(false);
        da.set_reverse(false);
        da.set_pitch_norm(0.5f);
        da.set_reel_pos_norm(0.0f);
        da.set_reel_size_norm(1.0f);
        da.set_reel_env_norm(0.0f);

        const float f220[1] = { 220.0f };
        const float f330[1] = { 330.0f };
        fill_chord(da.line(0).raw(), kSR * 2, f220, 1, 0.40f);
        da.finalize_loaded_wav(kSR * 2, false);
        fill_chord(da.line(1).raw(), kSR * 2, f330, 1, 0.40f);
        da.finalize_loaded_wav(kSR * 2, true);
        std::fill(zero_l.begin(), zero_l.end(), 0.0f);
        std::fill(zero_r.begin(), zero_r.end(), 0.0f);

        float prev_l = 0.0f, max_step = 0.0f;
        double e_reel = 0.0, e_back = 0.0;
        size_t n_reel = 0, n_back = 0;
        bool first = true;
        for (size_t b = 0; b < 180; ++b) {
            if (b == 30)  da.set_engine_mode(CosmosDeck::EngineMode::Reel);
            if (b == 110) da.set_engine_mode(CosmosDeck::EngineMode::Cosmos);
            core.process(in_ptrs, out_ptrs, blk);
            for (size_t i = 0; i < blk; ++i) {
                if (!first) max_step = std::max(max_step, std::fabs(out_l[i] - prev_l));
                prev_l = out_l[i];
                first = false;
                if (b >= 70 && b < 105) { e_reel += double(out_l[i]) * double(out_l[i]); ++n_reel; }
                if (b >= 150)           { e_back += double(out_l[i]) * double(out_l[i]); ++n_back; }
            }
        }
        const float rms_reel = std::sqrt(float(e_reel / double(n_reel)));
        const float rms_back = std::sqrt(float(e_back / double(n_back)));
        const float buf_rms  = compute_rms_buf(da.line(0).raw(), da.line(0).length());
        std::printf("Cosmos <-> Reel live switch: max_step=%.4f, rms_reel=%.3f, rms_back=%.3f, buf_rms=%.3f\n",
                    max_step, rms_reel, rms_back, buf_rms);
        assert(max_step < 0.05f);
        assert(rms_reel > 0.15f && rms_back > 0.15f && buf_rms > 0.20f);
        std::printf("[PASS] Cosmos <-> Reel live switching is click-free and preserves shared stereo buffer.\n");
    }

    // 11. Test Hybrid Deck A (Reel) + Deck B (Cosmos) in Coupled and Palimpsest modes
    {
        auto& da = core.deck(DeckRef::A);
        auto& db = core.deck(DeckRef::B);
        da.clear();
        db.clear();

        // Setup: Deck A in Reel Mode with 220 Hz tone; Deck B in Cosmos Mode initially silent
        da.set_engine_mode(CosmosDeck::EngineMode::Reel, true);
        db.set_engine_mode(CosmosDeck::EngineMode::Cosmos, true);
        da.set_feedback_norm(1.0f);
        da.set_dry_wet_norm(1.0f);
        da.set_drift_depth_norm(0.0f);
        da.set_grit_on(false);
        da.set_flux_on(false);
        da.set_reverse(false);
        da.set_pitch_norm(0.5f);
        da.set_reel_pos_norm(0.0f);
        da.set_reel_size_norm(1.0f);
        da.set_reel_env_norm(0.0f);

        db.set_feedback_norm(0.98f);
        db.set_blur_norm(0.75f);
        db.set_dry_wet_norm(1.0f);
        db.set_drift_depth_norm(0.0f);
        db.set_grit_on(false);
        db.set_flux_on(false);
        db.set_reverse(false);
        db.set_pitch_norm(0.5f);

        const float f220[1] = { 220.0f };
        fill_chord(da.line(0).raw(), kSR * 2, f220, 1, 0.45f);
        da.finalize_loaded_wav(kSR * 2, false);
        da.set_reel_playing(true, true);

        // 11a. Coupled Mode: Reel A must bleed into silent Cosmos B
        core.set_coupling(CosmosCore::CouplingMode::Coupled4Line);
        core.set_crossfade(1.0f); // Listen to Deck B
        std::fill(zero_l.begin(), zero_l.end(), 0.0f);
        std::fill(zero_r.begin(), zero_r.end(), 0.0f);
        for (size_t s = 0; s < kSR * 2; s += blk) core.process(in_ptrs, out_ptrs, blk);
        const float b_bleed_rms = compute_rms_buf(db.line(0).raw(), db.line(0).length());
        assert(b_bleed_rms > 0.04f);

        // 11b. Palimpsest Mode: Deck A Reel Grit craters open VCA revealing Deck B Cosmos (660 Hz)
        db.clear();
        db.set_feedback_norm(1.0f);
        db.set_blur_norm(0.15f);
        const float f660[1] = { 660.0f };
        fill_chord(db.line(0).raw(), kSR * 2, f660, 1, 0.50f);
        db.finalize_loaded_wav(kSR * 2, false);

        core.set_coupling(CosmosCore::CouplingMode::Palimpsest);
        core.set_crossfade(1.0f); // Crater-Reveal
        da.set_grit_mode(CosmosDeck::GritMode::Strata);
        da.set_grit_rate(0.95f);
        da.set_grit_patch(0.75f);
        da.set_grit_wear(1.0f);
        da.set_grit_on(true);

        // Run 6 seconds so Deck A Reel sheds oxide craters
        for (size_t s = 0; s < kSR * 6; s += blk) core.process(in_ptrs, out_ptrs, blk);

        // Verify Deck B's 660 Hz tone is clearly revealed inside Deck A's eroded craters
        // (measured per 100 ms stereo window: 66 full cycles of 660 Hz without diluting narrow craters)
        const size_t win_n = kSR / 10;
        std::vector<float> pal_l(win_n), pal_r(win_n);
        float max_vca = 0.0f;
        float max_mag_660 = 0.0f;
        for (int q = 0; q < 20; ++q) {
            for (size_t s = 0; s < win_n; s += blk) {
                core.process(in_ptrs, out_ptrs, blk);
                max_vca = std::max(max_vca, core.palimpsest_vca());
                for (size_t i = 0; i < blk && (s + i) < win_n; ++i) {
                    pal_l[s + i] = out_l[i];
                    pal_r[s + i] = out_r[i];
                }
            }
            max_mag_660 = std::max(max_mag_660, std::max(freq_mag(pal_l.data(), win_n, 660.0f),
                                                         freq_mag(pal_r.data(), win_n, 660.0f)));
        }
        std::printf("Hybrid Reel A + Cosmos B: Coupled B_rms=%.4f | Palimpsest peak_vca=%.3f, peak_B(660)=%.3f\n",
                    b_bleed_rms, max_vca, max_mag_660);
        assert(max_vca > 0.40f && max_mag_660 > 0.05f);
        std::printf("[PASS] Hybrid Reel A + Cosmos B works across Coupled and Palimpsest modes.\n");
    }

    // 12. Adversarial regression suite: GiantHall LFO trough wrap, Reel Pos CV + Env retrigger,
    //     stopped Reel Alt+Seq clear, Hybrid Coupled stopped-Reel zero drain, and 0.5x accumulator
    {
        auto& da = core.deck(DeckRef::A);
        auto& db = core.deck(DeckRef::B);
        da.clear();
        db.clear();
        std::fill(zero_l.begin(), zero_l.end(), 0.0f);
        std::fill(zero_r.begin(), zero_r.end(), 0.0f);

        // 12a. GiantHall 10-second run across multiple LFO troughs (catches float32 rpos == buf_len_f blowup)
        core.set_coupling(CosmosCore::CouplingMode::Independent);
        core.set_crossfade(0.0f);
        da.set_engine_mode(CosmosDeck::EngineMode::Cosmos, true);
        da.set_feedback_norm(1.0f);
        da.set_blur_norm(0.0f);
        da.set_dry_wet_norm(1.0f);
        da.set_drift_depth_norm(0.0f);
        da.set_grit_on(false);
        da.set_flux_mode(CosmosDeck::FluxMode::GiantHall);
        da.set_flux_param1(0.85f);
        da.set_flux_param2(0.35f);
        da.set_flux_mix(0.80f);
        da.set_flux_on(true);
        da.set_pitch_norm(0.5f);
        da.set_reverse(false);

        const float f220[1] = { 220.0f };
        fill_chord(da.line(0).raw(), kSR * 2, f220, 1, 0.35f);
        da.finalize_loaded_wav(kSR * 2, false);

        float prev_l = 0.0f, max_hall_step = 0.0f;
        bool first = true;
        for (size_t s = 0; s < kSR * 10; s += blk) {
            core.process(in_ptrs, out_ptrs, blk);
            for (size_t i = 0; i < blk; ++i) {
                assert(std::isfinite(out_l[i]) && std::isfinite(out_r[i]));
                if (!first) max_hall_step = std::max(max_hall_step, std::fabs(out_l[i] - prev_l));
                prev_l = out_l[i];
                first = false;
            }
        }
        assert(max_hall_step < 0.08f);

        // 12b. Reel Mode 1 kHz Pos CV scrub + Seq retrigger with Env = 0.65 (must be click-free!)
        da.set_flux_on(false);
        da.set_engine_mode(CosmosDeck::EngineMode::Reel, true);
        da.set_reel_pos_norm(0.10f);
        da.set_reel_size_norm(0.55f);
        da.set_reel_env_norm(0.65f);
        da.set_reel_playing(true, true);

        // Let playhead reach middle of window (env_gain == 1.0)
        for (size_t s = 0; s < kSR / 4; s += blk) core.process(in_ptrs, out_ptrs, blk);

        float max_reel_step = 0.0f;
        first = true;
        for (size_t b = 0; b < 200; ++b) {
            // 1 kHz Pos CV sweep inside window + mid-window Seq retrigger at b=80
            da.set_reel_pos_mod(0.08f * std::sin(kTwoPi * 3.0f * float(b) / 1000.0f));
            if (b == 80) da.retrigger_reel();
            core.process(in_ptrs, out_ptrs, blk);
            for (size_t i = 0; i < blk; ++i) {
                if (!first) max_reel_step = std::max(max_reel_step, std::fabs(out_l[i] - prev_l));
                prev_l = out_l[i];
                first = false;
            }
        }
        da.set_reel_pos_mod(0.0f);
        assert(max_reel_step < 0.06f);

        // 12c. Stopped Reel Alt+Seq Clear All must wipe tape & restore oxide health even while stopped
        da.set_reel_playing(false, true);
        da.set_clear_all_held(true);
        // 2 s tape cleared at 4x speed = 0.5 s; run 0.6 s
        for (size_t s = 0; s < (kSR * 6) / 10; s += blk) core.process(in_ptrs, out_ptrs, blk);
        da.set_clear_all_held(false);
        const float wiped_rms = compute_rms_buf(da.line(0).raw(), da.line(0).length());
        assert(wiped_rms < 0.01f);

        // 12d. Hybrid Coupled with stopped Reel A must NOT attenuate Cosmos B's 100% sustain loop
        db.clear();
        db.set_engine_mode(CosmosDeck::EngineMode::Cosmos, true);
        db.set_feedback_norm(1.0f);
        db.set_blur_norm(1.0f); // Max blur (previously dropped 11% per pass!)
        db.set_dry_wet_norm(1.0f);
        db.set_grit_on(false);
        db.set_flux_on(false);
        fill_chord(db.line(0).raw(), kSR, f220, 1, 0.35f);
        db.finalize_loaded_wav(kSR, false);
        auto deck_total_rms = [](const CosmosDeck& d) {
            const float r0 = compute_rms_buf(d.line(0).raw(), d.line(0).length());
            const float r1 = compute_rms_buf(d.line(1).raw(), d.line(1).length());
            const float l0 = float(d.line(0).length());
            const float l1 = float(d.line(1).length());
            return std::sqrt((r0 * r0 * l0 + r1 * r1 * l1) / (l0 + l1));
        };
        const float b_rms_before = deck_total_rms(db);

        core.set_coupling(CosmosCore::CouplingMode::Coupled4Line);
        for (size_t s = 0; s < kSR * 4; s += blk) core.process(in_ptrs, out_ptrs, blk);
        const float b_rms_after = deck_total_rms(db);
        assert(b_rms_after > b_rms_before * 0.90f);

        // 12e. Fractional-speed (0.5x) write immediately after clear() has zero 2x accumulator gain spike
        da.clear();
        da.set_engine_mode(CosmosDeck::EngineMode::Cosmos, true);
        da.set_feedback_norm(1.0f);
        da.set_blur_norm(0.0f);
        da.set_pitch_norm(0.25f); // 0.5x speed
        fill_chord(da.line(0).raw(), kSR, f220, 1, 0.35f);
        da.finalize_loaded_wav(kSR, false);
        core.set_coupling(CosmosCore::CouplingMode::Independent);
        for (size_t s = 0; s < kSR / 2; s += blk) core.process(in_ptrs, out_ptrs, blk);
        float peak_buf = 0.0f;
        for (size_t i = 0; i < da.line(0).length(); ++i) {
            peak_buf = std::max(peak_buf, std::fabs(da.line(0).raw()[i].l));
        }
        assert(peak_buf < 0.55f);

        std::printf("Adversarial regressions: Hall_step=%.4f | Reel_CV+Env_step=%.4f | Wiped_rms=%.4f | StoppedCoupled=%.3f->%.3f | HalfSpd_peak=%.3f\n",
                    max_hall_step, max_reel_step, wiped_rms, b_rms_before, b_rms_after, peak_buf);
        std::printf("[PASS] All adversarial edge-case regressions verified clean.\n");
    }

    // 13. Round-2 adversarial regression suite:
    //     13a: Reel wrap/rev/retrigger with Glow=1.0 (shimmer tap active) click-free
    //     13b: Palimpsest Flake-Gate closes cleanly when Grit is released or Reel A stops
    //     13c: Rapid Cosmos <-> Reel switch bounce (<40 ms) click-free
    //     13d: Reel Long -> Short scale shrink past current playhead click-free
    //     13e: Reel Feedback (Mix = 0.0) decays loop cleanly without requiring Record or Grit
    {
        auto& da = core.deck(DeckRef::A);
        auto& db = core.deck(DeckRef::B);
        da.clear();
        db.clear();
        std::fill(zero_l.begin(), zero_l.end(), 0.0f);
        std::fill(zero_r.begin(), zero_r.end(), 0.0f);

        const float f220[1] = { 220.0f };
        fill_chord(da.line(0).raw(), kSR * 4, f220, 1, 0.40f);
        da.finalize_loaded_wav(kSR * 4, false);
        da.set_feedback_norm(1.0f);
        da.set_dry_wet_norm(1.0f);
        da.set_grit_on(false);
        da.set_flux_on(false);
        da.set_pitch_norm(0.5f);
        da.set_reverse(false);

        // 13a. Reel sub-window wrap + reverse + retrigger with Glow = 1.0 (max shimmer tap offset)
        core.set_coupling(CosmosCore::CouplingMode::Independent);
        core.set_crossfade(0.0f);
        da.set_engine_mode(CosmosDeck::EngineMode::Reel, true);
        da.set_drift_depth_norm(1.0f); // Max micro-tap shimmer (>75% Glow)
        da.set_reel_pos_norm(0.05f);
        da.set_reel_size_norm(0.25f);  // Short sub-window so multiple wraps occur
        da.set_reel_env_norm(0.0f);
        da.set_reel_playing(true, true);

        // Settle shimmer offset smoother
        for (size_t s = 0; s < kSR / 4; s += blk) core.process(in_ptrs, out_ptrs, blk);

        float prev_l = 0.0f, max_shimmer_step = 0.0f;
        bool first = true;
        for (size_t b = 0; b < 500; ++b) {
            if (b == 150) da.set_reverse(true);
            if (b == 300) da.retrigger_reel();
            core.process(in_ptrs, out_ptrs, blk);
            for (size_t i = 0; i < blk; ++i) {
                if (!first) max_shimmer_step = std::max(max_shimmer_step, std::fabs(out_l[i] - prev_l));
                prev_l = out_l[i];
                first = false;
            }
        }
        assert(max_shimmer_step < 0.06f);

        // 13b. Palimpsest Flake-Gate must close cleanly after Grit release (not latch open!)
        da.set_drift_depth_norm(0.0f);
        da.set_reverse(false);
        da.set_reel_size_norm(1.0f);
        core.set_coupling(CosmosCore::CouplingMode::Palimpsest);
        core.set_crossfade(0.0f); // Pure Active Flake-Gate
        da.set_grit_mode(CosmosDeck::GritMode::Strata);
        da.set_grit_rate(0.95f);
        da.set_grit_patch(0.50f);
        da.set_grit_wear(0.80f);
        da.set_grit_on(true);
        float active_vca = 0.0f;
        for (size_t s = 0; s < kSR * 2; s += blk) {
            core.process(in_ptrs, out_ptrs, blk);
            active_vca = std::max(active_vca, core.palimpsest_vca());
        }
        da.set_grit_on(false);
        for (size_t s = 0; s < kSR / 2; s += blk) core.process(in_ptrs, out_ptrs, blk);
        const float released_vca = core.palimpsest_vca();
        assert(active_vca > 0.15f && released_vca < 0.02f);

        // 13c. Rapid switch bounce (Cosmos -> Reel -> Cosmos -> Reel every 10 ms) must be click-free
        core.set_coupling(CosmosCore::CouplingMode::Independent);
        core.set_crossfade(0.0f);
        da.clear();
        fill_chord(da.line(0).raw(), kSR * 2, f220, 1, 0.40f);
        da.finalize_loaded_wav(kSR * 2, false);
        da.set_engine_mode(CosmosDeck::EngineMode::Cosmos, true);
        for (size_t s = 0; s < kSR / 10; s += blk) core.process(in_ptrs, out_ptrs, blk);

        float max_bounce_step = 0.0f;
        first = true;
        for (size_t b = 0; b < 120; ++b) {
            if (b == 10 || b == 30) da.set_engine_mode(CosmosDeck::EngineMode::Reel);
            if (b == 20 || b == 40) da.set_engine_mode(CosmosDeck::EngineMode::Cosmos);
            core.process(in_ptrs, out_ptrs, blk);
            for (size_t i = 0; i < blk; ++i) {
                if (!first) max_bounce_step = std::max(max_bounce_step, std::fabs(out_l[i] - prev_l));
                prev_l = out_l[i];
                first = false;
            }
        }
        assert(max_bounce_step < 0.05f);

        // 13d. Reel Long -> Short scale shrink past current playhead must be click-free
        da.clear();
        da.set_length_scale(CosmosDeck::LengthScale::Long);
        da.set_engine_mode(CosmosDeck::EngineMode::Reel, true);
        core.process(in_ptrs, out_ptrs, blk); // apply Long length
        fill_chord(da.line(0).raw(), da.line(0).length(), f220, 1, 0.35f);
        da.set_reel_pos_norm(0.75f); // Playhead well past Short length!
        da.set_reel_size_norm(1.0f);
        da.retrigger_reel();
        for (size_t s = 0; s < kSR / 10; s += blk) core.process(in_ptrs, out_ptrs, blk);

        float max_shrink_step = 0.0f;
        first = true;
        for (size_t b = 0; b < 60; ++b) {
            if (b == 10) da.set_length_scale(CosmosDeck::LengthScale::Short);
            core.process(in_ptrs, out_ptrs, blk);
            for (size_t i = 0; i < blk; ++i) {
                if (!first) max_shrink_step = std::max(max_shrink_step, std::fabs(out_l[i] - prev_l));
                prev_l = out_l[i];
                first = false;
            }
        }
        assert(max_shrink_step < 0.05f);

        // 13e. Reel Mode Mix (Feedback) = 0.0 decays tape cleanly even with Record OFF & Grit OFF
        da.set_reel_pos_norm(0.0f);
        da.set_reel_size_norm(1.0f);
        da.set_feedback_norm(0.0f);
        const size_t short_len = da.line(0).length();
        for (size_t s = 0; s < short_len + kSR / 2; s += blk) core.process(in_ptrs, out_ptrs, blk);
        const float decayed_rms = compute_rms_buf(da.line(0).raw(), short_len);
        assert(decayed_rms < 0.01f);

        std::printf("Round-2 regressions: Shimmer_step=%.4f | FlakeGate=%.3f->%.4f | Bounce_step=%.4f | Shrink_step=%.4f | ReelFb0_rms=%.4f\n",
                    max_shimmer_step, active_vca, released_vca, max_bounce_step, max_shrink_step, decayed_rms);
        std::printf("[PASS] All round-2 adversarial regressions verified clean.\n");
    }

    // 14. Round-3 adversarial regression suite:
    //     14a: Grit ON + Strata -> PhantomBleed & Grit Rate -> 0.0 decays Line 2 & Flake-Gate cleanly
    //     14b: Sweeping Reel Env across kEnvActiveThresh (0.8 -> 0.0) near loop boundary is click-free
    //     14c: Flipping Cosmos -> Reel during SD load-muting does NOT unmute deck (no State::muting deadlock)
    //     14d: Live dry pass-through stays continuous (zero step click) when _loading toggles
    {
        auto& da = core.deck(DeckRef::A);
        auto& db = core.deck(DeckRef::B);
        da.clear();
        db.clear();
        std::fill(zero_l.begin(), zero_l.end(), 0.0f);
        std::fill(zero_r.begin(), zero_r.end(), 0.0f);

        const float f220[1] = { 220.0f };
        fill_chord(da.line(0).raw(), kSR * 2, f220, 1, 0.40f);
        da.finalize_loaded_wav(kSR * 2, false);
        da.set_feedback_norm(1.0f);
        da.set_dry_wet_norm(1.0f);
        da.set_flux_on(false);
        da.set_pitch_norm(0.5f);
        da.set_reverse(false);

        // 14a. Grit ON + Strata -> PhantomBleed (Line 2 must decay) & Grit Rate -> 0.0 (Flake-Gate must close)
        core.set_coupling(CosmosCore::CouplingMode::Palimpsest);
        core.set_crossfade(0.0f);
        da.set_engine_mode(CosmosDeck::EngineMode::Cosmos, true);
        da.set_grit_mode(CosmosDeck::GritMode::Strata);
        da.set_grit_rate(0.95f);
        da.set_grit_patch(0.50f);
        da.set_grit_wear(0.80f);
        da.set_grit_on(true);
        // Advance until Line 2 is actively flaking (> 0.10) so the PhantomBleed switch truly tests decay
        float l2_before = 0.0f;
        for (size_t s = 0; s < kSR * 4; s += blk) {
            core.process(in_ptrs, out_ptrs, blk);
            l2_before = da.line(1).disintegrator().active_flake();
            if (l2_before > 0.10f) break;
        }
        assert(l2_before > 0.10f);

        // Switch to PhantomBleed while Grit stays ON -> Line 2 must decay cleanly to 0
        da.set_grit_mode(CosmosDeck::GritMode::PhantomBleed);
        for (size_t s = 0; s < kSR / 2; s += blk) core.process(in_ptrs, out_ptrs, blk);
        const float l2_after = da.line(1).disintegrator().active_flake();
        assert(l2_after < 0.01f);

        // Advance until Line 1 is actively flaking (> 0.10), then dial Grit Rate to 0.0 while Grit stays ON
        float l1_before = 0.0f;
        for (size_t s = 0; s < kSR * 4; s += blk) {
            core.process(in_ptrs, out_ptrs, blk);
            l1_before = da.line(0).disintegrator().active_flake();
            if (l1_before > 0.10f) break;
        }
        assert(l1_before > 0.10f);
        da.set_grit_rate(0.0f);
        for (size_t s = 0; s < kSR / 2; s += blk) core.process(in_ptrs, out_ptrs, blk);
        const float zero_rate_vca = core.palimpsest_vca();
        assert(zero_rate_vca < 0.02f);
        da.set_grit_on(false);

        // 14b. Sweeping Reel Env from 0.8 -> 0.0 across kEnvActiveThresh right at a loop edge must be click-free
        core.set_coupling(CosmosCore::CouplingMode::Independent);
        core.set_crossfade(0.0f);
        da.clear();
        fill_chord(da.line(0).raw(), kSR * 2, f220, 1, 0.40f);
        da.finalize_loaded_wav(kSR * 2, false);
        da.set_engine_mode(CosmosDeck::EngineMode::Reel, true);
        da.set_reel_pos_norm(0.0f);
        da.set_reel_size_norm(0.25f);
        da.set_reel_env_norm(0.80f);
        da.set_reel_playing(true, true);
        da.retrigger_reel();
        // Run 4 blocks (4 ms) so playhead is right inside the rising edge where _env_smooth << 1.0
        for (size_t b = 0; b < 4; ++b) core.process(in_ptrs, out_ptrs, blk);

        float prev_l = 0.0f, max_env_step = 0.0f;
        bool first = true;
        for (size_t b = 0; b < 40; ++b) {
            if (b == 2) da.set_reel_env_norm(0.0f); // Drop straight across kEnvActiveThresh (0.02)
            core.process(in_ptrs, out_ptrs, blk);
            for (size_t i = 0; i < blk; ++i) {
                if (!first) max_env_step = std::max(max_env_step, std::fabs(out_l[i] - prev_l));
                prev_l = out_l[i];
                first = false;
            }
        }
        assert(max_env_step < 0.05f);

        // 14c. Load-muting + Cosmos -> Reel switch must NOT unmute deck (prevents State::muting deadlock)
        da.set_engine_mode(CosmosDeck::EngineMode::Cosmos, true);
        da.set_mute(false);
        for (size_t s = 0; s < kSR / 20; s += blk) core.process(in_ptrs, out_ptrs, blk);
        assert(!da.is_output_silent());

        da.set_load_muting(true);
        da.set_mute(true);
        // Flip Mod switch to Reel mid-mute ramp!
        da.set_engine_mode(CosmosDeck::EngineMode::Reel);
        for (size_t s = 0; s < kSR / 20; s += blk) core.process(in_ptrs, out_ptrs, blk);
        assert(da.is_output_silent()); // Must reach mute-idle cleanly without deadlock!
        da.set_load_muting(false);
        da.set_mute(false);
        for (size_t s = 0; s < kSR / 20; s += blk) core.process(in_ptrs, out_ptrs, blk);

        // 14d. Live dry pass-through stays continuous (zero click) across _loading true/false toggle
        da.set_dry_wet_norm(0.25f); // 75% live dry pass-through
        da.set_mute(true);          // Deck wet output muted (as in State::muting -> State::loading)
        for (size_t s = 0; s < kSR / 20; s += blk) core.process(in_ptrs, out_ptrs, blk);
        assert(da.is_output_silent());

        std::vector<float> dry_l(blk), dry_r(blk);
        const float* dry_in_ptrs[2] = { dry_l.data(), dry_r.data() };
        float phase = 0.0f;
        const float dphase = kTwoPi * 220.0f / float(kSR);
        float max_dry_load_step = 0.0f;
        first = true;
        for (size_t b = 0; b < 40; ++b) {
            if (b == 10) da.set_loading(true);
            if (b == 25) da.set_loading(false);
            for (size_t i = 0; i < blk; ++i) {
                dry_l[i] = dry_r[i] = 0.5f * std::sin(phase);
                phase += dphase;
            }
            core.process(dry_in_ptrs, out_ptrs, blk);
            for (size_t i = 0; i < blk; ++i) {
                if (!first) max_dry_load_step = std::max(max_dry_load_step, std::fabs(out_l[i] - prev_l));
                prev_l = out_l[i];
                first = false;
            }
        }
        assert(max_dry_load_step < 0.03f);

        std::printf("Round-3 regressions: PhantomL2=%.3f->%.4f | ZeroRateVCA=%.4f | EnvThresh_step=%.4f | LoadDry_step=%.4f\n",
                    l2_before, l2_after, zero_rate_vca, max_env_step, max_dry_load_step);
        std::printf("[PASS] All round-3 adversarial regressions verified clean.\n");
    }

    // 15. Round-4 adversarial regression suite:
    //     15a: Coupled4Line (Blur=1.0) SD load on Deck A bakes ZERO step click into Deck B's loop
    //     15b: Hybrid Coupled (Reel A + Cosmos B, Blur=1.0) SD load on Deck A bakes ZERO click into Deck B
    //     15c: Steady-state Reel Mode with Grit ON decays Line 2's stale active_flake cleanly to 0
    {
        auto& da = core.deck(DeckRef::A);
        auto& db = core.deck(DeckRef::B);
        da.clear();
        db.clear();
        std::fill(zero_l.begin(), zero_l.end(), 0.0f);
        std::fill(zero_r.begin(), zero_r.end(), 0.0f);

        const float f220[1] = { 220.0f };
        const float f330[1] = { 330.0f };
        fill_chord(da.line(0).raw(), kSR, f220, 1, 0.45f);
        da.finalize_loaded_wav(kSR, false);
        fill_chord(db.line(0).raw(), kSR, f330, 1, 0.45f);
        db.finalize_loaded_wav(kSR, false);

        da.set_engine_mode(CosmosDeck::EngineMode::Cosmos, true);
        db.set_engine_mode(CosmosDeck::EngineMode::Cosmos, true);
        da.set_feedback_norm(1.0f);
        db.set_feedback_norm(1.0f);
        da.set_blur_norm(1.0f);
        db.set_blur_norm(1.0f);
        da.set_dry_wet_norm(1.0f);
        db.set_dry_wet_norm(1.0f);
        da.set_grit_on(false);
        db.set_grit_on(false);
        da.set_flux_on(false);
        db.set_flux_on(false);
        da.set_mute(false);
        db.set_mute(false);

        // 15a. Coupled4Line (Blur=1.0): listen to Deck B across Deck A's full SD load sequence & 1.2s replay
        core.set_coupling(CosmosCore::CouplingMode::Coupled4Line);
        core.set_crossfade(1.0f); // Listen to Deck B
        for (size_t s = 0; s < kSR / 5; s += blk) core.process(in_ptrs, out_ptrs, blk);

        // Simulate CosmosDeckStorage::load() on Deck A: 5 ms muting -> 10 ms loading -> finalize -> 10 ms exit
        const size_t blen = db.line(0).length();
        const size_t pos_a0 = (static_cast<size_t>(db.line(0).norm_pos() * float(blen)) + 8) % blen;
        da.set_load_muting(true);
        da.set_mute(true);
        for (size_t s = 0; s < (kSR * 5) / 1000 + blk; s += blk) core.process(in_ptrs, out_ptrs, blk);
        assert(da.is_output_silent());
        da.set_loading(true);
        for (size_t s = 0; s < (kSR * 10) / 1000; s += blk) core.process(in_ptrs, out_ptrs, blk);
        fill_chord(da.line(0).raw(), kSR, f220, 1, 0.45f);
        da.finalize_loaded_wav(kSR, false);
        for (size_t s = 0; s < (kSR * 10) / 1000; s += blk) core.process(in_ptrs, out_ptrs, blk);
        const size_t pos_a1 = (static_cast<size_t>(db.line(0).norm_pos() * float(blen)) + blen - 8) % blen;

        // Inspect the exact SDRAM slice written into Deck B across load entry + exit for any baked-in step click
        float max_coupled_load_step = 0.0f;
        for (size_t p = pos_a0; p != pos_a1; p = (p + 1) % blen) {
            const size_t next = (p + 1) % blen;
            max_coupled_load_step = std::max(max_coupled_load_step,
                std::fabs(db.line(0).raw()[next].l - db.line(0).raw()[p].l));
        }

        // 15b. Hybrid Coupled (Reel A + Cosmos B, Blur=1.0): Deck A SD load bakes ZERO click into Deck B
        da.set_engine_mode(CosmosDeck::EngineMode::Reel, true);
        da.set_reel_playing(true, true);
        db.clear();
        fill_chord(db.line(0).raw(), kSR, f330, 1, 0.45f);
        db.finalize_loaded_wav(kSR, false);
        db.set_blur_norm(1.0f);
        for (size_t s = 0; s < kSR / 5; s += blk) core.process(in_ptrs, out_ptrs, blk);

        const size_t blen2 = db.line(0).length();
        const size_t pos_b0 = (static_cast<size_t>(db.line(0).norm_pos() * float(blen2)) + 8) % blen2;
        da.set_load_muting(true);
        da.set_mute(true);
        for (size_t s = 0; s < (kSR * 5) / 1000 + blk; s += blk) core.process(in_ptrs, out_ptrs, blk);
        assert(da.is_output_silent());
        da.set_loading(true);
        for (size_t s = 0; s < (kSR * 10) / 1000; s += blk) core.process(in_ptrs, out_ptrs, blk);
        fill_chord(da.line(0).raw(), kSR, f220, 1, 0.45f);
        da.finalize_loaded_wav(kSR, false);
        for (size_t s = 0; s < (kSR * 10) / 1000; s += blk) core.process(in_ptrs, out_ptrs, blk);
        const size_t pos_b1 = (static_cast<size_t>(db.line(0).norm_pos() * float(blen2)) + blen2 - 8) % blen2;

        float max_hybrid_load_step = 0.0f;
        for (size_t p = pos_b0; p != pos_b1; p = (p + 1) % blen2) {
            const size_t next = (p + 1) % blen2;
            max_hybrid_load_step = std::max(max_hybrid_load_step,
                std::fabs(db.line(0).raw()[next].l - db.line(0).raw()[p].l));
        }

        // 15c. Cosmos (Grit ON) -> Reel switch: Line 2 stale flake decays cleanly to 0 while Grit stays ON
        core.set_coupling(CosmosCore::CouplingMode::Independent);
        da.set_engine_mode(CosmosDeck::EngineMode::Cosmos, true);
        da.set_grit_mode(CosmosDeck::GritMode::Strata);
        da.set_grit_rate(0.95f);
        da.set_grit_patch(0.50f);
        da.set_grit_wear(0.80f);
        da.set_grit_on(true);
        float l2_before_reel = 0.0f;
        for (size_t s = 0; s < kSR * 4; s += blk) {
            core.process(in_ptrs, out_ptrs, blk);
            l2_before_reel = da.line(1).disintegrator().active_flake();
            if (l2_before_reel > 0.10f) break;
        }
        assert(l2_before_reel > 0.10f);

        da.set_engine_mode(CosmosDeck::EngineMode::Reel); // 40 ms live crossfade while Grit stays ON
        for (size_t s = 0; s < kSR / 2; s += blk) core.process(in_ptrs, out_ptrs, blk);
        const float l2_in_reel = da.line(1).disintegrator().active_flake();
        assert(l2_in_reel < 0.01f);
        da.set_grit_on(false);

        std::printf("Round-4 regressions: CoupledLoad_step=%.4f | HybridLoad_step=%.4f | ReelL2=%.3f->%.4f\n",
                    max_coupled_load_step, max_hybrid_load_step, l2_before_reel, l2_in_reel);
        assert(max_coupled_load_step < 0.04f);
        assert(max_hybrid_load_step < 0.04f);
        std::printf("[PASS] All round-4 adversarial regressions verified clean.\n");
    }

    // 16. Round-5 regression suite:
    //     16a: Live Coupled4Line switches (Cosmos <-> Reel, Alt+Play B Donor, Coupled <-> Independent)
    //          at Blur=1.0 bake ZERO step clicks into Deck B's SDRAM loop
    //     16b: Short WAV (< 100 ms / kMinLineFrames) cleanly zeroes padding & fades actual payload end
    {
        auto& da = core.deck(DeckRef::A);
        auto& db = core.deck(DeckRef::B);
        da.clear();
        db.clear();
        std::fill(zero_l.begin(), zero_l.end(), 0.0f);
        std::fill(zero_r.begin(), zero_r.end(), 0.0f);

        const float f220[1] = { 220.0f };
        const float f330[1] = { 330.0f };
        fill_chord(da.line(0).raw(), kSR, f220, 1, 0.45f);
        da.finalize_loaded_wav(kSR, false);
        fill_chord(db.line(0).raw(), kSR, f330, 1, 0.45f);
        db.finalize_loaded_wav(kSR, false);

        da.set_engine_mode(CosmosDeck::EngineMode::Cosmos, true);
        db.set_engine_mode(CosmosDeck::EngineMode::Cosmos, true);
        da.set_reel_pos_norm(0.0f);
        da.set_reel_size_norm(1.0f);
        da.set_reel_env_norm(0.0f);
        da.set_feedback_norm(1.0f);
        db.set_feedback_norm(1.0f);
        da.set_blur_norm(1.0f);
        db.set_blur_norm(1.0f);
        da.set_dry_wet_norm(1.0f);
        db.set_dry_wet_norm(1.0f);
        da.set_grit_on(false);
        db.set_grit_on(false);
        da.set_flux_on(false);
        db.set_flux_on(false);
        da.set_mute(false);
        db.set_mute(false);

        core.set_coupling(CosmosCore::CouplingMode::Coupled4Line);
        for (size_t s = 0; s < kSR / 5; s += blk) core.process(in_ptrs, out_ptrs, blk);

        const size_t blen = db.line(0).length();
        auto measure_step = [&](size_t start_p) {
            const size_t end_p = (static_cast<size_t>(db.line(0).norm_pos() * float(blen)) + blen - 8) % blen;
            float ms = 0.0f;
            for (size_t p = start_p; p != end_p; p = (p + 1) % blen) {
                const size_t next = (p + 1) % blen;
                ms = std::max(ms, std::fabs(db.line(0).raw()[next].l - db.line(0).raw()[p].l));
            }
            return ms;
        };
        auto cur_p = [&]() { return (static_cast<size_t>(db.line(0).norm_pos() * float(blen)) + 8) % blen; };

        // Exercise all 6 live Coupled4Line transitions sequentially
        size_t sp = cur_p();
        da.set_engine_mode(CosmosDeck::EngineMode::Reel);     // 1. Cosmos -> Reel (40 ms xfade)
        for (size_t s = 0; s < kSR / 16; s += blk) core.process(in_ptrs, out_ptrs, blk);
        const float s1 = measure_step(sp);

        sp = cur_p();
        da.set_engine_mode(CosmosDeck::EngineMode::Cosmos);   // 2. Reel -> Cosmos (40 ms xfade)
        for (size_t s = 0; s < kSR / 16; s += blk) core.process(in_ptrs, out_ptrs, blk);
        const float s2 = measure_step(sp);

        sp = cur_p();
        db.set_mute(true);                                    // 3. 4x4 Coupled -> Phantom Donor
        for (size_t s = 0; s < kSR / 32; s += blk) core.process(in_ptrs, out_ptrs, blk);
        const float s3 = measure_step(sp);

        sp = cur_p();
        db.set_mute(false);                                   // 4. Phantom Donor -> 4x4 Coupled
        for (size_t s = 0; s < kSR / 32; s += blk) core.process(in_ptrs, out_ptrs, blk);
        const float s4 = measure_step(sp);

        sp = cur_p();
        core.set_coupling(CosmosCore::CouplingMode::Independent); // 5. Coupled -> Independent
        for (size_t s = 0; s < kSR / 32; s += blk) core.process(in_ptrs, out_ptrs, blk);
        const float s5 = measure_step(sp);

        sp = cur_p();
        core.set_coupling(CosmosCore::CouplingMode::Coupled4Line); // 6. Independent -> Coupled
        for (size_t s = 0; s < kSR / 32; s += blk) core.process(in_ptrs, out_ptrs, blk);
        const float s6 = measure_step(sp);

        // 7. Coupled4Line <-> Independent while Deck B is in GritMode::PhantomBleed (Round-6 fix)
        db.set_grit_mode(CosmosDeck::GritMode::PhantomBleed);
        for (size_t s = 0; s < kSR / 32; s += blk) core.process(in_ptrs, out_ptrs, blk);
        sp = cur_p();
        core.set_coupling(CosmosCore::CouplingMode::Independent);
        for (size_t s = 0; s < kSR / 32; s += blk) core.process(in_ptrs, out_ptrs, blk);
        core.set_coupling(CosmosCore::CouplingMode::Coupled4Line);
        for (size_t s = 0; s < kSR / 32; s += blk) core.process(in_ptrs, out_ptrs, blk);
        const float s7 = measure_step(sp);
        db.set_grit_mode(CosmosDeck::GritMode::Strata);

        const float max_live_route_step = std::max({ s1, s2, s3, s4, s5, s6, s7 });

        // 16b. Short WAV (< 100 ms): stale audio in [2400..4799] must be zeroed & end faded cleanly
        fill_chord(da.line(0).raw(), kSR, f220, 1, 0.50f); // Stale full-length audio
        fill_chord(da.line(0).raw(), 2400, f330, 1, 0.45f); // New 50 ms WAV
        da.finalize_loaded_wav(2400, false);
        float stale_tail_peak = 0.0f;
        for (size_t i = 2400; i < da.line(0).length(); ++i) {
            stale_tail_peak = std::max(stale_tail_peak, std::fabs(da.line(0).raw()[i].l));
        }
        const float short_end_step = std::fabs(da.line(0).raw()[2399].l);

        std::printf("Round-5/6 regressions: LiveRoute_step=%.4f (C->R=%.4f R->C=%.4f Don+=%.4f Don-=%.4f Ind=%.4f Cpl=%.4f PhB=%.4f) | ShortWav_tail=%.6f | ShortWav_end=%.6f\n",
                    max_live_route_step, s1, s2, s3, s4, s5, s6, s7, stale_tail_peak, short_end_step);
        assert(max_live_route_step < 0.04f);
        assert(stale_tail_peak == 0.0f);
        assert(short_end_step < 0.01f);
        std::printf("[PASS] All round-5/6 regressions verified clean.\n");
    }

    // 17. Round-7 regression suite (live FX & Route switch crossfades):
    //     17a: Grit + Tap into/out of PhantomBleed at Blur=1.0 bakes ZERO step click into SDRAM
    //     17b: Center Route switch Coupled4Line <-> Palimpsest at xf=0.75 is click-free on master out
    //     17c: Flux + Tap GiantHall <-> Filter while holding Flux (gate=1.0) is click-free
    {
        auto& da = core.deck(DeckRef::A);
        auto& db = core.deck(DeckRef::B);
        da.clear();
        db.clear();
        std::fill(zero_l.begin(), zero_l.end(), 0.0f);
        std::fill(zero_r.begin(), zero_r.end(), 0.0f);

        const float f220[1] = { 220.0f };
        const float f330[1] = { 330.0f };
        fill_chord(da.line(0).raw(), kSR, f220, 1, 0.45f);
        da.finalize_loaded_wav(kSR, false);
        fill_chord(db.line(0).raw(), kSR, f330, 1, 0.45f);
        db.finalize_loaded_wav(kSR, false);

        da.set_engine_mode(CosmosDeck::EngineMode::Cosmos, true);
        db.set_engine_mode(CosmosDeck::EngineMode::Cosmos, true);
        da.set_feedback_norm(1.0f);
        db.set_feedback_norm(1.0f);
        da.set_blur_norm(1.0f);
        db.set_blur_norm(1.0f);
        da.set_dry_wet_norm(1.0f);
        db.set_dry_wet_norm(1.0f);
        da.set_grit_mode(CosmosDeck::GritMode::Strata);
        db.set_grit_mode(CosmosDeck::GritMode::Strata);
        da.set_grit_on(false);
        db.set_grit_on(false);
        da.set_flux_on(false);
        db.set_flux_on(false);
        da.set_mute(false);
        db.set_mute(false);

        // 17a. Live Grit + Tap (Strata -> PhantomBleed -> TapeDrive) at Blur = 1.0 in Coupled4Line
        core.set_coupling(CosmosCore::CouplingMode::Coupled4Line);
        core.set_crossfade(0.75f);
        for (size_t s = 0; s < kSR / 5; s += blk) core.process(in_ptrs, out_ptrs, blk);

        const size_t blen = db.line(0).length();
        const size_t p0 = (static_cast<size_t>(db.line(0).norm_pos() * float(blen)) + 8) % blen;
        db.set_grit_mode(CosmosDeck::GritMode::PhantomBleed);
        for (size_t s = 0; s < kSR / 32; s += blk) core.process(in_ptrs, out_ptrs, blk);
        db.set_grit_mode(CosmosDeck::GritMode::TapeDrive);
        for (size_t s = 0; s < kSR / 32; s += blk) core.process(in_ptrs, out_ptrs, blk);
        const size_t p1 = (static_cast<size_t>(db.line(0).norm_pos() * float(blen)) + blen - 8) % blen;

        float max_phb_switch_step = 0.0f;
        for (size_t p = p0; p != p1; p = (p + 1) % blen) {
            const size_t next = (p + 1) % blen;
            max_phb_switch_step = std::max(max_phb_switch_step,
                std::fabs(db.line(0).raw()[next].l - db.line(0).raw()[p].l));
        }

        // 17b. Live Center Route switch Coupled4Line -> Palimpsest -> Coupled4Line at xf = 0.75
        float prev_l = 0.0f, max_pal_route_step = 0.0f;
        bool first = true;
        for (size_t b = 0; b < 60; ++b) {
            if (b == 10) core.set_coupling(CosmosCore::CouplingMode::Palimpsest);
            if (b == 35) core.set_coupling(CosmosCore::CouplingMode::Coupled4Line);
            core.process(in_ptrs, out_ptrs, blk);
            for (size_t i = 0; i < blk; ++i) {
                if (!first) max_pal_route_step = std::max(max_pal_route_step, std::fabs(out_l[i] - prev_l));
                prev_l = out_l[i];
                first = false;
            }
        }

        // 17c. Live Flux + Tap (GiantHall -> Filter -> GiantHall) while holding Flux ON
        core.set_coupling(CosmosCore::CouplingMode::Independent);
        core.set_crossfade(0.0f);
        da.set_flux_mode(CosmosDeck::FluxMode::GiantHall);
        da.set_flux_param1(0.85f);
        da.set_flux_param2(0.45f);
        da.set_flux_mix(0.80f);
        da.set_flux_on(true);
        // Build up live GiantHall reverb tail
        for (size_t s = 0; s < kSR / 4; s += blk) core.process(in_ptrs, out_ptrs, blk);

        float max_flux_switch_step = 0.0f;
        first = true;
        for (size_t b = 0; b < 80; ++b) {
            if (b == 10) da.set_flux_mode(CosmosDeck::FluxMode::Filter);
            if (b == 45) da.set_flux_mode(CosmosDeck::FluxMode::GiantHall);
            core.process(in_ptrs, out_ptrs, blk);
            for (size_t i = 0; i < blk; ++i) {
                if (!first) max_flux_switch_step = std::max(max_flux_switch_step, std::fabs(out_l[i] - prev_l));
                prev_l = out_l[i];
                first = false;
            }
        }
        da.set_flux_on(false);

        std::printf("Round-7 regressions: PhantomBleedSwitch_step=%.4f | PalimpsestRoute_step=%.4f | FluxSwitch_step=%.4f\n",
                    max_phb_switch_step, max_pal_route_step, max_flux_switch_step);
        assert(max_phb_switch_step < 0.04f);
        assert(max_pal_route_step < 0.04f);
        assert(max_flux_switch_step < 0.05f);
        std::printf("[PASS] All round-7 live mode-switch crossfades verified clean.\n");
    }

    // 18. Round-8 regression suite:
    //     18a: Resonant Filter state clears cleanly on idle / clear() (no 0 dBFS ghost ring on re-entry)
    //     18b: Staged Filter cutoff/Q sweeps at max resonance remain strictly finite & bounded
    //     18c: DriftingLine non-wrapping Size sweep + Reverse does NOT clobber active 40 ms crossfade
    //     18d: Reel sub-window Reverse pressed 150 samples from edge is NOT clobbered by wrap splice
    {
        auto& da = core.deck(DeckRef::A);
        auto& db = core.deck(DeckRef::B);
        da.clear();
        db.clear();
        std::fill(zero_l.begin(), zero_l.end(), 0.0f);
        std::fill(zero_r.begin(), zero_r.end(), 0.0f);

        const float f120[1] = { 120.0f };
        const float f220[1] = { 220.0f };
        fill_chord(da.line(0).raw(), kSR * 2, f120, 1, 0.50f);
        da.finalize_loaded_wav(kSR * 2, false);
        da.set_engine_mode(CosmosDeck::EngineMode::Cosmos, true);
        da.set_feedback_norm(1.0f);
        da.set_blur_norm(0.0f);
        da.set_dry_wet_norm(1.0f);
        da.set_grit_on(false);
        da.set_pitch_norm(0.5f);
        da.set_reverse(false);
        core.set_coupling(CosmosCore::CouplingMode::Independent);
        core.set_crossfade(0.0f);

        // 18a. Excite high-Q LPF at 120 Hz, release Flux, silence deck, re-engage -> must be silent!
        da.set_flux_mode(CosmosDeck::FluxMode::Filter);
        da.set_flux_param1(0.08f); // ~120 Hz LPF
        da.set_flux_param2(0.90f); // Max Q
        da.set_flux_mix(1.0f);
        da.set_flux_on(true);
        for (size_t s = 0; s < kSR / 5; s += blk) core.process(in_ptrs, out_ptrs, blk);

        da.set_flux_on(false);
        for (size_t s = 0; s < kSR / 20; s += blk) core.process(in_ptrs, out_ptrs, blk); // let filt_gate hit 0 & reset

        da.clear();
        da.set_flux_on(true);
        float ghost_ring_peak = 0.0f;
        for (size_t s = 0; s < kSR / 10; s += blk) {
            core.process(in_ptrs, out_ptrs, blk);
            for (size_t i = 0; i < blk; ++i) {
                ghost_ring_peak = std::max(ghost_ring_peak, std::fabs(out_l[i]));
            }
        }

        // 18b. Rapid staged Filter cutoff sweeps at max Q stay finite & bounded
        fill_chord(da.line(0).raw(), kSR * 2, f220, 1, 0.45f);
        da.finalize_loaded_wav(kSR * 2, false);
        float filt_sweep_peak = 0.0f;
        for (size_t b = 0; b < 60; ++b) {
            da.set_flux_param1((b % 2 == 0) ? 0.02f : 0.92f);
            da.set_flux_param2(0.90f);
            core.process(in_ptrs, out_ptrs, blk);
            for (size_t i = 0; i < blk; ++i) {
                assert(std::isfinite(out_l[i]) && std::isfinite(out_r[i]));
                filt_sweep_peak = std::max(filt_sweep_peak, std::fabs(out_l[i]));
            }
        }
        da.set_flux_on(false);
        da.set_flux_mode(CosmosDeck::FluxMode::GiantHall);

        // 18c. Cosmos Reverse while Size CV moves every block (non-wrapping) must not abort 40 ms xfade
        da.clear();
        da.set_length_scale(CosmosDeck::LengthScale::Short);
        da.set_size_norm(0.80f);
        core.process(in_ptrs, out_ptrs, blk);
        fill_chord(da.line(0).raw(), da.line(0).length(), f220, 1, 0.40f);
        fill_chord(da.line(1).raw(), da.line(1).length(), f220, 1, 0.40f);
        for (size_t s = 0; s < kSR / 4; s += blk) core.process(in_ptrs, out_ptrs, blk);

        float prev_l = 0.0f, max_rev_size_step = 0.0f;
        bool first = true;
        for (size_t b = 0; b < 60; ++b) {
            if (b == 5) da.set_reverse(true);
            // Oscillate Size CV every block while Reverse 40 ms xfade is in progress
            da.set_size_mod(0.06f * std::sin(float(b) * 0.4f));
            core.process(in_ptrs, out_ptrs, blk);
            for (size_t i = 0; i < blk; ++i) {
                if (!first) max_rev_size_step = std::max(max_rev_size_step, std::fabs(out_l[i] - prev_l));
                prev_l = out_l[i];
                first = false;
            }
        }
        da.set_size_mod(0.0f);
        da.set_reverse(false);

        // 18d. Reel sub-window Reverse pressed ~150 samples from window boundary must not click on wrap
        da.clear();
        fill_chord(da.line(0).raw(), kSR * 2, f220, 1, 0.40f);
        da.finalize_loaded_wav(kSR * 2, false);
        da.set_engine_mode(CosmosDeck::EngineMode::Reel, true);
        da.set_reel_pos_norm(0.0f);
        da.set_reel_size_norm(0.25f); // Sub-window (~115 ms)
        da.set_reel_env_norm(0.0f);
        da.set_reel_playing(true, true);
        da.retrigger_reel();
        // Advance 2 blocks (192 samples = ~4 ms past window start), then immediately flip Reverse!
        for (size_t b = 0; b < 2; ++b) core.process(in_ptrs, out_ptrs, blk);

        float max_reel_edge_rev_step = 0.0f;
        first = true;
        for (size_t b = 0; b < 60; ++b) {
            if (b == 1) da.set_reverse(true);
            core.process(in_ptrs, out_ptrs, blk);
            for (size_t i = 0; i < blk; ++i) {
                if (!first) max_reel_edge_rev_step = std::max(max_reel_edge_rev_step, std::fabs(out_l[i] - prev_l));
                prev_l = out_l[i];
                first = false;
            }
        }
        da.set_reverse(false);

        std::printf("Round-8 regressions: FiltGhost=%.6f | FiltSweep_pk=%.3f | Rev+SizeCV_step=%.4f | ReelEdgeRev_step=%.4f\n",
                    ghost_ring_peak, filt_sweep_peak, max_rev_size_step, max_reel_edge_rev_step);
        assert(ghost_ring_peak < 0.001f);
        assert(filt_sweep_peak < 1.05f);
        assert(max_rev_size_step < 0.05f);
        assert(max_reel_edge_rev_step < 0.05f);
        std::printf("[PASS] All round-8 regressions verified clean.\n");
    }

    // 19. Round-9 regression suite:
    //     19a: Filter LPF <-> HPF noon crossing while Flux stays locked ON emits ZERO frozen ghost blast
    //     19b: Reel Mode fast Pos scrub (4x speed) + Reverse+PosCV stays click-free
    //     19c: Locked resonant Filter resets cleanly across SD WAV load (finalize_loaded_wav)
    {
        auto& da = core.deck(DeckRef::A);
        da.clear();
        std::fill(zero_l.begin(), zero_l.end(), 0.0f);
        std::fill(zero_r.begin(), zero_r.end(), 0.0f);

        const float f120[1] = { 120.0f };
        const float f220[1] = { 220.0f };
        fill_chord(da.line(0).raw(), kSR * 2, f120, 1, 0.50f);
        da.finalize_loaded_wav(kSR * 2, false);
        da.set_engine_mode(CosmosDeck::EngineMode::Cosmos, true);
        da.set_feedback_norm(1.0f);
        da.set_blur_norm(0.0f);
        da.set_dry_wet_norm(1.0f);
        da.set_grit_on(false);
        da.set_pitch_norm(0.5f);
        da.set_reverse(false);
        core.set_coupling(CosmosCore::CouplingMode::Independent);
        core.set_crossfade(0.0f);

        // 19a. Charge LPF at high Q with Flux locked ON -> sweep past 0.5 (HPF) -> silence loop -> sweep back < 0.5
        da.set_flux_mode(CosmosDeck::FluxMode::Filter);
        da.set_flux_param1(0.08f); // ~120 Hz LPF
        da.set_flux_param2(0.90f); // Max Q
        da.set_flux_mix(1.0f);
        da.set_flux_on(true);
        for (size_t s = 0; s < kSR / 5; s += blk) core.process(in_ptrs, out_ptrs, blk);

        da.set_flux_param1(0.65f); // Cross noon into HPF while Flux stays ON!
        for (size_t s = 0; s < kSR / 10; s += blk) core.process(in_ptrs, out_ptrs, blk);

        // Silence the loop without releasing Flux (e.g. feedback=0 decay)
        std::memset(da.line(0).raw(), 0, da.line(0).length() * sizeof(StereoFrame));
        std::memset(da.line(1).raw(), 0, da.line(1).length() * sizeof(StereoFrame));
        for (size_t s = 0; s < kSR / 5; s += blk) core.process(in_ptrs, out_ptrs, blk);

        // Sweep back below 0.5 into LPF while silent: must produce ZERO ghost burst!
        da.set_flux_param1(0.08f);
        float noon_ghost_peak = 0.0f;
        for (size_t s = 0; s < kSR / 10; s += blk) {
            core.process(in_ptrs, out_ptrs, blk);
            for (size_t i = 0; i < blk; ++i) {
                noon_ghost_peak = std::max(noon_ghost_peak, std::fabs(out_l[i]));
            }
        }

        // 19c. Locked resonant Filter across SD WAV load into a silent WAV must produce ZERO ghost burst
        fill_chord(da.line(0).raw(), kSR * 2, f120, 1, 0.50f);
        da.finalize_loaded_wav(kSR * 2, false);
        for (size_t s = 0; s < kSR / 5; s += blk) core.process(in_ptrs, out_ptrs, blk);
        da.set_load_muting(true);
        da.set_mute(true);
        for (size_t s = 0; s < (kSR * 6) / 1000; s += blk) core.process(in_ptrs, out_ptrs, blk);
        da.set_loading(true);
        std::memset(da.line(0).raw(), 0, kSR * sizeof(StereoFrame)); // Silent new WAV
        da.finalize_loaded_wav(kSR, false);
        float load_filt_ghost = 0.0f;
        for (size_t s = 0; s < kSR / 10; s += blk) {
            core.process(in_ptrs, out_ptrs, blk);
            for (size_t i = 0; i < blk; ++i) {
                load_filt_ghost = std::max(load_filt_ghost, std::fabs(out_l[i]));
            }
        }
        da.set_flux_on(false);
        da.set_flux_mode(CosmosDeck::FluxMode::GiantHall);

        // 19b. Reel Mode fast Pos scrub (advancing 4x faster than playhead) + Reverse+PosCV click-free
        da.clear();
        fill_chord(da.line(0).raw(), kSR * 4, f220, 1, 0.40f);
        da.finalize_loaded_wav(kSR * 4, false);
        da.set_engine_mode(CosmosDeck::EngineMode::Reel, true);
        da.set_reel_pos_norm(0.0f);
        da.set_reel_size_norm(0.50f);
        da.set_reel_env_norm(0.0f);
        da.set_reel_playing(true, true);
        for (size_t s = 0; s < kSR / 10; s += blk) core.process(in_ptrs, out_ptrs, blk);

        float prev_l = 0.0f, max_pos_scrub_step = 0.0f;
        bool first = true;
        for (size_t b = 0; b < 120; ++b) {
            // Advance Pos by +0.002/block (~384 frames/block = 4x playhead speed) + Reverse at b=50
            da.set_reel_pos_norm(0.002f * float(b));
            if (b == 50) da.set_reverse(true);
            core.process(in_ptrs, out_ptrs, blk);
            for (size_t i = 0; i < blk; ++i) {
                if (!first) max_pos_scrub_step = std::max(max_pos_scrub_step, std::fabs(out_l[i] - prev_l));
                prev_l = out_l[i];
                first = false;
            }
        }
        da.set_reverse(false);

        std::printf("Round-9 regressions: NoonGhost=%.6f | LoadFiltGhost=%.6f | FastPosScrub_step=%.4f\n",
                    noon_ghost_peak, load_filt_ghost, max_pos_scrub_step);
        assert(noon_ghost_peak < 0.001f);
        assert(load_filt_ghost < 0.001f);
        assert(max_pos_scrub_step < 0.05f);
        std::printf("[PASS] All round-9 regressions verified clean.\n");
    }

    // 20. Round-10 adversarial regressions:
    //     20a: Filter HPF -> LPF noon crossing (flat Q, max Q, and rapid noon jitter) is click-free
    //     20b: Reel Mode clear + double-Reverse -> return to Cosmos produces zero ghost DC thump or tape corruption
    //     20c: DriftingLine::seed_coprime_copy_from() Line 2 wraparound seam (l2-1 -> 0) is C1 click-free
    {
        auto& da = core.deck(DeckRef::A);
        da.clear();
        std::fill(zero_l.begin(), zero_l.end(), 0.0f);
        std::fill(zero_r.begin(), zero_r.end(), 0.0f);

        // 20a. Active Filter HPF -> LPF noon crossing on steady 200 Hz 0.8-amp sine (flat Q, high Q, and rapid jitter)
        const float f200[1] = { 200.0f };
        fill_chord(da.line(0).raw(), kSR * 2, f200, 1, 0.80f);
        da.finalize_loaded_wav(kSR * 2, false);
        da.set_engine_mode(CosmosDeck::EngineMode::Cosmos, true);
        da.set_feedback_norm(1.0f);
        da.set_blur_norm(0.0f);
        da.set_dry_wet_norm(1.0f);
        da.set_grit_on(false);
        da.set_pitch_norm(0.5f);
        da.set_reverse(false);
        core.set_coupling(CosmosCore::CouplingMode::Independent);
        core.set_crossfade(0.0f);

        da.set_flux_mode(CosmosDeck::FluxMode::Filter);
        da.set_flux_param1(0.501f); // HPF @ 20 Hz
        da.set_flux_param2(0.0f);   // Flat Q
        da.set_flux_mix(1.0f);
        da.set_flux_on(true);
        for (size_t s = 0; s < kSR / 10; s += blk) core.process(in_ptrs, out_ptrs, blk);

        float max_noon_flat_step = 0.0f;
        float prev_l = out_l[blk - 1];
        // Cross HPF -> LPF at flat Q
        da.set_flux_param1(0.499f);
        for (size_t s = 0; s < kSR / 20; s += blk) {
            core.process(in_ptrs, out_ptrs, blk);
            for (size_t i = 0; i < blk; ++i) {
                max_noon_flat_step = std::max(max_noon_flat_step, std::fabs(out_l[i] - prev_l));
                prev_l = out_l[i];
            }
        }

        // Now test max Q (0.9) HPF -> LPF crossing AND rapid jitter across 0.50
        da.set_flux_param1(0.502f);
        da.set_flux_param2(0.90f);
        for (size_t s = 0; s < kSR / 20; s += blk) core.process(in_ptrs, out_ptrs, blk);
        float max_noon_hiq_step = 0.0f;
        prev_l = out_l[blk - 1];
        for (size_t b = 0; b < 40; ++b) {
            // Alternate across noon every 2 ms (overlapping branch crossfades!)
            da.set_flux_param1((b % 2 == 0) ? 0.498f : 0.502f);
            core.process(in_ptrs, out_ptrs, blk);
            for (size_t i = 0; i < blk; ++i) {
                max_noon_hiq_step = std::max(max_noon_hiq_step, std::fabs(out_l[i] - prev_l));
                prev_l = out_l[i];
            }
        }
        da.set_flux_on(false);
        for (size_t s = 0; s < kSR / 100; s += blk) core.process(in_ptrs, out_ptrs, blk);
        da.set_flux_mode(CosmosDeck::FluxMode::GiantHall);

        // 20b. Stale DriftingLine residual while dormant in Reel Mode:
        //      Play loud Cosmos -> switch to Reel (>40ms) -> wipe tape -> toggle Rev twice -> return to Cosmos
        da.set_engine_mode(CosmosDeck::EngineMode::Cosmos, true);
        for (size_t s = 0; s < kSR / 10; s += blk) core.process(in_ptrs, out_ptrs, blk);
        da.set_engine_mode(CosmosDeck::EngineMode::Reel, false);
        for (size_t s = 0; s < kSR / 10; s += blk) core.process(in_ptrs, out_ptrs, blk);
        // Zero both lines as if cleared while in Reel Mode
        std::memset(da.line(0).raw(), 0, da.line(0).length() * sizeof(StereoFrame));
        std::memset(da.line(1).raw(), 0, da.line(1).length() * sizeof(StereoFrame));
        // Double-Reverse while Cosmos is dormant (previously latched +0.8 residual into _old_fb_res)
        da.set_reverse(true);
        core.process(in_ptrs, out_ptrs, blk);
        da.set_reverse(false);
        core.process(in_ptrs, out_ptrs, blk);
        // Switch back to Cosmos: output and buffer must remain completely silent!
        da.set_engine_mode(CosmosDeck::EngineMode::Cosmos, false);
        float dormant_ghost_peak = 0.0f;
        for (size_t s = 0; s < kSR / 10; s += blk) {
            core.process(in_ptrs, out_ptrs, blk);
            for (size_t i = 0; i < blk; ++i) {
                dormant_ghost_peak = std::max(dormant_ghost_peak, std::fabs(out_l[i]));
            }
        }
        float tape_corrupt_peak = 0.0f;
        for (size_t i = 0; i < da.line(0).length(); ++i) {
            tape_corrupt_peak = std::max(tape_corrupt_peak, std::fabs(da.line(0).raw()[i].l));
        }

        // 20c. Line 2 seed_coprime_copy_from wraparound seam check (l2 - 1 -> 0)
        const float f440[1] = { 440.0f };
        fill_chord(da.line(0).raw(), kSR * 2, f440, 1, 0.90f);
        da.finalize_loaded_wav(kSR * 2, false);
        const size_t l2 = da.line(1).length();
        const StereoFrame* b2 = da.line(1).raw();
        const float l2_seam_step = std::max(
            std::fabs(b2[0].l - b2[l2 - 1].l),
            std::fabs(b2[0].r - b2[l2 - 1].r));

        std::printf("Round-10 regressions: NoonFlat_step=%.4f | NoonHiQ_step=%.4f | DormantGhost=%.6f (tape=%.6f) | L2Seam_step=%.6f\n",
                    max_noon_flat_step, max_noon_hiq_step, dormant_ghost_peak, tape_corrupt_peak, l2_seam_step);
        assert(max_noon_flat_step < 0.04f);
        assert(max_noon_hiq_step < 0.06f);
        assert(dormant_ghost_peak < 0.0001f);
        assert(tape_corrupt_peak < 0.0001f);
        assert(l2_seam_step < 0.001f);
        std::printf("[PASS] All round-10 regressions verified clean.\n");
    }

    // 21. Round-11 adversarial regressions:
    //     21a: Resonant Filter (Q=8.23, 1 kHz 0.8-amp sine) overlapping LPF<->HPF flip (0.242->0.870->0.242) has no polarity-inversion click
    //     21b: DriftingLine::set_length() with Glow=1.0 shimmer near wrap boundary (fwd shrink & rev grow/shrink) stays click-free
    //     21c: Saturated +/-1.25 tape overlapping reverse crossfade has zero +/-2.0 clamp truncation click
    {
        auto& da = core.deck(DeckRef::A);
        da.clear();
        std::fill(zero_l.begin(), zero_l.end(), 0.0f);
        std::fill(zero_r.begin(), zero_r.end(), 0.0f);

        // 21a. Resonant Filter overlapping noon flip (LPF @ 1 kHz -> HPF @ 1 kHz -> LPF @ 1 kHz 2 ms apart)
        const float f1k[1] = { 1000.0f };
        fill_chord(da.line(0).raw(), kSR * 2, f1k, 1, 0.80f);
        da.finalize_loaded_wav(kSR * 2, false);
        da.set_engine_mode(CosmosDeck::EngineMode::Cosmos, true);
        da.set_feedback_norm(1.0f);
        da.set_blur_norm(0.0f);
        da.set_dry_wet_norm(1.0f);
        da.set_grit_on(false);
        da.set_pitch_norm(0.5f);
        da.set_reverse(false);
        core.set_coupling(CosmosCore::CouplingMode::Independent);
        core.set_crossfade(0.0f);

        da.set_flux_mode(CosmosDeck::FluxMode::Filter);
        da.set_flux_param1(0.242f); // LPF @ ~1 kHz
        da.set_flux_param2(0.90f);  // Max Q (~8.23)
        da.set_flux_mix(1.0f);
        da.set_flux_on(true);
        for (size_t s = 0; s < kSR / 20; s += blk) core.process(in_ptrs, out_ptrs, blk);

        // First jump across noon to HPF @ ~1 kHz (1 block = 96 samples = 2 ms)
        da.set_flux_param1(0.870f);
        core.process(in_ptrs, out_ptrs, blk);
        const float pre_overlap_l = out_l[blk - 1];

        // Second overlapping jump back to LPF @ ~1 kHz right at mid-crossfade
        da.set_flux_param1(0.242f);
        core.process(in_ptrs, out_ptrs, blk);
        const float overlap_first_step = std::fabs(out_l[0] - pre_overlap_l);

        da.set_flux_on(false);
        for (size_t s = 0; s < kSR / 100; s += blk) core.process(in_ptrs, out_ptrs, blk);
        da.set_flux_mode(CosmosDeck::FluxMode::GiantHall);

        // 21b. DriftingLine::set_length() shimmer-boundary click test (Glow = 1.0, both fwd shrink and rev grow)
        DriftingLine& line0 = da.line(0);
        line0.clear();
        const size_t len_init = 200000;
        line0.set_length(len_init, true);
        for (size_t i = 0; i < len_init; ++i) {
            // Put distinct non-zero DC/low-freq regions around 0..1000 vs 100000..101000 vs 199000..200000
            const float v = (i < 50000) ? 0.60f : ((i < 150000) ? -0.60f : 0.40f);
            line0.raw()[i] = { v, v };
        }
        // Forward: position at 99900, shimmer offset = 200 (reads at 100100), shrink to 100000 -> shimmer wraps to 100
        line0.sync_pos_norm(99900.0f / float(len_init));
        StereoFrame fb0, sh0, fb1, sh1;
        line0.read_pair(200.0f, fb0, sh0);
        line0.set_length(100000, false);
        line0.read_pair(200.0f, fb1, sh1);
        const float fwd_shimmer_step = std::fabs(sh1.l - sh0.l);

        // Reverse: position at 100, shimmer offset = 200 (reads at 99900), grow to 180000 -> shimmer wraps to 179900
        line0.set_reverse(true, true);
        line0.sync_pos_norm(100.0f / 100000.0f);
        line0.read_pair(200.0f, fb0, sh0);
        line0.set_length(180000, false);
        line0.read_pair(200.0f, fb1, sh1);
        const float rev_shimmer_step = std::fabs(sh1.l - sh0.l);

        // 21c. Saturated +/-1.25 tape overlapping reverse crossfade (tests residual > 2.0)
        line0.clear();
        line0.set_length(48000, true);
        for (size_t i = 0; i < 48000; ++i) {
            const float v = (i < 24000) ? 1.25f : -1.25f;
            line0.raw()[i] = { v, v };
        }
        line0.sync_pos_norm(23999.0f / 48000.0f);
        line0.read_pair(0.0f, fb0, sh0); // +1.25
        line0.set_reverse(true, false);  // Start xfade
        // Step past boundary into -1.25 region and immediately reverse again mid-xfade
        line0.sync_pos_norm(24010.0f / 48000.0f);
        // Re-arm first xfade cleanly from +1.25, step 2 samples into -1.25, then overlap reverse
        line0.clear();
        line0.set_length(48000, true);
        for (size_t i = 0; i < 48000; ++i) {
            const float v = (i < 24000) ? 1.25f : -1.25f;
            line0.raw()[i] = { v, v };
        }
        line0.set_reverse(false, true);
        line0.sync_pos_norm(23999.0f / 48000.0f);
        line0.read_pair(0.0f, fb0, sh0);
        line0.set_reverse(true, false);
        line0.advance_and_write({ 0.0f, 0.0f }, { 0.0f, 0.0f }, 0.0f, 1.0f, 1.0f, false, true);
        // Now flip to a negative buffer value and trigger overlapping xfade
        line0.raw()[23998] = { -1.25f, -1.25f };
        line0.read_pair(0.0f, fb0, sh0); // Blended near +1.25
        line0.set_reverse(false, false); // Overlapping xfade where _last_fb_out - old_fb0 ~ +2.50!
        line0.read_pair(0.0f, fb1, sh1);
        const float sat_overlap_step = std::fabs(fb1.l - fb0.l);

        std::printf("Round-11 regressions: ResOverlap_step=%.4f | ShimmerShrink_step=%.6f | ShimmerRevGrow_step=%.6f | SatOverlap_step=%.6f\n",
                    overlap_first_step, fwd_shimmer_step, rev_shimmer_step, sat_overlap_step);
        assert(overlap_first_step < 0.25f); // 1 kHz @ 0.8 amp natural peak slope ~0.105 (previously 1.8785!)
        assert(fwd_shimmer_step < 0.001f);
        assert(rev_shimmer_step < 0.001f);
        assert(sat_overlap_step < 0.001f);
        std::printf("[PASS] All round-11 regressions verified clean.\n");
    }

    // 22. Round-12 adversarial regressions:
    //     22a: Reverse-mode recording & playback with fractional phase (0.90 / 0.95) in DriftingLine & ReelEngine
    //          must have zero 1-sample read-after-write IIR runaway or 1-pass lowpassing
    //     22b: Crossing Filter noon while Flux is OFF must NOT arm a 4 ms stale HPF ghost burst on re-engage
    {
        auto& da = core.deck(DeckRef::A);
        da.clear();
        std::fill(zero_l.begin(), zero_l.end(), 0.0f);
        std::fill(zero_r.begin(), zero_r.end(), 0.0f);

        // 22a-1: DriftingLine Reverse recording at _pos_frac = 0.90 (previously ~10x IIR runaway -> 1.25 clip!)
        DriftingLine& line0 = da.line(0);
        line0.clear();
        const size_t rlen = kSR; // 1.0 s
        line0.set_length(rlen, true);
        line0.set_reverse(true, true);
        line0.sync_pos_norm((24000.0f + 0.90f) / float(rlen));
        float rev_rec_peak_cos = 0.0f;
        for (size_t i = 0; i < 4096; ++i) {
            const float s = 0.30f * std::sin(kTwoPi * 200.0f * float(i) / float(kSR));
            StereoFrame fb0, sh0;
            line0.read_pair(0.0f, fb0, sh0);
            line0.advance_and_write(fb0, { s, s }, 1.0f, 1.0f, 1.0f, false, false);
        }
        for (size_t i = 0; i < rlen; ++i) {
            rev_rec_peak_cos = std::max(rev_rec_peak_cos, std::fabs(line0.raw()[i].l));
        }

        // 22a-2: DriftingLine Reverse 1-pass playback of 4 kHz sine at _pos_frac = 0.95 (previously crushed to ~0.04!)
        line0.clear();
        line0.set_length(rlen, true);
        const float f4k[1] = { 4000.0f };
        fill_chord(line0.raw(), rlen, f4k, 1, 0.50f);
        line0.set_reverse(true, true);
        line0.sync_pos_norm((24000.0f + 0.95f) / float(rlen));
        float rev_hf_peak = 0.0f;
        for (size_t i = 0; i < 4096; ++i) {
            StereoFrame fb0, sh0;
            line0.read_pair(0.0f, fb0, sh0);
            line0.advance_and_write(fb0, { 0.0f, 0.0f }, 0.0f, 1.0f, 1.0f, false, false);
            if (i > 2048) rev_hf_peak = std::max(rev_hf_peak, std::fabs(fb0.l));
        }

        // 22a-3: ReelEngine Reverse recording at 0.75x (fractional phase on every sample!) — zero IIR runaway
        da.clear();
        da.set_engine_mode(CosmosDeck::EngineMode::Reel, true);
        da.set_feedback_norm(1.0f);
        da.set_dry_wet_norm(1.0f);
        da.set_reel_pos_norm(0.0f);
        da.set_reel_size_norm(1.0f);
        da.set_reel_env_norm(0.0f);
        da.set_reel_playing(true, true);
        da.set_reel_recording(true, true);
        da.set_reverse(true);
        da.set_pitch_norm(0.40f); // ~0.76x varispeed so _rel_frac sweeps [0,1)
        std::vector<float> rec_l(blk), rec_r(blk);
        const float* rec_ptrs[2] = { rec_l.data(), rec_r.data() };
        size_t sidx = 0;
        for (size_t b = 0; b < 60; ++b) {
            for (size_t i = 0; i < blk; ++i, ++sidx) {
                const float v = 0.30f * std::sin(kTwoPi * 200.0f * float(sidx) / float(kSR));
                rec_l[i] = v;
                rec_r[i] = v;
            }
            core.process(rec_ptrs, out_ptrs, blk);
        }
        float rev_rec_peak_reel = 0.0f;
        for (size_t i = 0; i < da.line(0).length(); ++i) {
            rev_rec_peak_reel = std::max(rev_rec_peak_reel, std::fabs(da.line(0).raw()[i].l));
        }
        da.set_reel_recording(false, true);
        da.set_reverse(false);
        da.set_pitch_norm(0.5f);

        // 22b. Idle Filter noon crossing while Flux is OFF must NOT emit a 4 ms 3.5 kHz HPF ghost burst on re-engage
        da.clear();
        const float f3500[1] = { 3500.0f };
        fill_chord(da.line(0).raw(), kSR * 2, f3500, 1, 0.70f);
        da.finalize_loaded_wav(kSR * 2, false);
        da.set_engine_mode(CosmosDeck::EngineMode::Cosmos, true);
        da.set_feedback_norm(1.0f);
        da.set_blur_norm(0.0f);
        da.set_dry_wet_norm(1.0f);
        da.set_grit_on(false);
        core.set_coupling(CosmosCore::CouplingMode::Independent);
        core.set_crossfade(0.0f);

        // Arm Filter in 3.5 kHz Q=10 HPF, then turn Flux OFF
        da.set_flux_mode(CosmosDeck::FluxMode::Filter);
        da.set_flux_param1(0.95f); // ~3.5 kHz HPF
        da.set_flux_param2(0.90f); // Max Q
        da.set_flux_mix(1.0f);
        da.set_flux_on(true);
        for (size_t s = 0; s < kSR / 20; s += blk) core.process(in_ptrs, out_ptrs, blk);
        da.set_flux_on(false);
        for (size_t s = 0; s < kSR / 50; s += blk) core.process(in_ptrs, out_ptrs, blk); // Fully idle

        // Cross noon while Flux is OFF to 75 Hz LPF (which heavily attenuates 3.5 kHz!)
        da.set_flux_param1(0.05f);
        core.process(in_ptrs, out_ptrs, blk);

        // Re-engage Flux and measure output after the 4 ms SoftSwitch attack finishes (samples 192..288)
        // Wait: during samples 0..191, dry (1 - filt_gate) is fading out while wet * filt_gate fades in.
        // Verify directly on Filter::process() via wet peak: even at sample 96 (filt_gate ~ 0.5),
        // an un-reset 3.5 kHz Q=10 HPF would boost output ABOVE 0.70 (up to ~0.95 SoftLimit),
        // whereas a clean 75 Hz LPF keeps the peak strictly <= dry amplitude (~0.70) and decays to < 0.02!
        da.set_flux_on(true);
        float idle_reengage_peak = 0.0f;
        float post_attack_peak = 0.0f;
        for (size_t b = 0; b < 6; ++b) {
            core.process(in_ptrs, out_ptrs, blk);
            for (size_t i = 0; i < blk; ++i) {
                const size_t n = b * blk + i;
                if (n < 192) idle_reengage_peak = std::max(idle_reengage_peak, std::fabs(out_l[i]));
                else         post_attack_peak = std::max(post_attack_peak, std::fabs(out_l[i]));
            }
        }
        da.set_flux_on(false);
        for (size_t s = 0; s < kSR / 100; s += blk) core.process(in_ptrs, out_ptrs, blk);
        da.set_flux_mode(CosmosDeck::FluxMode::GiantHall);

        std::printf("Round-12 regressions: RevRecCos_pk=%.3f | RevHF_pk=%.3f | RevRecReel_pk=%.3f | IdleFiltPeak=%.3f (post=%.4f)\n",
                    rev_rec_peak_cos, rev_hf_peak, rev_rec_peak_reel, idle_reengage_peak, post_attack_peak);
        assert(rev_rec_peak_cos > 0.25f && rev_rec_peak_cos < 0.40f);
        assert(rev_hf_peak > 0.42f);
        assert(rev_rec_peak_reel > 0.22f && rev_rec_peak_reel < 0.40f);
        assert(idle_reengage_peak < 0.72f && post_attack_peak < 0.02f);
        std::printf("[PASS] All round-12 regressions verified clean.\n");
    }

    // 23. Round-13 adversarial regressions:
    //     Forward <-> Reverse switches with active write-behind (fb = 0.0 -> overwrites tape to 0)
    //     at both 1.0x and 0.25x fractional phase must NEVER overwrite the outgoing crossfade tap
    //     (previously caused a 1-to-7 sample -0.75/+0.75 full-scale crater at w_old ~ 1.0!)
    {
        auto& da = core.deck(DeckRef::A);
        DriftingLine& line0 = da.line(0);
        const size_t tlen = kSR;

        auto test_line_rev_switch = [&](const bool start_rev, const float speed, const float start_pos) -> float {
            line0.clear();
            line0.set_length(tlen, true);
            for (size_t i = 0; i < tlen; ++i) line0.raw()[i] = { 0.75f, 0.75f };
            line0.set_reverse(start_rev, true);
            line0.set_speed(speed);
            line0.sync_pos_norm(start_pos / float(tlen));

            StereoFrame fb0, sh0;
            line0.read_pair(0.0f, fb0, sh0);
            float prev = sh0.l;
            line0.advance_and_write({ 0.0f, 0.0f }, { 0.0f, 0.0f }, 0.0f, 1.0f, 1.0f, false, false);

            // Toggle direction with fb = 0.0 (worst-case overwrite to 0.0)
            line0.set_reverse(!start_rev, false);
            float max_step = 0.0f;
            for (int k = 0; k < 64; ++k) {
                line0.read_pair(0.0f, fb0, sh0);
                max_step = std::max(max_step, std::fabs(sh0.l - prev));
                prev = sh0.l;
                line0.advance_and_write({ 0.0f, 0.0f }, { 0.0f, 0.0f }, 0.0f, 1.0f, 1.0f, false, false);
            }
            return max_step;
        };

        const float cos_f2r_1x  = test_line_rev_switch(false, 1.0f, 24000.0f);
        const float cos_f2r_qtr = test_line_rev_switch(false, 0.25f, 24000.10f);
        const float cos_r2f_1x  = test_line_rev_switch(true,  1.0f, 24000.75f);
        const float cos_r2f_qtr = test_line_rev_switch(true,  0.25f, 24000.80f);

        // Same check in ReelEngine (fb_gain = 0.0, both Fwd->Rev 1.0x and Rev->Fwd 0.25x)
        auto test_reel_rev_switch = [&](const bool start_rev, const float speed) -> float {
            da.clear();
            da.set_engine_mode(CosmosDeck::EngineMode::Reel, true);
            line0.set_length(tlen, true);
            for (size_t i = 0; i < tlen; ++i) line0.raw()[i] = { 0.75f, 0.75f };
            da.reel().sync_from_line();
            da.reel().set_pos_norm(0.25f);
            da.reel().set_size_norm(0.50f);
            da.reel().set_env_norm(0.0f);
            da.reel().set_speed(speed);
            da.reel().set_playing(true, true);
            da.reel().set_reverse(start_rev);
            da.reel().apply_pending();
            // Advance a few samples so playhead has non-zero fractional phase (when speed=0.25) and settles
            StereoFrame prev_s { 0.75f, 0.75f };
            for (int k = 0; k < 256; ++k) {
                prev_s = da.reel().process({ 0.0f, 0.0f }, 1.0f, 1.0f, false, false, 0.0f);
            }
            da.reel().set_reverse(!start_rev);
            da.reel().apply_pending();
            float max_step = 0.0f;
            for (int k = 0; k < 64; ++k) {
                const StereoFrame cur = da.reel().process({ 0.0f, 0.0f }, 0.0f, 1.0f, false, false, 0.0f);
                max_step = std::max(max_step, std::fabs(cur.l - prev_s.l));
                prev_s = cur;
            }
            return max_step;
        };

        const float reel_f2r_1x  = test_reel_rev_switch(false, 1.0f);
        const float reel_r2f_qtr = test_reel_rev_switch(true,  0.25f);

        std::printf("Round-13 regressions: Cos(F->R 1x=%.6f 0.25x=%.6f | R->F 1x=%.6f 0.25x=%.6f) | Reel(F->R 1x=%.6f R->F 0.25x=%.6f)\n",
                    cos_f2r_1x, cos_f2r_qtr, cos_r2f_1x, cos_r2f_qtr, reel_f2r_1x, reel_r2f_qtr);
        assert(cos_f2r_1x < 0.005f);
        assert(cos_f2r_qtr < 0.005f);
        assert(cos_r2f_1x < 0.005f);
        assert(cos_r2f_qtr < 0.005f);
        assert(reel_f2r_1x < 0.01f);
        assert(reel_r2f_qtr < 0.01f);
        std::printf("[PASS] All round-13 regressions verified clean.\n");
    }

    // 24. Round-14 adversarial regressions (all write-behind vs outgoing-tap collision modes eliminated by SRAM snapshots):
    //     24a: Reel Pos sweep +1 sample past playhead with fb=0 (previously 0.75 click at k=1)
    //     24b: Reel Seq retrigger 1 sample before wrap with fb=0 (previously 0.75 click at k=1)
    //     24c: Reel near-full sub-window wrap (tape=4800, size=0.994, gap=27) with fb=0 (previously 0.73 click at k=27)
    //     24d: Reel min sub-window (1920) Reverse at 3.0x speed with fb=0 (previously 0.694 head-on collision)
    //     24e: DriftingLine short loop (4800) Reverse at 3.0x speed with fb=0 (previously 0.467 head-on collision)
    //     24f: DriftingLine wrapping Size shrink (100000 -> 99990, pos=99995) with fb=0 (previously 0.75 click at k=10)
    {
        auto& da = core.deck(DeckRef::A);
        DriftingLine& line0 = da.line(0);

        // 24a. Reel Pos sweep +1 sample past playhead with fb=0
        da.clear();
        da.set_engine_mode(CosmosDeck::EngineMode::Reel, true);
        line0.set_length(48000, true);
        for (size_t i = 0; i < 48000; ++i) line0.raw()[i] = { 0.75f, 0.75f };
        da.reel().sync_from_line();
        da.reel().set_pos_norm(0.0f);
        da.reel().set_size_norm(0.50f);
        da.reel().set_env_norm(0.0f);
        da.reel().set_speed(1.0f);
        da.reel().set_playing(true, true);
        da.reel().set_reverse(false);
        da.reel().apply_pending();
        StereoFrame prev_s { 0.75f, 0.75f };
        for (int k = 0; k < 1000; ++k) prev_s = da.reel().process({ 0.0f, 0.0f }, 1.0f, 1.0f, false, false, 0.0f);
        // Move Pos to 1001/48000 (1 sample past playhead!)
        da.reel().set_pos_norm(1001.0f / 48000.0f);
        da.reel().apply_pending();
        float pos1_step = 0.0f;
        for (int k = 0; k < 300; ++k) {
            const StereoFrame cur = da.reel().process({ 0.0f, 0.0f }, 0.0f, 1.0f, false, false, 0.0f);
            pos1_step = std::max(pos1_step, std::fabs(cur.l - prev_s.l));
            prev_s = cur;
        }

        // 24b. Reel Seq retrigger 1 sample before wrap with fb=0
        da.clear();
        da.set_engine_mode(CosmosDeck::EngineMode::Reel, true);
        line0.set_length(48000, true);
        for (size_t i = 0; i < 48000; ++i) line0.raw()[i] = { 0.75f, 0.75f };
        da.reel().sync_from_line();
        da.reel().set_pos_norm(0.0f);
        da.reel().set_size_norm(1.0f);
        da.reel().set_env_norm(0.0f);
        da.reel().set_speed(1.0f);
        da.reel().set_playing(true, true);
        da.reel().apply_pending();
        for (int k = 0; k < 47999; ++k) prev_s = da.reel().process({ 0.0f, 0.0f }, 1.0f, 1.0f, false, false, 0.0f);
        da.reel().retrigger();
        da.reel().apply_pending();
        float retrig_wrap_step = 0.0f;
        for (int k = 0; k < 300; ++k) {
            const StereoFrame cur = da.reel().process({ 0.0f, 0.0f }, 0.0f, 1.0f, false, false, 0.0f);
            retrig_wrap_step = std::max(retrig_wrap_step, std::fabs(cur.l - prev_s.l));
            prev_s = cur;
        }

        // 24c. Reel near-full sub-window wrap (tape=4800, size=0.994, gap=27) with fb=0
        da.clear();
        da.set_engine_mode(CosmosDeck::EngineMode::Reel, true);
        line0.set_length(4800, true);
        for (size_t i = 0; i < 4800; ++i) line0.raw()[i] = { 0.75f, 0.75f };
        da.reel().sync_from_line();
        da.reel().set_pos_norm(0.0f);
        da.reel().set_size_norm(0.994f);
        da.reel().set_env_norm(0.0f);
        da.reel().set_speed(1.0f);
        da.reel().set_playing(true, true);
        da.reel().apply_pending();
        for (int k = 0; k < 4760; ++k) prev_s = da.reel().process({ 0.0f, 0.0f }, 1.0f, 1.0f, false, false, 0.0f);
        float near_full_step = 0.0f;
        for (int k = 0; k < 300; ++k) {
            const StereoFrame cur = da.reel().process({ 0.0f, 0.0f }, 0.0f, 1.0f, false, false, 0.0f);
            near_full_step = std::max(near_full_step, std::fabs(cur.l - prev_s.l));
            prev_s = cur;
        }

        // 24d. Reel min sub-window (1920) Reverse at 3.0x speed with fb=0
        da.clear();
        da.set_engine_mode(CosmosDeck::EngineMode::Reel, true);
        line0.set_length(48000, true);
        for (size_t i = 0; i < 48000; ++i) line0.raw()[i] = { 0.75f, 0.75f };
        da.reel().sync_from_line();
        da.reel().set_pos_norm(0.0f);
        da.reel().set_size_norm(0.0f); // 1920-sample minimum sub-window
        da.reel().set_env_norm(0.0f);
        da.reel().set_speed(3.0f);
        da.reel().set_playing(true, true);
        da.reel().set_reverse(false);
        da.reel().apply_pending();
        prev_s = da.reel().process({ 0.0f, 0.0f }, 1.0f, 1.0f, false, false, 0.0f);
        da.reel().set_reverse(true);
        da.reel().apply_pending();
        float min_win_3x_step = 0.0f;
        for (int k = 0; k < 300; ++k) {
            const StereoFrame cur = da.reel().process({ 0.0f, 0.0f }, 0.0f, 1.0f, false, false, 0.0f);
            min_win_3x_step = std::max(min_win_3x_step, std::fabs(cur.l - prev_s.l));
            prev_s = cur;
        }

        // 24e. DriftingLine short loop (4800) Reverse at 3.0x speed with fb=0
        line0.clear();
        line0.set_length(4800, true);
        for (size_t i = 0; i < 4800; ++i) line0.raw()[i] = { 0.75f, 0.75f };
        line0.set_reverse(false, true);
        line0.set_speed(3.0f);
        line0.sync_pos_norm(0.5f);
        StereoFrame fb0, sh0;
        line0.read_pair(0.0f, fb0, sh0);
        float prev = sh0.l;
        line0.advance_and_write({ 0.0f, 0.0f }, { 0.0f, 0.0f }, 0.0f, 1.0f, 1.0f, false, false);
        line0.set_reverse(true, false);
        float short_3x_step = 0.0f;
        for (int k = 0; k < 300; ++k) {
            line0.read_pair(0.0f, fb0, sh0);
            short_3x_step = std::max(short_3x_step, std::fabs(sh0.l - prev));
            prev = sh0.l;
            line0.advance_and_write({ 0.0f, 0.0f }, { 0.0f, 0.0f }, 0.0f, 1.0f, 1.0f, false, false);
        }

        // 24f. DriftingLine wrapping Size shrink (100000 -> 99990, pos=99995, delta_len=10) with fb=0
        line0.clear();
        line0.set_length(100000, true);
        for (size_t i = 0; i < 100000; ++i) line0.raw()[i] = { 0.75f, 0.75f };
        line0.set_reverse(false, true);
        line0.set_speed(1.0f);
        line0.sync_pos_norm(99995.0f / 100000.0f);
        line0.read_pair(0.0f, fb0, sh0);
        prev = sh0.l;
        line0.set_length(99990, false);
        float shrink10_step = 0.0f;
        for (int k = 0; k < 300; ++k) {
            line0.read_pair(0.0f, fb0, sh0);
            shrink10_step = std::max(shrink10_step, std::fabs(sh0.l - prev));
            prev = sh0.l;
            line0.advance_and_write({ 0.0f, 0.0f }, { 0.0f, 0.0f }, 0.0f, 1.0f, 1.0f, false, false);
        }

        std::printf("Round-14 regressions: Pos+1=%.6f | RetrigWrap=%.6f | NearFull=%.6f | MinWin3x=%.6f | Short3x=%.6f | Shrink10=%.6f\n",
                    pos1_step, retrig_wrap_step, near_full_step, min_win_3x_step, short_3x_step, shrink10_step);
        assert(pos1_step < 0.005f);
        assert(retrig_wrap_step < 0.005f);
        assert(near_full_step < 0.005f);
        assert(min_win_3x_step < 0.005f);
        assert(short_3x_step < 0.005f);
        assert(shrink10_step < 0.005f);
        std::printf("[PASS] All round-14 regressions verified clean.\n");
    }

    // 25. BBD Stereo Chorus (3rd shared Flux mode across Cosmos, Reel, and Smear):
    //     - Stereo L/R decorrelation on mono input
    //     - Click-free live 3-way Flux cycling (GiantHall -> Filter -> BbdChorus -> GiantHall)
    //     - Zero stale ghost audio after Flux release (idle reset) and across SD WAV load
    {
        auto& da = core.deck(DeckRef::A);
        da.clear();
        core.set_coupling(CosmosCore::CouplingMode::Independent);
        core.set_crossfade(0.0f);

        const float f220[1] = { 220.0f };
        fill_chord(da.line(0).raw(), kSR * 2, f220, 1, 0.45f);
        // Make input strictly mono so stereo spread is 100% attributable to BbdChorus
        for (size_t i = 0; i < kSR * 2; ++i) {
            const float m = 0.5f * (da.line(0).raw()[i].l + da.line(0).raw()[i].r);
            da.line(0).raw()[i] = { m, m };
        }
        da.finalize_loaded_wav(kSR * 2, false);
        da.set_engine_mode(CosmosDeck::EngineMode::Cosmos, true);
        da.set_feedback_norm(1.0f);
        da.set_blur_norm(0.0f);
        da.set_dry_wet_norm(1.0f);
        da.set_drift_depth_norm(0.0f);
        da.set_grit_on(false);
        da.set_pitch_norm(0.5f);
        da.set_reverse(false);

        da.set_flux_mode(CosmosDeck::FluxMode::BbdChorus);
        da.set_flux_param1(0.55f); // Moderate lush LFO rate
        da.set_flux_param2(0.75f); // Deep warm BBD modulation
        da.set_flux_mix(0.65f);
        da.set_flux_on(true);

        double diff_sq = 0.0;
        float max_peak = 0.0f;
        for (size_t s = 0; s < kSR / 2; s += blk) {
            core.process(in_ptrs, out_ptrs, blk);
            for (size_t i = 0; i < blk; ++i) {
                assert(std::isfinite(out_l[i]) && std::isfinite(out_r[i]));
                max_peak = std::max(max_peak, std::max(std::fabs(out_l[i]), std::fabs(out_r[i])));
                if (s >= kSR / 10) {
                    const double d = double(out_l[i]) - double(out_r[i]);
                    diff_sq += d * d;
                }
            }
        }
        const float stereo_diff_rms = static_cast<float>(std::sqrt(diff_sq / double((kSR / 2) - (kSR / 10))));

        // Idle reset ghost check: turn Flux OFF while in BbdChorus, wipe tape to silence, re-engage -> must stay silent!
        da.set_flux_on(false);
        for (size_t s = 0; s < kSR / 50; s += blk) core.process(in_ptrs, out_ptrs, blk);
        std::memset(da.line(0).raw(), 0, da.line(0).length() * sizeof(StereoFrame));
        std::memset(da.line(1).raw(), 0, da.line(1).length() * sizeof(StereoFrame));
        da.set_flux_on(true);
        float ghost_peak = 0.0f;
        for (size_t s = 0; s < kSR / 20; s += blk) {
            core.process(in_ptrs, out_ptrs, blk);
            for (size_t i = 0; i < blk; ++i) {
                ghost_peak = std::max(ghost_peak, std::max(std::fabs(out_l[i]), std::fabs(out_r[i])));
            }
        }

        // Re-seed mono tone and verify click-free live 3-way Flux cycling while Flux stays ON
        // (BbdChorus -> GiantHall -> Filter -> BbdChorus)
        fill_chord(da.line(0).raw(), kSR * 2, f220, 1, 0.45f);
        for (size_t i = 0; i < kSR * 2; ++i) {
            const float m = 0.5f * (da.line(0).raw()[i].l + da.line(0).raw()[i].r);
            da.line(0).raw()[i] = { m, m };
        }
        da.finalize_loaded_wav(kSR * 2, false);
        for (size_t s = 0; s < kSR / 20; s += blk) core.process(in_ptrs, out_ptrs, blk);

        float max_flux_step = 0.0f;
        float prev_l = out_l[blk - 1];
        for (int cyc = 0; cyc < 3; ++cyc) {
            da.switch_flux_mode();
            for (size_t s = 0; s < kSR / 25; s += blk) {
                core.process(in_ptrs, out_ptrs, blk);
                for (size_t i = 0; i < blk; ++i) {
                    max_flux_step = std::max(max_flux_step, std::fabs(out_l[i] - prev_l));
                    prev_l = out_l[i];
                }
            }
        }
        assert(da.flux_mode() == CosmosDeck::FluxMode::BbdChorus);
        da.set_flux_on(false);
        for (size_t s = 0; s < kSR / 100; s += blk) core.process(in_ptrs, out_ptrs, blk);
        da.set_flux_mode(CosmosDeck::FluxMode::GiantHall);

        std::printf("BBD Chorus: stereo_diff_rms=%.4f | peak=%.3f | 3way_flux_step=%.4f | idle_ghost=%.6f\n",
                    stereo_diff_rms, max_peak, max_flux_step, ghost_peak);
        assert(stereo_diff_rms > 0.03f);
        assert(max_peak < 1.01f);
        assert(max_flux_step < 0.04f);
        assert(ghost_peak < 0.0005f);
        std::printf("[PASS] BBD Stereo Chorus verified across 3-way Flux cycling & idle reset.\n");
    }

    // 26. Smear Reverb Mode (SmearEngine):
    //     - 12s 100%-FB unitary stability (strictly finite & bounded)
    //     - Transient 25 ms burst smears into continuous >3 s stereo-decorrelated cloud
    //     - Alt+Pitch damping noticeably darkens HF vs bright glass
    //     - Option A varispeed (0.5x & 2.0x) + live Reverse & Size shrink sweeps stay click-free (even at fb=0)
    {
        auto& da = core.deck(DeckRef::A);
        da.clear();
        core.set_coupling(CosmosCore::CouplingMode::Independent);
        core.set_crossfade(0.0f);

        da.set_engine_mode(CosmosDeck::EngineMode::Smear, true);
        da.set_length_scale(CosmosDeck::LengthScale::Medium);
        da.set_size_norm(0.50f);
        da.set_blur_norm(0.85f);
        da.set_feedback_norm(1.0f);
        da.set_dry_wet_norm(1.0f);
        da.set_pitch_norm(0.50f);
        da.set_smear_damping_norm(0.95f); // Bright glass
        da.set_drift_rate_norm(0.35f);
        da.set_drift_depth_norm(0.45f);
        da.set_grit_on(false);
        da.set_reverse(false);
        da.set_record(true);

        // Feed a short 30 ms bright chord burst into Smear, then disarm recording
        std::vector<float> burst_l(blk), burst_r(blk);
        const float* burst_ptrs[2] = { burst_l.data(), burst_r.data() };
        const float bfreqs[4] = { 261.63f, 392.0f, 523.25f, 3520.0f };
        size_t sidx = 0;
        const size_t burst_samps = (kSR * 30) / 1000;
        for (size_t s = 0; s < burst_samps; s += blk) {
            for (size_t i = 0; i < blk; ++i, ++sidx) {
                const float win = 0.5f - 0.5f * std::cos(kTwoPi * float(sidx) / float(burst_samps));
                float v = 0.0f;
                for (float f : bfreqs) v += std::sin(kTwoPi * f * float(sidx) / float(kSR));
                v *= 0.18f * win;
                burst_l[i] = v;
                burst_r[i] = v;
            }
            core.process(burst_ptrs, out_ptrs, blk);
        }
        da.set_record(false);

        // Measure smeared cloud energy & stereo decorrelation at t = 2.0..3.0 s (long after 30 ms burst ended!)
        double bright_hf_sq = 0.0;
        double cloud_rms_sq = 0.0;
        double cloud_lr_diff_sq = 0.0;
        float prev_bright = 0.0f;
        float stab_peak = 0.0f;
        for (size_t s = 0; s < kSR * 12; s += blk) {
            core.process(in_ptrs, out_ptrs, blk);
            for (size_t i = 0; i < blk; ++i) {
                assert(std::isfinite(out_l[i]) && std::isfinite(out_r[i]));
                stab_peak = std::max(stab_peak, std::max(std::fabs(out_l[i]), std::fabs(out_r[i])));
                if (s >= kSR * 2 && s < kSR * 3) {
                    cloud_rms_sq += 0.5 * (double(out_l[i]) * out_l[i] + double(out_r[i]) * out_r[i]);
                    const double d = double(out_l[i]) - double(out_r[i]);
                    cloud_lr_diff_sq += d * d;
                    const double hf = double(out_l[i]) - double(prev_bright);
                    bright_hf_sq += hf * hf;
                }
                prev_bright = out_l[i];
            }
        }
        const float cloud_rms = static_cast<float>(std::sqrt(cloud_rms_sq / double(kSR)));
        const float cloud_stereo = static_cast<float>(std::sqrt(cloud_lr_diff_sq / double(kSR)));
        const float bright_hf = static_cast<float>(std::sqrt(bright_hf_sq / double(kSR)));

        // Now repeat with Alt+Pitch dark damping (0.05) and verify HF energy is noticeably darker
        da.clear();
        da.set_smear_damping_norm(0.05f);
        da.set_record(true);
        sidx = 0;
        for (size_t s = 0; s < burst_samps; s += blk) {
            for (size_t i = 0; i < blk; ++i, ++sidx) {
                const float win = 0.5f - 0.5f * std::cos(kTwoPi * float(sidx) / float(burst_samps));
                float v = 0.0f;
                for (float f : bfreqs) v += std::sin(kTwoPi * f * float(sidx) / float(kSR));
                v *= 0.18f * win;
                burst_l[i] = v;
                burst_r[i] = v;
            }
            core.process(burst_ptrs, out_ptrs, blk);
        }
        da.set_record(false);
        double dark_hf_sq = 0.0;
        float prev_dark = 0.0f;
        for (size_t s = 0; s < kSR * 3; s += blk) {
            core.process(in_ptrs, out_ptrs, blk);
            for (size_t i = 0; i < blk; ++i) {
                if (s >= kSR * 2) {
                    const double hf = double(out_l[i]) - double(prev_dark);
                    dark_hf_sq += hf * hf;
                }
                prev_dark = out_l[i];
            }
        }
        const float dark_hf = static_cast<float>(std::sqrt(dark_hf_sq / double(kSR)));

        // Option A varispeed (0.5x & 2.0x) + live Reverse & Size shrink sweep click check
        da.set_smear_damping_norm(0.75f);
        da.set_feedback_norm(0.95f);
        float max_smear_step = 0.0f;
        float prev_l = out_l[blk - 1];
        for (size_t b = 0; b < 240; ++b) {
            if (b == 20)  da.set_pitch_norm(0.25f); // 0.5x varispeed (-1 oct)
            if (b == 60)  da.set_reverse(true);     // Live Reverse Smear
            if (b == 100) da.set_size_norm(0.15f);  // Wrapping Size shrink
            if (b == 140) da.set_pitch_norm(1.0f);  // 2.0x varispeed (+1 oct)
            if (b == 180) da.set_reverse(false);    // Return Forward
            if (b == 200) da.set_feedback_norm(0.0f); // Worst-case fb=0 write-behind during live reverse!
            if (b == 205) da.set_reverse(true);
            core.process(in_ptrs, out_ptrs, blk);
            for (size_t i = 0; i < blk; ++i) {
                assert(std::isfinite(out_l[i]) && std::isfinite(out_r[i]));
                max_smear_step = std::max(max_smear_step, std::fabs(out_l[i] - prev_l));
                prev_l = out_l[i];
            }
        }
        da.set_reverse(false);
        da.set_pitch_norm(0.5f);
        da.set_size_norm(0.5f);
        da.set_feedback_norm(1.0f);

        std::printf("SmearEngine: cloud_rms(2-3s)=%.4f | stereo=%.4f | stab_pk=%.3f | HF(bright=%.4f dark=%.4f) | sweep_step=%.4f\n",
                    cloud_rms, cloud_stereo, stab_peak, bright_hf, dark_hf, max_smear_step);
        assert(cloud_rms > 0.009f);
        assert(cloud_stereo > 0.012f);
        assert(stab_peak < 1.01f);
        assert(dark_hf < bright_hf * 0.50f);
        assert(max_smear_step < 0.04f);
        std::printf("[PASS] Smear Reverb Mode (stability, smearing, damping, varispeed, reverse, size) verified.\n");
    }

    // 27. Smear x Tape Oxide Disintegration + Melt-In + Palimpsest + Hybrid Coupling:
    //     - Strata differential erosion across tank quadrants (Line 0 erodes faster than Line 3)
    //     - PhantomBleed preserves buried Lines 2-3 (bins 128..255) while foreground Lines 0-1 erode
    //     - TapeDrive preserves full oxide health (1.0)
    //     - Render build/demo_smear_disintegrate.wav
    //     - Palimpsest driven by Smear Deck A opens Deck B VCA
    //     - Hybrid Reel A -> Smear B & Cosmos A -> Smear B bloom into silent Smear B
    //     - Cosmos <-> Reel <-> Smear live Melt-In switching is click-free & preserves Cosmos buffers
    {
        auto& da = core.deck(DeckRef::A);
        auto& db = core.deck(DeckRef::B);
        da.clear();
        db.clear();
        core.set_coupling(CosmosCore::CouplingMode::Independent);
        core.set_crossfade(0.0f);

        // 27a. Strata differential tank erosion + demo_smear_disintegrate.wav
        da.set_engine_mode(CosmosDeck::EngineMode::Smear, true);
        da.set_length_scale(CosmosDeck::LengthScale::Medium);
        da.set_size_norm(0.50f);
        da.set_blur_norm(0.70f);
        da.set_feedback_norm(1.0f);
        da.set_dry_wet_norm(1.0f);
        da.set_pitch_norm(0.50f);
        da.set_smear_damping_norm(0.75f);
        da.set_drift_rate_norm(0.30f);
        da.set_drift_depth_norm(0.45f);

        // Seed Smear tank with a lush warm chord burst via inject_wav_burst
        std::vector<StereoFrame> seed_chord(kSR / 2);
        const float sc_freqs[4] = { 196.0f, 293.66f, 369.99f, 493.88f }; // Gmaj7
        fill_chord(seed_chord.data(), seed_chord.size(), sc_freqs, 4, 0.55f);
        da.smear().inject_wav_burst(seed_chord.data(), seed_chord.size());

        da.set_grit_mode(CosmosDeck::GritMode::Strata);
        da.set_grit_rate(0.65f);
        da.set_grit_patch(0.50f);
        da.set_grit_wear(0.55f);
        da.set_grit_on(true);

        std::vector<float> rec_l, rec_r;
        rec_l.reserve(kSR * 10);
        rec_r.reserve(kSR * 10);
        for (size_t s = 0; s < kSR * 10; s += blk) {
            core.process(in_ptrs, out_ptrs, blk);
            rec_l.insert(rec_l.end(), out_l.begin(), out_l.end());
            rec_r.insert(rec_r.end(), out_r.begin(), out_r.end());
        }
        write_wav_16bit_stereo("build/demo_smear_disintegrate.wav", rec_l, rec_r);

        // Measure quadrant health: Line 0 (bins 0..7) vs Line 3 (bins 24..31)
        float h_line0 = 0.0f, h_line3 = 0.0f;
        for (size_t b = 0; b < 8; ++b) {
            h_line0 += da.smear().disintegrator().health_bin32(b);
            h_line3 += da.smear().disintegrator().health_bin32(24 + b);
        }
        h_line0 *= 0.125f;
        h_line3 *= 0.125f;

        // 27b. PhantomBleed: buried Lines 2-3 (bins 16..31) stay pristine (1.0) while Lines 0-1 erode
        da.smear().clear();
        da.smear().inject_wav_burst(seed_chord.data(), seed_chord.size());
        da.set_grit_mode(CosmosDeck::GritMode::PhantomBleed);
        da.set_grit_on(true);
        for (size_t s = 0; s < kSR * 4; s += blk) core.process(in_ptrs, out_ptrs, blk);
        float ph_fg = 0.0f, ph_bg = 0.0f;
        for (size_t b = 0; b < 16; ++b) {
            ph_fg += da.smear().disintegrator().health_bin32(b);
            ph_bg += da.smear().disintegrator().health_bin32(16 + b);
        }
        ph_fg *= (1.0f / 16.0f);
        ph_bg *= (1.0f / 16.0f);

        // 27c. TapeDrive: zero oxide dropouts (mean_health stays 1.0)
        da.smear().clear();
        da.smear().inject_wav_burst(seed_chord.data(), seed_chord.size());
        da.set_grit_mode(CosmosDeck::GritMode::TapeDrive);
        da.set_grit_on(true);
        for (size_t s = 0; s < kSR * 2; s += blk) core.process(in_ptrs, out_ptrs, blk);
        const float drive_health = da.smear().disintegrator().mean_health();

        // 27d. Palimpsest driven by Smear Deck A opens Deck B VCA
        da.smear().clear();
        da.smear().inject_wav_burst(seed_chord.data(), seed_chord.size());
        da.set_grit_mode(CosmosDeck::GritMode::Strata);
        da.set_grit_rate(0.75f);
        da.set_grit_on(true);
        db.clear();
        const float f660[1] = { 660.0f };
        fill_chord(db.line(0).raw(), kSR * 2, f660, 1, 0.45f);
        db.finalize_loaded_wav(kSR * 2, false);
        db.set_engine_mode(CosmosDeck::EngineMode::Cosmos, true);
        db.set_dry_wet_norm(1.0f);
        db.set_grit_on(false);
        core.set_coupling(CosmosCore::CouplingMode::Palimpsest);
        core.set_crossfade(0.5f);
        float pal_peak_vca = 0.0f;
        for (size_t s = 0; s < kSR * 4; s += blk) {
            core.process(in_ptrs, out_ptrs, blk);
            pal_peak_vca = std::max(pal_peak_vca, core.palimpsest_vca());
        }
        da.set_grit_on(false);

        // 27e. Hybrid Coupling: Reel A -> Smear B & Cosmos A -> Smear B bloom into silent Smear B
        da.clear();
        db.clear();
        const float f330[2] = { 261.63f, 392.0f };
        fill_chord(da.line(0).raw(), kSR * 2, f330, 2, 0.45f);
        da.finalize_loaded_wav(kSR * 2, false);
        da.set_engine_mode(CosmosDeck::EngineMode::Reel, true);
        da.set_reel_playing(true, true);
        da.set_dry_wet_norm(1.0f);
        db.set_engine_mode(CosmosDeck::EngineMode::Smear, true);
        db.set_blur_norm(0.85f);
        db.set_feedback_norm(0.95f);
        db.set_dry_wet_norm(1.0f);
        core.set_coupling(CosmosCore::CouplingMode::Coupled4Line);
        core.set_crossfade(1.0f); // Solo Smear B
        double reel2smear_sq = 0.0;
        for (size_t s = 0; s < kSR * 3; s += blk) {
            core.process(in_ptrs, out_ptrs, blk);
            if (s >= kSR * 2) {
                for (size_t i = 0; i < blk; ++i) {
                    reel2smear_sq += 0.5 * (double(out_l[i]) * out_l[i] + double(out_r[i]) * out_r[i]);
                }
            }
        }
        const float reel2smear_rms = static_cast<float>(std::sqrt(reel2smear_sq / double(kSR)));

        // Cosmos A -> Smear B (keep Deck A internal blur at 0 so identical-phase 330 Hz lines don't self-cancel)
        db.smear().clear();
        da.set_blur_norm(0.0f);
        da.set_engine_mode(CosmosDeck::EngineMode::Cosmos, true);
        double cos2smear_sq = 0.0;
        for (size_t s = 0; s < kSR * 3; s += blk) {
            core.process(in_ptrs, out_ptrs, blk);
            if (s >= kSR * 2) {
                for (size_t i = 0; i < blk; ++i) {
                    cos2smear_sq += 0.5 * (double(out_l[i]) * out_l[i] + double(out_r[i]) * out_r[i]);
                }
            }
        }
        const float cos2smear_rms = static_cast<float>(std::sqrt(cos2smear_sq / double(kSR)));

        // 27f. Melt-In & 3-Way Mode Switching (Cosmos -> Smear -> Cosmos & Reel -> Smear -> Cosmos)
        da.clear();
        core.set_coupling(CosmosCore::CouplingMode::Independent);
        core.set_crossfade(0.0f);
        const float f261[2] = { 261.63f, 392.0f };
        fill_chord(da.line(0).raw(), kSR * 2, f261, 2, 0.45f);
        da.finalize_loaded_wav(kSR * 2, false);
        da.set_engine_mode(CosmosDeck::EngineMode::Cosmos, true);
        da.set_feedback_norm(1.0f);
        da.set_blur_norm(0.75f);
        da.set_dry_wet_norm(1.0f);
        da.set_grit_on(false);
        const float l1_before = compute_rms_buf(da.line(0).raw(), da.line(0).length());
        const float l2_before = compute_rms_buf(da.line(1).raw(), da.line(1).length());

        // Settle Cosmos for 100 ms
        for (size_t s = 0; s < kSR / 10; s += blk) core.process(in_ptrs, out_ptrs, blk);

        // Live flip Cosmos -> Smear (triggers 40 ms crossfade + 250 ms Melt-In into silent Smear tank!)
        float max_melt_step = 0.0f;
        float prev_l = out_l[blk - 1];
        da.set_engine_mode(CosmosDeck::EngineMode::Smear, false);
        double melted_cloud_sq = 0.0;
        for (size_t s = 0; s < kSR * 2; s += blk) {
            core.process(in_ptrs, out_ptrs, blk);
            for (size_t i = 0; i < blk; ++i) {
                max_melt_step = std::max(max_melt_step, std::fabs(out_l[i] - prev_l));
                prev_l = out_l[i];
                // Measure Smear cloud well AFTER 40 ms crossfade & 250 ms Melt-In finish (t = 1.0..2.0 s)
                if (s >= kSR) melted_cloud_sq += double(out_l[i]) * out_l[i];
            }
        }
        const float melted_rms = static_cast<float>(std::sqrt(melted_cloud_sq / double(kSR)));

        // Flip Smear -> Reel -> Smear -> Cosmos and confirm click-free + Cosmos buffers preserved!
        da.set_engine_mode(CosmosDeck::EngineMode::Reel, false);
        for (size_t s = 0; s < kSR / 4; s += blk) {
            core.process(in_ptrs, out_ptrs, blk);
            for (size_t i = 0; i < blk; ++i) {
                max_melt_step = std::max(max_melt_step, std::fabs(out_l[i] - prev_l));
                prev_l = out_l[i];
            }
        }
        da.set_engine_mode(CosmosDeck::EngineMode::Smear, false);
        for (size_t s = 0; s < kSR / 4; s += blk) {
            core.process(in_ptrs, out_ptrs, blk);
            for (size_t i = 0; i < blk; ++i) {
                max_melt_step = std::max(max_melt_step, std::fabs(out_l[i] - prev_l));
                prev_l = out_l[i];
            }
        }
        da.set_engine_mode(CosmosDeck::EngineMode::Cosmos, false);
        for (size_t s = 0; s < kSR / 4; s += blk) {
            core.process(in_ptrs, out_ptrs, blk);
            for (size_t i = 0; i < blk; ++i) {
                max_melt_step = std::max(max_melt_step, std::fabs(out_l[i] - prev_l));
                prev_l = out_l[i];
            }
        }
        const float l1_after = compute_rms_buf(da.line(0).raw(), da.line(0).length());
        const float l2_after = compute_rms_buf(da.line(1).raw(), da.line(1).length());

        std::printf("Smear Grit/Coupling/Melt: Strata(L0=%.3f < L3=%.3f) | Phantom(fg=%.3f bg=%.3f) | DriveH=%.3f | PalVCA=%.3f | R->S=%.4f C->S=%.4f | MeltRMS=%.4f step=%.4f | Buf(L1 %.3f->%.3f, L2 %.3f->%.3f)\n",
                    h_line0, h_line3, ph_fg, ph_bg, drive_health, pal_peak_vca,
                    reel2smear_rms, cos2smear_rms, melted_rms, max_melt_step,
                    l1_before, l1_after, l2_before, l2_after);
        assert(h_line0 < h_line3 - 0.05f && h_line0 < 0.85f);
        assert(ph_fg < 0.88f && ph_bg > 0.99f);
        assert(drive_health > 0.999f);
        assert(pal_peak_vca > 0.50f);
        assert(reel2smear_rms > 0.03f && cos2smear_rms > 0.02f);
        assert(melted_rms > 0.04f && max_melt_step < 0.055f);
        assert(l1_after > l1_before * 0.90f && l2_after > l2_before * 0.90f);
        std::printf("[PASS] Smear Disintegration, Palimpsest, Hybrid Coupling, & Melt-In verified + saved build/demo_smear_disintegrate.wav.\n");
    }

    // 28. Smear Round-1 adversarial regressions:
    //     28a: Live Reverse with Glow=1.0 (156-sample modulated output tap) stays click-free
    //     28b: Live Size change with Glow=1.0 in Forward & Reverse near boundary stays click-free
    //     28c: Instant MIDI CC Glow jump (0.0 -> 1.0 -> 0.0) stays click-free
    //     28d: Exact 0.25x varispeed updates _bin_rms across all 4 tank quadrants without phase-lock
    //     28e: Short 100 ms (4800-frame) WAV inject_wav_burst() has zero truncation seam click
    {
        auto& da = core.deck(DeckRef::A);
        da.clear();
        core.set_coupling(CosmosCore::CouplingMode::Independent);
        core.set_crossfade(0.0f);

        da.set_engine_mode(CosmosDeck::EngineMode::Smear, true);
        da.set_length_scale(CosmosDeck::LengthScale::Short);
        da.set_size_norm(0.50f);
        da.set_blur_norm(0.80f);
        da.set_feedback_norm(1.0f);
        da.set_dry_wet_norm(1.0f);
        da.set_pitch_norm(0.50f);
        da.set_smear_damping_norm(0.90f);
        da.set_drift_rate_norm(0.75f);
        da.set_drift_depth_norm(1.0f); // Max Glow (156-sample ahead-of-head modulation)
        da.set_grit_on(false);
        da.set_reverse(false);

        // 28e. Seed with a short 4800-frame (100 ms) loud WAV burst and verify smooth playback over 0.5 s
        std::vector<StereoFrame> short_wav(4800);
        const float sw_freqs[2] = { 220.0f, 330.0f };
        fill_chord(short_wav.data(), short_wav.size(), sw_freqs, 2, 0.70f);
        da.smear().inject_wav_burst(short_wav.data(), short_wav.size());

        // Let _mod_max_smooth slew all the way up to ~156 samples (~150 ms) while checking short-WAV seam
        float short_wav_step = 0.0f;
        float prev_l = 0.0f;
        bool first = true;
        for (size_t s = 0; s < kSR / 3; s += blk) {
            core.process(in_ptrs, out_ptrs, blk);
            for (size_t i = 0; i < blk; ++i) {
                if (!first) short_wav_step = std::max(short_wav_step, std::fabs(out_l[i] - prev_l));
                prev_l = out_l[i];
                first = false;
            }
        }

        // 28a & 28b. Live Reverse + Size sweeps at Glow=1.0 (both Forward and Reverse, shrinking within populated region)
        float glow_rev_step = 0.0f;
        float glow_size_step = 0.0f;
        for (size_t b = 0; b < 200; ++b) {
            if (b == 10)  da.set_reverse(true);
            if (b == 35)  da.set_size_norm(0.38f);
            if (b == 60)  da.set_size_norm(0.25f);
            if (b == 85)  da.set_reverse(false);
            if (b == 110) da.set_size_norm(0.45f);
            if (b == 135) da.set_size_norm(0.20f);
            core.process(in_ptrs, out_ptrs, blk);
            for (size_t i = 0; i < blk; ++i) {
                const float st = std::fabs(out_l[i] - prev_l);
                if (b == 10 || b == 11 || b == 85 || b == 86) glow_rev_step = std::max(glow_rev_step, st);
                else                                          glow_size_step = std::max(glow_size_step, st);
                prev_l = out_l[i];
            }
        }

        // 28c. Instant MIDI CC Glow jumps (1.0 -> 0.0 -> 1.0)
        float midi_glow_step = 0.0f;
        for (size_t b = 0; b < 120; ++b) {
            if (b == 5)  da.set_drift_depth_norm(0.0f);
            if (b == 60) da.set_drift_depth_norm(1.0f);
            core.process(in_ptrs, out_ptrs, blk);
            for (size_t i = 0; i < blk; ++i) {
                midi_glow_step = std::max(midi_glow_step, std::fabs(out_l[i] - prev_l));
                prev_l = out_l[i];
            }
        }

        // 28d. Exact 0.25x varispeed updates all 4 tank quadrants of _bin_rms (zero phase-lock!)
        da.smear().clear();
        da.smear().inject_wav_burst(short_wav.data(), short_wav.size());
        da.set_pitch_norm(0.0f); // Exact 0.25x (-2 oct)
        for (size_t s = 0; s < kSR * 3; s += blk) core.process(in_ptrs, out_ptrs, blk);
        float quad_min = 1.0f;
        for (size_t q = 0; q < 4; ++q) {
            float qsum = 0.0f;
            for (size_t b = 0; b < 8; ++b) qsum += da.smear().bin_rms(q * 8 + b);
            quad_min = std::min(quad_min, qsum * 0.125f);
        }
        da.set_pitch_norm(0.5f);

        std::printf("Smear Round-1 regressions: ShortWav_step=%.4f | Glow1Rev_step=%.4f | Glow1Size_step=%.4f | MidiGlow_step=%.4f | QtrSpdQuadMin=%.4f\n",
                    short_wav_step, glow_rev_step, glow_size_step, midi_glow_step, quad_min);
        assert(short_wav_step < 0.04f);
        assert(glow_rev_step < 0.02f);
        assert(glow_size_step < 0.045f);
        assert(midi_glow_step < 0.025f);
        assert(quad_min > 0.005f);
        std::printf("[PASS] All Smear Round-1 adversarial regressions verified clean.\n");
    }

    // 29. Slow-Blooming Multi-Tap Smear & Dual-Deck Smear+Grit+Chorus Stress:
    //     29a: Progressive golden-ratio tap bloom (starts clear/low on attack, climbs over 1..7 s, ducks gently on new onset)
    //     29b: Live Reverse + Size + MIDI Pos CC jump at full bloom (_bloom_env ~ 1.0) & Glow=1.0 stays click-free
    //     29c: Worst-case dual-deck Smear + Grit ON + BBD Chorus ON + 2x varispeed stays finite, bounded & erodes cleanly
    {
        auto& da = core.deck(DeckRef::A);
        auto& db = core.deck(DeckRef::B);
        da.clear();
        db.clear();
        core.set_coupling(CosmosCore::CouplingMode::Independent);
        core.set_crossfade(0.0f);

        da.set_engine_mode(CosmosDeck::EngineMode::Smear, true);
        da.set_length_scale(CosmosDeck::LengthScale::Medium);
        da.set_size_norm(0.50f);
        da.set_blur_norm(0.70f);
        da.set_feedback_norm(1.0f);
        da.set_dry_wet_norm(1.0f);
        da.set_pitch_norm(0.50f);
        da.set_smear_damping_norm(0.80f);
        da.set_drift_rate_norm(0.45f);
        da.set_drift_depth_norm(1.0f);
        da.set_grit_on(false);
        da.set_reverse(false);
        da.set_record(true);

        std::vector<float> note_l(blk), note_r(blk);
        const float* note_ptrs[2] = { note_l.data(), note_r.data() };
        size_t sidx = 0;
        const size_t note_samps = (kSR * 60) / 1000; // 60 ms crisp chord note
        for (size_t s = 0; s < note_samps; s += blk) {
            for (size_t i = 0; i < blk; ++i, ++sidx) {
                const float win = 0.5f - 0.5f * std::cos(kTwoPi * float(sidx) / float(note_samps));
                const float v = 0.40f * win * (std::sin(kTwoPi * 220.0f * float(sidx) / float(kSR))
                                             + std::sin(kTwoPi * 329.63f * float(sidx) / float(kSR)));
                note_l[i] = v;
                note_r[i] = v;
            }
            core.process(note_ptrs, out_ptrs, blk);
        }
        da.set_record(false);

        float bloom_early = 0.0f, bloom_mid = 0.0f, bloom_late = 0.0f;
        for (size_t s = 0; s < kSR * 7; s += blk) {
            core.process(in_ptrs, out_ptrs, blk);
            if (s == (kSR * 4) / 10) bloom_early = da.smear().bloom_env();
            if (s == kSR * 3)        bloom_mid   = da.smear().bloom_env();
        }
        bloom_late = da.smear().bloom_env();

        // 29b. Full-bloom + Glow=1.0 live Reverse, continuous Size CV sweep, and instant MIDI CC Pos jump
        //      followed by a full 1.8 s tank circulation (ensuring zero staggered delayed clicks on all 8 taps!)
        float prev_l = out_l[blk - 1];
        float bloom_live_step = 0.0f;
        double cv_sum_l = 0.0;
        size_t cv_count = 0;
        float cv_peak = 0.0f;
        for (size_t b = 0; b < 1100; ++b) {
            if (b == 10)  da.set_reverse(true);
            if (b >= 30 && b < 130) {
                // Continuous Size CV sweep every 2 ms block while fully bloomed (regression for xfade starvation / DC walk)
                da.set_size_mod(0.25f * std::sin(kTwoPi * float(b - 30) / 80.0f));
            }
            if (b == 130) da.set_size_mod(0.0f);
            if (b == 140) da.set_blur_norm(0.05f); // Instant MIDI Pos jump 0.70 -> 0.05
            if (b == 180) da.set_blur_norm(1.00f); // Instant MIDI Pos jump 0.05 -> 1.00
            if (b == 220) da.set_reverse(false);
            // Blocks 220..1099 (~1.76 s): full tank revolution so all 8 taps read past the b=140/180 write indices
            core.process(in_ptrs, out_ptrs, blk);
            for (size_t i = 0; i < blk; ++i) {
                bloom_live_step = std::max(bloom_live_step, std::fabs(out_l[i] - prev_l));
                prev_l = out_l[i];
                if (b >= 30 && b < 130) {
                    cv_sum_l += double(out_l[i]);
                    ++cv_count;
                    cv_peak = std::max(cv_peak, std::fabs(out_l[i]));
                }
            }
        }
        const float cv_dc = static_cast<float>(std::fabs(cv_sum_l / double(cv_count)));

        // 29d. Disintegrate spatial-jump & TapeDrive->Strata flake cache invalidation (zero 7-sample notch)
        {
            Disintegrate d_ref, d_jmp;
            d_ref.init(float(kSR), 0x12345678u);
            d_jmp.init(float(kSR), 0x12345678u);
            d_ref.set_gate(1.0f); d_jmp.set_gate(1.0f);
            d_ref.set_intensity(1.0f); d_jmp.set_intensity(1.0f);
            d_ref.set_character(0.0f); d_jmp.set_character(0.0f);
            d_ref.set_mix(0.0f); d_jmp.set_mix(0.0f);
            std::vector<StereoFrame> b_ref(48000, { 0.5f, 0.5f });
            std::vector<StereoFrame> b_jmp(48000, { 0.5f, 0.5f });
            // Prime d_jmp at idx=100 (advances _flake_decim to 1), then jump to idx=20000
            d_jmp.erode_frame(b_jmp.data(), b_jmp.size(), 100, 1.0f, 1.0f, false, 0, 256);
            d_jmp.erode_frame(b_jmp.data(), b_jmp.size(), 20000, 1.0f, 1.0f, false, 0, 256);
            // Reference evaluates idx=20000 fresh (after advancing drift by 1 identical step)
            d_ref.erode_frame(b_ref.data(), b_ref.size(), 100, 1.0f, 1.0f, false, 0, 256);
            d_ref.erode_frame(b_ref.data(), b_ref.size(), 20000, 1.0f, 1.0f, false, 0, 256);
            // Also verify TapeDrive -> Strata invalidation on the very next sample (even at adjacent idx)
            Disintegrate d_td;
            d_td.init(float(kSR), 0x12345678u);
            d_td.set_gate(1.0f); d_td.set_intensity(1.0f); d_td.set_character(0.0f); d_td.set_mix(0.0f);
            std::vector<StereoFrame> b_td(48000, { 0.5f, 0.5f });
            d_td.erode_frame(b_td.data(), b_td.size(), 100,   1.0f, 1.0f, false, 0, 256); // Caches idx=100 flake
            d_td.erode_frame(b_td.data(), b_td.size(), 19999, 1.0f, 1.0f, true,  0, 256); // TapeDrive invalidates cache
            d_td.erode_frame(b_td.data(), b_td.size(), 20000, 1.0f, 1.0f, false, 0, 256); // Must match fresh eval!
            // Compare jumped & TapeDrive->Strata samples against true fresh single-sample erosion at 20000
            Disintegrate d_fresh;
            d_fresh.init(float(kSR), 0x12345678u);
            d_fresh.set_gate(1.0f); d_fresh.set_intensity(1.0f); d_fresh.set_character(0.0f); d_fresh.set_mix(0.0f);
            std::vector<StereoFrame> b_fresh(48000, { 0.5f, 0.5f });
            d_fresh.erode_frame(b_fresh.data(), b_fresh.size(), 20000, 1.0f, 1.0f, false, 0, 256);
            assert(std::fabs(b_jmp[20000].l - b_fresh[20000].l) < 0.002f);
            assert(std::fabs(b_td[20000].l  - b_fresh[20000].l) < 0.002f);

            // Also verify loop-length shrink wrap (48000 -> 30000, idx 40000 -> 10000 where size - idx_diff == 0)
            Disintegrate d_shr, d_shr_ref;
            d_shr.init(float(kSR), 0x12345678u);
            d_shr_ref.init(float(kSR), 0x12345678u);
            d_shr.set_gate(1.0f); d_shr_ref.set_gate(1.0f);
            d_shr.set_intensity(1.0f); d_shr_ref.set_intensity(1.0f);
            d_shr.set_character(0.0f); d_shr_ref.set_character(0.0f);
            d_shr.set_mix(0.0f); d_shr_ref.set_mix(0.0f);
            std::vector<StereoFrame> b_shr(48000, { 0.5f, 0.5f });
            std::vector<StereoFrame> b_shr_ref(30000, { 0.5f, 0.5f });
            d_shr.erode_frame(b_shr.data(), 48000, 40000, 1.0f, 1.0f, false, 0, 256);
            d_shr.erode_frame(b_shr.data(), 30000, 10000, 1.0f, 1.0f, false, 0, 256);
            d_shr_ref.erode_frame(b_shr_ref.data(), 30000, 10000, 1.0f, 1.0f, false, 0, 256);
            assert(std::fabs(b_shr[10000].l - b_shr_ref[10000].l) < 0.002f);

            // 29e. Verify double _health_sum does not swamp on tiny per-sample decays (long loop, low intensity)
            //      and erode_tank4() scales health decay accurately at 2x varispeed (deltas = {2,2,2,2})
            Disintegrate d_prec;
            d_prec.init(float(kSR), 0x87654321u);
            d_prec.set_gate(1.0f);
            d_prec.set_intensity(0.30f);
            d_prec.set_character(0.50f);
            d_prec.set_mix(0.40f);
            const size_t long_len = 192000;
            std::vector<StereoFrame> b_long(long_len, { 0.4f, 0.4f });
            for (size_t i = 0; i < long_len; ++i) {
                d_prec.erode_frame(b_long.data(), long_len, static_cast<int32_t>(i), 1.0f, 1.0f, false, 0, 256);
            }
            float true_mean = 0.0f;
            for (size_t b = 0; b < 32; ++b) true_mean += d_prec.health_bin32(b);
            true_mean /= 32.0f;
            assert(true_mean < 0.995f); // Must actually decay
            assert(std::fabs(d_prec.mean_health() - true_mean) < 0.0005f); // Zero float32 ULP swamping!

            Disintegrate d_t1x, d_t2x;
            d_t1x.init(float(kSR), 0xCAFEBABEu);
            d_t2x.init(float(kSR), 0xCAFEBABEu);
            d_t1x.set_gate(1.0f); d_t2x.set_gate(1.0f);
            d_t1x.set_intensity(0.65f); d_t2x.set_intensity(0.65f);
            d_t1x.set_character(0.40f); d_t2x.set_character(0.40f);
            d_t1x.set_mix(0.50f); d_t2x.set_mix(0.50f);
            const size_t tlens[4] = { 24000, 24000, 24000, 24000 };
            const float rscales[4] = { 1.0f, 1.0f, 1.0f, 1.0f };
            const int32_t d1[4] = { 1, 1, 1, 1 };
            const int32_t d2[4] = { 2, 2, 2, 2 };
            StereoFrame wlp1[4] = {}, wlp2[4] = {};
            // Run 4 complete tank passes: 4*24000 calls at delta=1 vs 4*12000 calls at delta=2
            for (int pass = 0; pass < 4; ++pass) {
                for (int32_t n = 0; n < 24000; ++n) {
                    StereoFrame fr[4] = { {0.4f,0.4f}, {0.4f,0.4f}, {0.4f,0.4f}, {0.4f,0.4f} };
                    const int32_t idxs[4] = { n, n, n, n };
                    d_t1x.erode_tank4(fr, wlp1, tlens, idxs, d1, rscales, 0xFu, false);
                }
                for (int32_t n = 0; n < 24000; n += 2) {
                    StereoFrame fr[4] = { {0.4f,0.4f}, {0.4f,0.4f}, {0.4f,0.4f}, {0.4f,0.4f} };
                    const int32_t idxs[4] = { n, n, n, n };
                    d_t2x.erode_tank4(fr, wlp2, tlens, idxs, d2, rscales, 0xFu, false);
                }
            }
            const float h1x = d_t1x.mean_health();
            const float h2x = d_t2x.mean_health();
            float true_h2x = 0.0f;
            for (size_t b = 0; b < 32; ++b) true_h2x += d_t2x.health_bin32(b);
            true_h2x /= 32.0f;
            std::printf("Health precision & 2x scaling: prec(cached=%.5f true=%.5f) | tank4(1x=%.4f 2x=%.4f true2x=%.4f)\n",
                        d_prec.mean_health(), true_mean, h1x, h2x, true_h2x);
            assert(h1x < 0.90f && h2x < 0.90f);
            assert(std::fabs(h2x - h1x) < 0.03f); // 4 passes at 2x must match 4 passes at 1x!
            assert(std::fabs(h2x - true_h2x) < 0.0005f);
        }

        // Fresh loud note onset on top of full bloom gently ducks _bloom_env
        const float bloom_pre_onset = da.smear().bloom_env();
        da.set_record(true);
        sidx = 0;
        const size_t hit_samps = (kSR * 150) / 1000;
        for (size_t s = 0; s < hit_samps; s += blk) {
            for (size_t i = 0; i < blk; ++i, ++sidx) {
                const float v = 0.75f * std::sin(kTwoPi * 440.0f * float(sidx) / float(kSR));
                note_l[i] = v;
                note_r[i] = v;
            }
            core.process(note_ptrs, out_ptrs, blk);
        }
        da.set_record(false);
        const float bloom_post_onset = da.smear().bloom_env();

        // 29c. Worst-case dual-deck Smear + Grit ON + BBD Chorus ON + 2x varispeed + Coupled4Line
        da.clear();
        db.clear();
        std::vector<StereoFrame> seed(kSR / 2);
        const float sf[3] = { 196.0f, 293.66f, 440.0f };
        fill_chord(seed.data(), seed.size(), sf, 3, 0.50f);
        da.set_engine_mode(CosmosDeck::EngineMode::Smear, true);
        db.set_engine_mode(CosmosDeck::EngineMode::Smear, true);
        da.smear().inject_wav_burst(seed.data(), seed.size());
        db.smear().inject_wav_burst(seed.data(), seed.size());
        da.set_pitch_norm(1.0f); // 2x speed
        db.set_pitch_norm(1.0f); // 2x speed
        da.set_blur_norm(0.85f);
        db.set_blur_norm(0.85f);
        da.set_grit_mode(CosmosDeck::GritMode::Strata);
        db.set_grit_mode(CosmosDeck::GritMode::SyncAge);
        da.set_grit_rate(0.75f);
        db.set_grit_rate(0.75f);
        da.set_grit_on(true);
        db.set_grit_on(true);
        da.set_flux_mode(CosmosDeck::FluxMode::BbdChorus);
        db.set_flux_mode(CosmosDeck::FluxMode::BbdChorus);
        da.set_flux_on(true);
        db.set_flux_on(true);
        core.set_coupling(CosmosCore::CouplingMode::Coupled4Line);
        core.set_crossfade(0.5f);

        float stress_pk = 0.0f;
        for (size_t s = 0; s < kSR * 2; s += blk) {
            core.process(in_ptrs, out_ptrs, blk);
            for (size_t i = 0; i < blk; ++i) {
                assert(std::isfinite(out_l[i]) && std::isfinite(out_r[i]));
                stress_pk = std::max(stress_pk, std::max(std::fabs(out_l[i]), std::fabs(out_r[i])));
            }
        }
        const float stress_ha = da.smear().disintegrator().mean_health();
        const float stress_hb = db.smear().disintegrator().mean_health();

        std::printf("Smear Bloom & Stress: bloom(0.4s=%.3f -> 3s=%.3f -> 7s=%.3f) | onset(%.3f->%.3f) | live_step=%.4f cv_dc=%.4f cv_pk=%.3f | dual2x_pk=%.3f H=(%.3f,%.3f)\n",
                    bloom_early, bloom_mid, bloom_late, bloom_pre_onset, bloom_post_onset,
                    bloom_live_step, cv_dc, cv_peak, stress_pk, stress_ha, stress_hb);
        assert(bloom_early < 0.15f);
        assert(bloom_mid > 0.35f && bloom_mid < 0.75f);
        assert(bloom_late > 0.85f);
        assert(bloom_post_onset < bloom_pre_onset - 0.03f);
        assert(bloom_live_step < 0.058f);
        assert(cv_dc < 0.02f && cv_peak < 0.45f);
        assert(stress_pk < 1.01f);
        assert(stress_ha < 0.90f && stress_hb < 0.90f);
        std::printf("[PASS] Slow-blooming multi-tap Smear & dual-deck 2x Smear+Grit+Chorus stress verified.\n");

        // 29f. GiantHall::process_block() exact equivalence vs process() + Dual Smear + Dual Grit + Dual GiantHall stress
        {
            std::vector<float> buf_s(GiantHall::kTankTotalFloats, 0.0f);
            std::vector<float> buf_b(GiantHall::kTankTotalFloats, 0.0f);
            GiantHall h_s, h_b;
            h_s.init(float(kSR), buf_s.data());
            h_b.init(float(kSR), buf_b.data());
            h_s.set_decay(0.82f); h_b.set_decay(0.82f);
            h_s.set_damping(0.40f); h_b.set_damping(0.40f);
            h_s.set_mix(0.70f); h_b.set_mix(0.70f);

            float max_diff = 0.0f;
            std::vector<StereoFrame> fs(blk), fb(blk);
            std::vector<float> g(blk);
            for (size_t b = 0; b < 300; ++b) {
                for (size_t k = 0; k < blk; ++k) {
                    const size_t t = b * blk + k;
                    const float sig = (b < 20) ? (0.4f * std::sin(kTwoPi * 311.0f * float(t) / float(kSR))) : 0.0f;
                    fs[k] = { sig, -sig * 0.7f };
                    fb[k] = fs[k];
                    g[k] = (b < 80) ? 1.0f : 0.0f;
                    h_s.process(fs[k], g[k]);
                }
                h_b.process_block(fb.data(), g.data(), blk);
                for (size_t k = 0; k < blk; ++k) {
                    max_diff = std::max(max_diff, std::fabs(fs[k].l - fb[k].l));
                    max_diff = std::max(max_diff, std::fabs(fs[k].r - fb[k].r));
                }
            }

            // Dual Smear + Dual Grit + Dual GiantHall ON stress
            da.set_flux_mode(CosmosDeck::FluxMode::GiantHall);
            db.set_flux_mode(CosmosDeck::FluxMode::GiantHall);
            da.set_flux_param1(0.80f);
            db.set_flux_param1(0.80f);
            da.set_flux_mix(0.65f);
            db.set_flux_mix(0.65f);
            da.set_flux_on(true);
            db.set_flux_on(true);
            float hall_stress_pk = 0.0f;
            for (size_t s = 0; s < kSR; s += blk) {
                core.process(in_ptrs, out_ptrs, blk);
                for (size_t i = 0; i < blk; ++i) {
                    assert(std::isfinite(out_l[i]) && std::isfinite(out_r[i]));
                    hall_stress_pk = std::max(hall_stress_pk, std::max(std::fabs(out_l[i]), std::fabs(out_r[i])));
                }
            }
            std::printf("Block-batched GiantHall: max_diff_vs_sample=%.6f | dual_smear_grit_hall_pk=%.3f\n",
                        max_diff, hall_stress_pk);
            assert(max_diff < 0.0005f);
            assert(hall_stress_pk < 1.01f);
            std::printf("[PASS] GiantHall::process_block() equivalence & Dual Smear+Grit+GiantHall stress verified.\n");
        }
    }

    // 30. Regression: Uninitialized STM32H7 DTCMRAM (.dtcmram_bss NOLOAD) & Smear B2 o2_blk NaN guard
    //     Reproduces D0TCM=0x00000000 / D1TCM=0xFFFFFFFF (-QNaN in .r) power-on garbage in s_blk.o2_blk[1..3],
    //     which previously poisoned ol (Left channel via cross-panned o2_blk.r * 0.0f = QNaN -> soft_limit +1.0f rail)
    //     as soon as _bloom_env crossed kTap2Start[0] (0.05). Also verifies Right-channel-only bloom detection.
    {
        auto& da = core.deck(DeckRef::A);
        da.clear();
        core.set_coupling(CosmosCore::CouplingMode::Independent);
        core.set_crossfade(0.0f);

        da.set_engine_mode(CosmosDeck::EngineMode::Smear, true);
        da.set_length_scale(CosmosDeck::LengthScale::Medium);
        da.set_size_norm(0.50f);
        da.set_blur_norm(0.35f);
        da.set_feedback_norm(0.96f);
        da.set_dry_wet_norm(1.0f);
        da.set_pitch_norm(0.50f);
        da.set_drift_depth_norm(0.35f);
        da.set_grit_on(false);
        da.set_flux_on(false);
        da.set_record(true);

#ifdef COSMOS_UNIT_TEST
        // Emulate STM32H7 bank-asymmetric uninitialized DTCMRAM: even words (.l)=0, odd words (.r)=-QNaN
        SmearEngine::poison_scratch_for_test(0x00000000u, 0xFFFFFFFFu);
#endif

        std::vector<float> t_in_l(blk, 0.0f), t_in_r(blk, 0.0f);
        const float* t_ptrs[2] = { t_in_l.data(), t_in_r.data() };
        float pk_l = 0.0f, pk_r = 0.0f;
        for (size_t b = 0; b < 1600; ++b) { // 3.2 s: climbs through all 4 kTap2Start thresholds (0.05..0.55)
            for (size_t k = 0; k < blk; ++k) {
                const float t = float(b * blk + k) / float(kSR);
                const float s = (b < 25) ? 0.25f * std::sin(kTwoPi * 220.0f * t) : 0.0f;
                t_in_l[k] = s;
                t_in_r[k] = s;
            }
            core.process(t_ptrs, out_ptrs, blk);
            for (size_t k = 0; k < blk; ++k) {
                assert(std::isfinite(out_l[k]) && std::isfinite(out_r[k]));
                pk_l = std::max(pk_l, std::fabs(out_l[k]));
                pk_r = std::max(pk_r, std::fabs(out_r[k]));
            }
        }
        const float bloom_poison = da.smear().bloom_env();

        // Also test all-NaN scratch + pure Right-channel-only input bloom climb
        da.clear();
#ifdef COSMOS_UNIT_TEST
        SmearEngine::poison_scratch_for_test(0xFFFFFFFFu, 0xFFFFFFFFu);
#endif
        float ronly_pk_l = 0.0f, ronly_pk_r = 0.0f;
        for (size_t b = 0; b < 1500; ++b) { // 3.0 s
            for (size_t k = 0; k < blk; ++k) {
                const float t = float(b * blk + k) / float(kSR);
                t_in_l[k] = 0.0f;
                t_in_r[k] = (b < 25) ? 0.25f * std::sin(kTwoPi * 330.0f * t) : 0.0f;
            }
            core.process(t_ptrs, out_ptrs, blk);
            for (size_t k = 0; k < blk; ++k) {
                assert(std::isfinite(out_l[k]) && std::isfinite(out_r[k]));
                ronly_pk_l = std::max(ronly_pk_l, std::fabs(out_l[k]));
                ronly_pk_r = std::max(ronly_pk_r, std::fabs(out_r[k]));
            }
        }
        const float bloom_ronly = da.smear().bloom_env();
        da.set_record(false);

        std::printf("Smear DTCMRAM poison & R-only bloom: pk=(%.3f,%.3f) bloom=%.3f | R-only pk=(%.3f,%.3f) bloom=%.3f\n",
                    pk_l, pk_r, bloom_poison, ronly_pk_l, ronly_pk_r, bloom_ronly);
        assert(pk_l < 0.75f && pk_r < 0.75f);
        assert(bloom_poison > 0.30f);
        assert(ronly_pk_l < 0.75f && ronly_pk_r < 0.75f);
        assert(bloom_ronly > 0.25f);
        std::printf("[PASS] Smear DTCMRAM uninitialized-scratch NaN guard & R-only bloom verified.\n");
    }

    // 31. Regression: Smear Mode Loudness Parity vs Cosmos/Reel & Click-Free Melt-In Attack
    //     Verifies WAV load RMS parity, full-loop Cosmos -> Smear Melt-In parity & zero t=0 step-edge click,
    //     and clean headroom on sustained recording.
    {
        auto& da = core.deck(DeckRef::A);
        core.set_coupling(CosmosCore::CouplingMode::Independent);
        core.set_crossfade(0.0f);

        auto measure_wav_rms = [&](CosmosDeck::EngineMode mode) {
            da.clear();
            da.set_engine_mode(mode, true);
            da.set_length_scale(CosmosDeck::LengthScale::Medium);
            da.set_size_norm(0.50f);
            da.set_blur_norm(0.50f);
            da.set_feedback_norm(1.0f);
            da.set_dry_wet_norm(1.0f);
            da.set_pitch_norm(0.50f);
            da.set_grit_on(false);
            da.set_flux_on(false);
            const float wf[3] = { 220.0f, 329.63f, 440.0f };
            fill_chord(da.line(0).raw(), kSR * 3, wf, 3, 0.40f);
            da.finalize_loaded_wav(kSR * 3, false);
            double sq = 0.0;
            size_t cnt = 0;
            for (size_t s = 0; s < kSR * 4; s += blk) {
                core.process(in_ptrs, out_ptrs, blk);
                if (s >= kSR) {
                    for (size_t i = 0; i < blk; ++i) {
                        sq += 0.5 * (double(out_l[i]) * out_l[i] + double(out_r[i]) * out_r[i]);
                        ++cnt;
                    }
                }
            }
            return static_cast<float>(std::sqrt(sq / double(cnt)));
        };

        const float cos_wav_rms = measure_wav_rms(CosmosDeck::EngineMode::Cosmos);
        const float smr_wav_rms = measure_wav_rms(CosmosDeck::EngineMode::Smear);
        const float wav_db_diff = 20.0f * std::log10(smr_wav_rms / std::max(cos_wav_rms, 1e-6f));

        // Full-loop Cosmos -> Smear Melt-In loudness & second-derivative click check
        da.clear();
        da.set_engine_mode(CosmosDeck::EngineMode::Cosmos, true);
        da.set_length_scale(CosmosDeck::LengthScale::Medium);
        da.set_size_norm(0.50f);
        da.set_blur_norm(0.50f);
        da.set_feedback_norm(1.0f);
        da.set_dry_wet_norm(1.0f);
        da.set_grit_on(false);
        const float mf[3] = { 261.63f, 329.63f, 392.0f };
        fill_chord(da.line(0).raw(), kSR * 2, mf, 3, 0.40f);
        da.finalize_loaded_wav(kSR * 2, false);
        double cos_sq = 0.0;
        size_t cos_n = 0;
        for (size_t s = 0; s < kSR; s += blk) {
            core.process(in_ptrs, out_ptrs, blk);
            for (size_t i = 0; i < blk; ++i) {
                cos_sq += 0.5 * (double(out_l[i]) * out_l[i] + double(out_r[i]) * out_r[i]);
                ++cos_n;
            }
        }
        const float cos_pre_rms = static_cast<float>(std::sqrt(cos_sq / double(cos_n)));

        float prev1 = out_l[blk - 1], prev2 = out_l[blk - 2];
        float melt_max_d2 = 0.0f;
        double melt_sq = 0.0;
        size_t melt_n = 0;
        da.set_engine_mode(CosmosDeck::EngineMode::Smear, false);
        for (size_t s = 0; s < kSR * 3; s += blk) {
            core.process(in_ptrs, out_ptrs, blk);
            for (size_t i = 0; i < blk; ++i) {
                const float d2 = std::fabs(out_l[i] - 2.0f * prev1 + prev2);
                melt_max_d2 = std::max(melt_max_d2, d2);
                prev2 = prev1;
                prev1 = out_l[i];
                if (s >= kSR + kSR / 2) { // Steady post-Melt-In cloud (1.5..3.0 s)
                    melt_sq += 0.5 * (double(out_l[i]) * out_l[i] + double(out_r[i]) * out_r[i]);
                    ++melt_n;
                }
            }
        }
        const float melt_post_rms = static_cast<float>(std::sqrt(melt_sq / double(melt_n)));
        const float melt_db_diff  = 20.0f * std::log10(melt_post_rms / std::max(cos_pre_rms, 1e-6f));

        std::printf("Smear Loudness Parity: WAV(Cos=%.4f Smr=%.4f %+.2f dB) | MeltIn(Cos=%.4f->Smr=%.4f %+.2f dB, max_d2=%.5f)\n",
                    cos_wav_rms, smr_wav_rms, wav_db_diff, cos_pre_rms, melt_post_rms, melt_db_diff, melt_max_d2);
        assert(std::fabs(wav_db_diff) < 3.0f);
        assert(std::fabs(melt_db_diff) < 3.0f);
        assert(melt_max_d2 < 0.01f);
        std::printf("[PASS] Smear loudness parity & click-free Melt-In attack verified.\n");
    }

    std::printf("\nAll spotykach-cosmos DSP verification tests PASSED!\n");
    return 0;
}
