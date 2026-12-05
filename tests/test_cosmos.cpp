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

    CosmosCore core;
    CosmosCore::Params p{};
    p.sample_rate = float(kSR);
    for (size_t i = 0; i < kTotalLines; ++i) p.line_bufs[i] = line_bufs[i].data();
    p.line_capacity = kLineCap;
    for (size_t i = 0; i < kDecksCount; ++i) p.hall_bufs[i] = hall_bufs[i].data();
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
        for (size_t s = 0; s < kSR * 10; s += blk) {
            core.process(in_ptrs, out_ptrs, blk);
            rec_l.insert(rec_l.end(), out_l.begin(), out_l.end());
            rec_r.insert(rec_r.end(), out_r.begin(), out_r.end());
        }

        const float late_220 = freq_mag(rec_l.data() + kSR * 8, kSR * 2, 220.0f);
        const float late_880 = freq_mag(rec_l.data() + kSR * 8, kSR * 2, 880.0f);
        std::printf("Palimpsest after 10s decay: 220Hz(A)=%.4f, 880Hz(B)=%.4f, VCA=%.4f\n",
                    late_220, late_880, core.palimpsest_vca());
        assert(late_220 < early_220 * 0.75f);
        assert(late_880 > 0.04f);
        assert(core.palimpsest_vca() > 0.25f);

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

    std::printf("\nAll spotykach-cosmos DSP verification tests PASSED!\n");
    return 0;
}
