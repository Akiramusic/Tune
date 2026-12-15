#include "../Source/PsolaHybridTransition.h"

#include <cmath>
#include <cstdint>
#include <iostream>
#include <limits>

namespace {
bool check(bool condition, const char* message) {
    if (!condition)
        std::cerr << "FAILED: " << message << '\n';
    return condition;
}

spirit::PsolaMarkQuality goodQuality(float confidence = 0.95f) {
    spirit::PsolaMarkQuality value;
    value.accepted = true;
    value.rejection = spirit::PsolaMarkRejectReason::none;
    value.motion = spirit::PsolaMarkMotion::stable;
    value.confidence = confidence;
    return value;
}

spirit::PsolaHybridWeights advance(spirit::PsolaHybridTransition& transition,
                                   std::uint32_t samples) {
    spirit::PsolaHybridWeights weights;
    for (std::uint32_t i = 0; i < samples; ++i)
        weights = transition.advanceSample();
    return weights;
}
}

int main() {
    bool ok = true;
    spirit::PsolaHybridTransition transition;
    ok &= check(!transition.prepare(0.0), "rejects an invalid sample rate");
    ok &= check(transition.prepare(48000.0, 4, 2, 20.0f, 10.0f),
                "prepares for the host rate and configured transition times");

    const auto quality = goodQuality();
    for (int i = 0; i < 8; ++i) {
        ok &= check(transition.observe(quality, true, 0.0f, true, false, true),
                    "observes a quality frame while latency is not aligned");
    }
    ok &= check(transition.targetBlendAmount() == 0.0f,
                "PSOLA cannot enter before latency alignment is verified");

    for (int i = 0; i < 8; ++i)
        transition.observe(quality, true, 0.0f, true, true, false);
    ok &= check(transition.targetBlendAmount() == 0.0f,
                "PSOLA cannot enter before phase compatibility is verified");

    auto borderline = quality;
    borderline.confidence = 0.61f;
    for (int i = 0; i < 5; ++i)
        transition.observe(borderline, true, 0.0f, true, true, true);
    ok &= check(transition.targetBlendAmount() == 0.0f,
                "confidence below the entry threshold cannot arm PSOLA");

    for (int i = 0; i < 5; ++i)
        transition.observe(quality, false, 0.0f, true, true, true);
    ok &= check(transition.targetBlendAmount() == 0.0f,
                "unvoiced frames cannot arm PSOLA");

    for (int i = 0; i < 3; ++i)
        transition.observe(quality, true, 0.0f, true, true, true);
    ok &= check(transition.targetBlendAmount() == 0.0f,
                "entry requires consecutive high-quality voiced frames");
    transition.observe(quality, true, 0.0f, true, true, true);
    ok &= check(transition.targetBlendAmount() == 1.0f,
                "the fourth consecutive good frame arms PSOLA");

    const auto halfway = advance(transition, 480);
    ok &= check(std::abs(halfway.psola - 0.5f) < 0.002f,
                "the 20 ms transition reaches its midpoint after 10 ms");
    ok &= check(std::abs(halfway.signalsmith + halfway.psola - 1.0f) < 1.0e-6f,
                "the two path gains always sum to unity");
    ok &= check(halfway.mode == spirit::PsolaHybridMode::transitioningToPsola,
                "the controller reports an in-progress PSOLA transition");

    const auto fullPsola = advance(transition, 480);
    ok &= check(fullPsola.psola == 1.0f && fullPsola.signalsmith == 0.0f,
                "the transition completes at unity PSOLA gain");
    ok &= check(fullPsola.mode == spirit::PsolaHybridMode::psolaActive,
                "the controller reports PSOLA only after the ramp completes");

    // One weak frame is tolerated; two consecutive weak frames request a
    // controlled fade to Signalsmith rather than switching on a single glitch.
    auto weak = quality;
    weak.accepted = false;
    transition.observe(weak, true, 0.0f, true, true, true);
    ok &= check(transition.targetBlendAmount() == 1.0f,
                "one poor analysis frame does not chatter the path selector");
    transition.observe(weak, true, 0.0f, true, true, true);
    ok &= check(transition.targetBlendAmount() == 0.0f,
                "two consecutive failed frames request the Signalsmith fallback");
    const auto exitMidpoint = advance(transition, 240);
    ok &= check(std::abs(exitMidpoint.psola - 0.5f) < 0.003f,
                "the fallback uses a 10 ms complementary fade");
    // One good frame during an exit cannot reverse the pending fade.
    transition.observe(quality, true, 0.0f, true, true, true);
    ok &= check(transition.targetBlendAmount() == 0.0f,
                "a single recovered frame cannot reverse an active fallback");
    const auto signalsmith = advance(transition, 240);
    ok &= check(signalsmith.psola == 0.0f && signalsmith.signalsmith == 1.0f,
                "the fallback ramp completes without a gain discontinuity");

    // Vibrato and portamento are explicitly eligible; complex motion is not.
    auto vibrato = quality;
    vibrato.motion = spirit::PsolaMarkMotion::vibratoLike;
    for (int i = 0; i < 4; ++i)
        transition.observe(vibrato, true, 0.0f, true, true, true);
    ok &= check(transition.targetBlendAmount() == 1.0f,
                "good vibrato is eligible for PSOLA");
    advance(transition, 960);
    transition.observe(quality, true, 0.90f, true, true, true);
    ok &= check(transition.targetBlendAmount() == 0.0f,
                "a strong transient forces a return to Signalsmith");
    advance(transition, 480);

    auto portamento = quality;
    portamento.motion = spirit::PsolaMarkMotion::portamentoLike;
    for (int i = 0; i < 4; ++i)
        transition.observe(portamento, true, 0.0f, true, true, true);
    ok &= check(transition.targetBlendAmount() == 1.0f,
                "smooth portamento-like motion is eligible for PSOLA");
    const auto portamentoBlend = advance(transition, 960);
    ok &= check(portamentoBlend.psola == 1.0f,
                "portamento reaches the PSOLA path after its guarded fade-in");
    transition.observe(weak, true, 0.0f, true, true, true);
    transition.observe(weak, true, 0.0f, true, true, true);
    advance(transition, 480);

    auto complex = quality;
    complex.motion = spirit::PsolaMarkMotion::complex;
    for (int i = 0; i < 6; ++i)
        transition.observe(complex, true, 0.0f, true, true, true);
    ok &= check(transition.targetBlendAmount() == 0.0f,
                "complex pitch-mark motion stays on Signalsmith");

    // Renderer loss is an emergency, not a normal fade: stale/unavailable
    // PSOLA samples are never consumed by the mixer.
    for (int i = 0; i < 4; ++i)
        transition.observe(quality, true, 0.0f, true, true, true);
    advance(transition, 960);
    transition.observe(quality, true, 0.0f, false, true, true);
    ok &= check(transition.blendAmount() == 0.0f
                    && transition.targetBlendAmount() == 0.0f,
                "unexpected renderer loss immediately disables the invalid branch");

    // A transport jump clears all transition state so marks from separate
    // timelines can never be crossfaded together.
    for (int i = 0; i < 4; ++i)
        transition.observe(quality, true, 0.0f, true, true, true);
    advance(transition, 960);
    transition.observe(quality, true, 0.0f, true, true, true, false);
    ok &= check(transition.blendAmount() == 0.0f
                    && transition.targetBlendAmount() == 0.0f,
                "a transport discontinuity flushes the PSOLA contribution");

    const auto& stats = transition.stats();
    ok &= check(stats.latencyMisaligned > 0 && stats.phaseIncompatible > 0,
                "alignment rejections are counted");
    ok &= check(stats.enteredPsola >= 3 && stats.returnedToSignalsmith >= 2,
                "path transitions are counted");
    ok &= check(stats.transientExits == 1 && stats.emergencyFallbacks >= 2,
                "transient and emergency fallbacks are diagnosed");

    const spirit::PsolaHybridWeights unity { 0.25f, 0.75f,
        spirit::PsolaHybridMode::transitioningToPsola };
    ok &= check(std::abs(spirit::PsolaHybridTransition::mixSample(1.0f, 1.0f, unity) - 1.0f)
                    < 1.0e-6f,
                "complementary gains do not boost identical correlated samples");
    ok &= check(std::isfinite(spirit::PsolaHybridTransition::mixSample(
                    std::numeric_limits<float>::quiet_NaN(), 0.5f, unity)),
                "the sample mixer safely sanitizes non-finite path samples");

    if (!ok)
        return 1;
    std::cout << "SPIRIT TUNE hybrid transition tests passed\n";
    return 0;
}
