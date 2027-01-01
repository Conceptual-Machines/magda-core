declare name "MagdaTransient";
declare description "Stereo transient shaper: level-independent attack and sustain gain, with a soft clip guard.";
declare license "GPL-3.0";
declare version "1.0";

import("stdfaust.lib");
msm = library("magda_smoothing.lib");

attack   = hslider("Attack [unit:%] [idx:0]", 0.0, -100.0, 100.0, 0.1) / 100.0 : msm.smooth(ba.tau2pole(0.02));
sustain  = hslider("Sustain [unit:%] [idx:1]", 0.0, -100.0, 100.0, 0.1) / 100.0 : msm.smooth(ba.tau2pole(0.02));
// Unsmoothed: a time constant, not a gain.
speedMs  = hslider("Speed [unit:ms] [scale:log] [scaleAnchor:20] [idx:2]", 20.0, 2.0, 100.0, 0.1);
// Smoothed in dB, over a symmetric range: 0 dB stays exactly 0, so the neutral device passes its input bit for bit.
outputDb = hslider("Output [unit:dB] [idx:3]", 0.0, -24.0, 24.0, 0.1) : msm.smooth(ba.tau2pole(0.02));
mix      = hslider("Mix [idx:4]", 1.0, 0.0, 1.0, 0.001) : msm.smooth(ba.tau2pole(0.02));
guard    = nentry("Clip Guard [idx:5] [style:menu{'Off':0;'On':1}]", 0, 0, 1, 1) : msm.smooth(ba.tau2pole(0.02));

db2lin(db) = pow(10.0, db / 20.0);

attackRangeDb  = 15.0;
sustainRangeDb = 24.0;
silence = 0.000001;

// The hold spans half a cycle at 30 Hz, so a steady bass note reads as a steady level.
holdSamples = int(min(4095.0, ma.SR / 60.0));
level(l, r) = max(abs(l), abs(r)) : ba.slidingMax(holdSamples, 4096)
            : si.lag_ud(0.0, 0.01) : max(silence);

// Rises over the Speed time and falls with the level.
riseFollower(x) = x : (follow ~ _) with { follow(y, in) = min(in, y + (in - y) * (1.0 - ba.tau2pole(speedMs * 0.001))) : max(silence); };
// Rises with the level and falls slowly.
fallFollower(x) = x : (follow ~ _) with { follow(y, in) = max(in, y + (in - y) * (1.0 - ba.tau2pole(0.4))); };

// Both are ratios of one level to another, 0 to 1, so the input's own level cancels out.
attackPart(x)  = 1.0 - riseFollower(x) / x;
sustainPart(x) = 1.0 - x / fallFollower(x);

// 0.5 ms takes the click off the onset step.
declick = si.smooth(ba.tau2pole(0.0005));
attackDb(x)  = attack * attackRangeDb * attackPart(x) : declick;
sustainDb(x) = sustain * sustainRangeDb * sustainPart(x) : declick;

// Linear up to the knee, then bends to a ceiling of 0 dBFS.
knee = 0.7;
softClip(x) = select2(abs(x) > knee, x, ma.signum(x) * (knee + (1.0 - knee) * ma.tanh((abs(x) - knee) / (1.0 - knee))));

// The last two outputs are what the faceplate draws.
process(l, r) = channel(l), channel(r), aDb, sDb
with {
    lev = level(l, r);
    aDb = attackDb(lev);
    sDb = sustainDb(lev);
    g = db2lin(aDb + sDb);
    channel(x) = (x + mix * x * (g - 1.0)) * db2lin(outputDb) <: _ * (1.0 - guard) + softClip * guard;
};
