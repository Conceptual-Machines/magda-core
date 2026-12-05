declare name "MagdaCompressor";
declare description "Clean stereo feed-forward compressor with peak/RMS detection, soft knee, stereo link, sidechain high-pass, parallel mix, and output safety limiting.";
declare license "GPL-3.0";
declare version "1.0";

import("stdfaust.lib");
msm = library("magda_smoothing.lib");

// ============================================================================
// User controls
// ============================================================================

// idx values are 1-based: idx 0 is reserved for the host-side Engine slot
// (Clean / Glue), which lives in the wrapper, not in any DSP.
thresholdDb = hslider("Threshold [unit:dB] [idx:1]", -18.0, -60.0, 0.0, 0.1)
              : msm.smooth(ba.tau2pole(0.02));
ratio = hslider("Ratio [scale:log] [scaleAnchor:4] [idx:2]", 4.0, 1.0, 50.0, 0.01)
        : msm.smooth(ba.tau2pole(0.02));
// Unsmoothed: both feed ba.tau2pole, i.e. exp(-1/(tau*SR)), inside the
// detector's one-pole. Those are time constants rather than gains - a
// block-rate step changes how fast the detector moves, not the level it
// outputs.
attackMs = hslider("Attack [unit:ms] [scale:log] [scaleAnchor:10] [idx:3]",
                   10.0, 0.1, 200.0, 0.1);
releaseMs = hslider("Release [unit:ms] [scale:log] [scaleAnchor:100] [idx:4]",
                    120.0, 5.0, 1000.0, 1.0);
kneeDb = hslider("Knee [unit:dB] [idx:5]", 6.0, 0.0, 24.0, 0.1)
         : msm.smooth(ba.tau2pole(0.02));
makeupDb = hslider("Makeup [unit:dB] [idx:6]", 0.0, 0.0, 24.0, 0.1)
           : msm.smooth(ba.tau2pole(0.02));
mix = hslider("Mix [idx:7]", 1.0, 0.0, 1.0, 0.001)
      : msm.smooth(ba.tau2pole(0.02));
// Smoothed as a linear gain rather than in dB, so pow() stays at control rate.
outputDbRaw = hslider("Output [unit:dB] [idx:8]", 0.0, -24.0, 12.0, 0.1);
detector = nentry("Detector [idx:9] [style:menu{'Peak':0;'RMS':1}]",
                  0, 0, 1, 1);
link = hslider("Link [idx:10]", 1.0, 0.0, 1.0, 0.001)
       : msm.smooth(ba.tau2pole(0.02));
// Unsmoothed: drives the bilinear tan() in the detector high-pass.
sidechainHpfHz = hslider("SC HPF [unit:Hz] [scale:log] [scaleAnchor:120] [idx:11]",
                         20.0, 20.0, 500.0, 1.0);
autogain = nentry("Autogain [idx:14] [style:menu{'Off':0;'On':1}]",
                  0, 0, 1, 1);
useSidechain = nentry("Use Sidechain [hidden:1] [idx:63]", 0, 0, 1, 1);

// ============================================================================
// DSP
// ============================================================================

db2lin(db) = pow(10.0, db / 20.0);

attackS = max(0.0001, attackMs * 0.001);
releaseS = max(0.001, releaseMs * 0.001);
strength = 1.0 - (1.0 / max(1.0, ratio));

// The detector path is filtered, but the audio path remains full-band.
detectorPre(x) = x : fi.highpass(1, sidechainHpfHz);

softLimit(x) = ma.tanh(x * 0.75) / ma.tanh(0.75);

square(x) = x * x;

gainDbFromLevel(levelDb) =
    select3((levelDb > (thresholdDb - kneeDb * 0.5))
            + (levelDb > (thresholdDb + kneeDb * 0.5)),
            0.0,
            -strength * square(levelDb - thresholdDb + kneeDb * 0.5)
                / (2.0 * max(ma.EPSILON, kneeDb)),
            -strength * (levelDb - thresholdDb));

peakGainDb(x) = x
    : detectorPre
    : abs
    : si.lag_ud(attackS, releaseS)
    : max(ma.EPSILON)
    : ba.linear2db
    : gainDbFromLevel;

rmsGainDb(x) = x
    : detectorPre
    : square
    : si.lag_ud(attackS, releaseS)
    : max(ma.EPSILON)
    : pow(0.5)
    : ba.linear2db
    : gainDbFromLevel;

detectorGainDb(x) = peakGainDb(x) * (1.0 - detector) + rmsGainDb(x) * detector;
linkedGainDbL(l, r) = detectorGainDb(l) * (1.0 - link)
                      + min(detectorGainDb(l), detectorGainDb(r)) * link;
linkedGainDbR(l, r) = detectorGainDb(r) * (1.0 - link)
                      + min(detectorGainDb(l), detectorGainDb(r)) * link;

internalWetL(l, r) = l * db2lin(linkedGainDbL(l, r));
internalWetR(l, r) = r * db2lin(linkedGainDbR(l, r));
externalWetL(l, sc) = l * db2lin(detectorGainDb(sc));
externalWetR(r, sc) = r * db2lin(detectorGainDb(sc));

compress(l, r, sc) = internalWetL(l, r) * (1.0 - useSidechain)
                     + externalWetL(l, sc) * useSidechain,
                     internalWetR(l, r) * (1.0 - useSidechain)
                     + externalWetR(r, sc) * useSidechain;

// Autogain compensates for compression-induced loss assuming peak signal
// at 0 dBFS: makeup = -(threshold * (1 - 1/ratio)). Added on top of the
// user's Makeup so the manual knob still works.
// 0 - x, never -(x): Faust reads -(x) as _ - x, an input that took the key's place.
autogainDb = autogain * (0.0 - thresholdDb * (1.0 - (1.0 / max(1.0, ratio))));

// Output is smoothed as a linear gain so its pow() sits at control rate.
// Makeup is deliberately left alone: the same treatment there moved the
// settled output by 4%, which is far past rounding and was not explained, so
// it is not worth the one call it would save.
outputGain = db2lin(outputDbRaw) : msm.smooth(ba.tau2pole(0.02));

// Soft-limit acts as a safety ceiling on the compressed + makeup signal;
// Output gain is applied AFTER so the user-facing Output knob isn't
// gated by the limiter (pre-fix, +12 dB Output only achieved ~+4 dB
// actual because the tanh-style softLimit clamped everything).
channelBlend(dry, wet) =
    softLimit((dry * (1.0 - mix) + wet * mix) * db2lin(makeupDb + autogainDb))
    * outputGain;

wetL(l, r, sc) = compress(l, r, sc) : _, !;
wetR(l, r, sc) = compress(l, r, sc) : !, _;

process(l, r, sc) = channelBlend(l, wetL(l, r, sc)), channelBlend(r, wetR(l, r, sc));
