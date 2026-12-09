// PluginProcessor.h — FreeSurround VST3. Supports multiple output
// channel configurations ("Tier 1": stereo+LFE, 4.1, 5.1, 6.1, and 7.1's
// three variants), matching what the original foo_dsp_fsurround Foobar2000
// component offered, reintroduced here after being deliberately scoped
// down to fixed 5.1 during the initial rebuild.
//
// Design choice, and why: rather than have the plugin try to drive bus-
// layout changes itself (risky, host-dependent -- see juce_channel_sets.h),
// this plugin declares support for several possible output layouts and
// passively detects + adapts to whichever one the host negotiates via its
// own normal channel-count/routing configuration (a standard, reliable
// mechanism every VST3 host supports, since many real plugins offer
// multiple I/O configs this way). The one exception is 5.1 vs. its
// "Legacy" transform variant: those two use IDENTICAL channel positions
// (verified directly against FreeSurround's own channel lists), so
// switching between them is genuinely just an internal algorithm choice,
// safely exposed as an ordinary real-time plugin parameter. The three 7.1
// variants, by contrast, use different physical channel types (side vs.
// rear vs. front-center-left/right) and are NOT interchangeable via a
// parameter -- they're separate bus layouts, selected the same way as
// choosing between 5.1 and 7.1 in the first place.
//
// Bass management, output remapping to Windows-standard channel order,
// and arbitrary-host-block-size buffering are all handled by
// FreeSurroundAdapter, unchanged from the version already validated for
// 5.1 -- this file only adds the multi-layout wiring on top.
#pragma once
#include <JuceHeader.h>
#include "freesurround_adapter.h"
#include "juce_channel_sets.h"
#include <vector>
#include <cmath>
#include <atomic>

// The channel_setup options this plugin exposes as distinct output bus
// layouts (Tier 1 -- see juce_channel_sets.h for scope rationale).
static const channel_setup kSupportedSetups[] = {
    cs_stereo, cs_4point1, cs_5point1, cs_6point1,
    cs_7point1, cs_7point1_panorama, cs_7point1_tricenter
};

class RetroSurroundProcessor : public juce::AudioProcessor
{
public:
    RetroSurroundProcessor()
        : AudioProcessor(BusesProperties()
              .withInput("Input", juce::AudioChannelSet::stereo(), true)
              .withOutput("Output", buildChannelSetFor(cs_5point1), true))
    {
        addParameter(centerImage = new juce::AudioParameterFloat(
            "centerImage", "Center Image", 0.0f, 1.0f, 1.0f));
        addParameter(frontSeparation = new juce::AudioParameterFloat(
            "frontSeparation", "Front Separation", 0.0f, 3.0f, 1.0f));
        addParameter(rearSeparation = new juce::AudioParameterFloat(
            "rearSeparation", "Rear Separation", 0.0f, 3.0f, 1.0f));
        addParameter(circularWrap = new juce::AudioParameterFloat(
            "circularWrap", "Circular Wrap", 0.0f, 360.0f, 90.0f));
        addParameter(shift = new juce::AudioParameterFloat(
            "shift", "Shift", -1.0f, 1.0f, 0.0f));
        addParameter(depth = new juce::AudioParameterFloat(
            "depth", "Depth", 0.0f, 5.0f, 1.0f));
        addParameter(focus = new juce::AudioParameterFloat(
            "focus", "Focus", -1.0f, 1.0f, 0.0f));
        addParameter(lowCutoffHz = new juce::AudioParameterFloat(
            "lowCutoffHz", "Bass Crossover Low (Hz)", 20.0f, 500.0f, 40.0f));
        addParameter(highCutoffHz = new juce::AudioParameterFloat(
            "highCutoffHz", "Bass Crossover High (Hz)", 20.0f, 500.0f, 90.0f));
        addParameter(bassRedirection = new juce::AudioParameterBool(
            "bassRedirection", "Bass Redirection", false));
        addParameter(rearCoherence = new juce::AudioParameterFloat(
            "rearCoherence", "Rear Coherence", 0.0f, 1.0f, 0.0f));
        addParameter(legacyTransform = new juce::AudioParameterBool(
            "legacyTransform", "5.1: Use Legacy Transform", false));
        // Added last so existing parameter indices keep their meaning.
        addParameter(fftSize = new juce::AudioParameterChoice(
            "fftSize", "FFT Size", juce::StringArray{ "1024", "2048", "4096" }, kDefaultFftChoice));
        addParameter(autoSurround = new juce::AudioParameterBool(
            "autoSurround", "Auto: Keep Real Surround", false));
        addParameter(autoHold = new juce::AudioParameterChoice(
            "autoHold", "Auto: Hold Surround", juce::StringArray{ "2 s", "Whole stream" }, 0));
    }

    // Index into the "FFT Size" choices; 4096 is what the foobar2000
    // FreeSurround component uses.
    static constexpr int kDefaultFftChoice = 2;

    // --- Bus layout: stereo in, paired with any of the Tier 1 output
    // configurations. The host negotiates which one based on the track's
    // channel count / routing setup -- see prepareToPlay() for how the
    // plugin detects and adapts to whichever one was chosen. ---
    // Accept output layouts by CHANNEL COUNT (3/5/6/7/8), not exact
    // channel-type match. The stricter, exact-type version worked in
    // Reaper but reportedly failed against Equalizer APO's VST bridge --
    // most likely because a non-JUCE host negotiates layouts by asking
    // for "N channels" directly rather than JUCE's typed channel-set
    // matching, so the stricter check rejected every option except
    // whichever one happened to match exactly, leaving the plugin stuck
    // on its default (5.1). This is more permissive by design: some hosts
    // may present a layout whose exact channel types differ slightly from
    // what a given channel_setup nominally uses, but the count-based match
    // combined with detectNegotiatedSetup()'s identity-based channel
    // mapping still produces a musically-correct result.
    //
    // The input is stereo, or as many channels as the output: Auto mode
    // needs the whole multichannel stream to tell real surround content
    // from stereo in a multichannel stream (browsers open their streams
    // with the device's channel count and leave the extra channels silent).
    // Only the first two input channels are decoded either way.
    bool isBusesLayoutSupported(const BusesLayout& layouts) const override
    {
        int n = layouts.getMainOutputChannelSet().size();
        if (!(n == 3 || n == 5 || n == 6 || n == 7 || n == 8))
            return false;
        const auto in = layouts.getMainInputChannelSet();
        return in == juce::AudioChannelSet::stereo() || in.size() == n;
    }

    void prepareToPlay(double sampleRate, int samplesPerBlock) override
    {
        lastSampleRate = sampleRate;
        lastBlockSize = samplesPerBlock;
        currentSetup = detectNegotiatedSetup();
        preferredSetup = currentSetup;
        rebuildForSetup(currentSetup, sampleRate, samplesPerBlock);
    }

    // Actively requests a channel configuration change, rather than just
    // waiting for the host to offer one -- needed because some VST3 hosts
    // (confirmed: a non-JUCE host's VST bridge) don't reliably surface or
    // negotiate the passive multi-layout declaration used elsewhere in
    // this file, so there's no in-plugin way to change configuration
    // without this. More host-dependent than the passive approach: some
    // hosts honor setBusesLayout() + updateHostDisplay() smoothly, some
    // don't. Returns false if the host rejects the new layout outright.
    bool requestChannelSetup(channel_setup newSetup)
    {
        // A smaller setup on a bus that already has all of its speakers
        // (4.1 or 2.1 on the device's 5.1/7.1) keeps that bus: the setup
        // decodes into its own speakers and the others stay silent. Hosts
        // that place plug-in outputs on device channels by index (older
        // Equalizer APO versions, many DAWs) then still put every channel
        // on the right speaker. With a 5-channel 4.1 bus they put LFE in
        // the center and the right surround in the rear left, and left the
        // rear right silent.
        if (busCarriesSetup(getBus(false, 0)->getCurrentLayout(), newSetup)) {
            preferredSetup = newSetup;
            rebuildForSetup(newSetup, lastSampleRate, lastBlockSize);
            updateHostDisplay();
            return true;
        }
        auto layout = getBusesLayout();
        layout.outputBuses.getReference(0) = buildChannelSetFor(newSetup);
        if (!checkBusesLayoutSupported(layout)) return false;
        if (!setBusesLayout(layout)) return false;
        // Some hosts accept a channel count but substitute their own
        // channel set. A named RetroSurround layout must only be reported
        // as selected when the exact speaker arrangement was accepted.
        if (getBus(false, 0)->getCurrentLayout() != buildChannelSetFor(newSetup)) {
            currentSetup = detectNegotiatedSetup();
            preferredSetup = currentSetup;
            rebuildForSetup(currentSetup, lastSampleRate, lastBlockSize);
            return false;
        }
        preferredSetup = newSetup;
        rebuildForSetup(newSetup, lastSampleRate, lastBlockSize);
        updateHostDisplay();
        return true;
    }

    private:
    void rebuildForSetup(channel_setup setup, double sampleRate, int samplesPerBlock)
    {
        // Internal FreeSurround block size, scaled to sample rate.
        //
        // Bass management (LFE) is handled via a dedicated time-domain
        // crossover (see freesurround_adapter.h), not FreeSurround's own
        // internal FFT-bin-based bass redirection, which needs the bass
        // frequency range to span at least a couple of whole bins to work
        // at all. That's a separate, already-fixed problem from what
        // this block size actually governs now.
        //
        // This value was previously reduced from 1024 to 128 in an
        // attempted latency optimization, believed at the time to be
        // safe based on a test that only measured slow block-to-block
        // envelope drift for a mid-frequency tone. That test missed real,
        // injected harmonic/sideband distortion happening WITHIN each
        // block for genuine bass-range content -- confirmed directly via
        // proper FFT analysis: at N=128, a 40Hz tone showed ~12% sideband
        // energy relative to its fundamental (a 60Hz tone: ~9%; 80Hz:
        // ~6%), which is real, audible distortion, not a measurement
        // artifact -- exactly the "robotic"/buzzing quality reported.
        // That distortion doesn't fall to a clean level until N=1024;
        // even N=768 still measurably fails at 20Hz specifically. 1024 is
        // therefore reverted to its original value, scaled proportionally
        // to sample rate as before so frequency resolution (and hence
        // this same correctness) holds at any rate, not just 48kHz.
        //
        // Built into LOCAL state first (no lock needed -- nothing else
        // can see these objects yet), then swapped into the real members
        // under adapterLock as one short operation. This keeps the lock
        // held only for the swap itself, not for construction (which
        // allocates and does real work), while still guaranteeing
        // processBlock() on the audio thread never sees a half-updated or
        // concurrently-destroyed adapter.
        unsigned newInternalBlockSize = computeInternalBlockSize(sampleRate, fftSize->getIndex(), samplesPerBlock);
        auto newAdapter = std::make_unique<FreeSurroundAdapter>(samplesPerBlock, setup, newInternalBlockSize);
        newAdapter->setSampleRate(sampleRate);
        newAdapter->setCenterImage(centerImage->get());
        newAdapter->setFrontSeparation(frontSeparation->get());
        newAdapter->setRearSeparation(rearSeparation->get());
        newAdapter->setCircularWrap(circularWrap->get());
        newAdapter->setShift(shift->get());
        newAdapter->setDepth(depth->get());
        newAdapter->setFocus(focus->get());
        newAdapter->setLowCutoffHz(lowCutoffHz->get());
        newAdapter->setHighCutoffHz(highCutoffHz->get());
        newAdapter->setBassRedirection(bassRedirection->get());
        newAdapter->setRearCoherence(rearCoherence->get());

        const int newLatency = newAdapter->latencySamples();
        unsigned newNumOutputChannels = newAdapter->numChannels();
        std::vector<std::vector<float>> newScratchOut(newNumOutputChannels, std::vector<float>(size_t(samplesPerBlock), 0.0f));

        // Do NOT assume JUCE's bus channel order matches the adapter's
        // output order positionally -- channelSetWithChannels() may order
        // channels by JUCE's own internal enum ordinal rather than
        // construction order, and assuming otherwise is exactly the class
        // of bug already fixed once in this project (FreeSurround's native
        // order vs. Windows-standard order). Instead, match by channel
        // IDENTITY where possible: for each JUCE buffer channel index,
        // find which of the adapter's channels is the same physical
        // position. If the host presents a channel type this plugin
        // doesn't recognize (e.g. a generic/discrete type from a non-JUCE
        // host that doesn't use JUCE's canonical channel labels), fall
        // back to POSITIONAL correspondence for that one slot rather than
        // defaulting to channel 0 -- the adapter's own output order is
        // already Windows-standard by construction, so position j is a
        // reasonable assumption when identity can't be determined, and
        // far safer than silently duplicating Front Left onto every
        // unmatched channel.
        // A bus channel with a known speaker type that this setup does not
        // produce (the center of a 5.1 bus carrying 4.1) stays silent.
        auto layout = getBus(false, 0)->getCurrentLayout();
        const bool padded = busCarriesSetup(layout, setup);
        const unsigned busChannels = unsigned(juce::jmax(layout.size(), int(newNumOutputChannels)));
        std::vector<int> newBufferToAdapterChannel(busChannels, -1);
        for (unsigned j = 0; j < busChannels; j++) {
            auto wantedType = busSpeaker(layout, layout.getTypeOfChannel(int(j)));
            int found = -1;
            for (unsigned k = 0; k < newNumOutputChannels; k++) {
                if (juceChannelTypeFor(newAdapter->channelAt(k)) == wantedType) { found = int(k); break; }
            }
            if (found < 0 && !(padded && isKnownSpeaker(wantedType)) && j < newNumOutputChannels) found = int(j);
            newBufferToAdapterChannel[j] = found;
        }

        // Auto mode passes each input channel to the output channel of the
        // same speaker (by position when the type is unknown).
        const auto inLayout = getBus(true, 0)->getCurrentLayout();
        const int inChannels = inLayout.size();
        std::vector<int> newPassMap(size_t(layout.size()), -1);
        for (int j = 0; j < layout.size(); j++) {
            int src = inLayout.getChannelIndexForType(layout.getTypeOfChannel(j));
            if (src < 0 && j < inChannels) src = j;
            newPassMap[size_t(j)] = src;
        }

        {
            const juce::ScopedLock sl(adapterLock);
            currentSetup = setup;
            internalBlockSize = newInternalBlockSize;
            adapter = std::move(newAdapter);
            numOutputChannels = newNumOutputChannels;
            scratchL.assign(size_t(samplesPerBlock), 0.0f);
            scratchR.assign(size_t(samplesPerBlock), 0.0f);
            scratchOut = std::move(newScratchOut);
            scratchOutPtrs.assign(numOutputChannels, nullptr);
            bufferToAdapterChannel = std::move(newBufferToAdapterChannel);
            passMap = std::move(newPassMap);
            resetPassThrough(inChannels, newLatency, samplesPerBlock);
        }
        setLatencySamples(newLatency);
    }

    // Auto mode: the multichannel input, delayed by the decoder's latency
    // so both paths stay aligned and switching between them only fades.
    // The delay line is one sample longer than the delay: each sample is
    // written before the sample `delay` frames older is read back.
    void resetPassThrough(int inChannels, int delay, int hostBlock)
    {
        passDelay = juce::jmax(0, delay);
        passRing.assign(size_t(juce::jmax(0, inChannels)), std::vector<float>(size_t(passDelay) + 1, 0.0f));
        passOut.assign(passRing.size(), std::vector<float>(size_t(juce::jmax(1, hostBlock)), 0.0f));
        directOut.assign(passRing.size(), std::vector<float>(size_t(juce::jmax(1, hostBlock)), 0.0f));
        passWrite = 0;
        surroundHold = 0;
        passGain = 0.0f;
        directGain = 0.0f;
        locked = false;
        silentRun = 0;
        passingThrough = false;
        lockedThrough = false;
    }

    // Any sample above about -100 dBFS outside the front pair counts as
    // surround content. Exact silence is what Windows and browsers put in
    // the extra channels of a stereo source; the margin tolerates dither.
    static constexpr float kSurroundThreshold = 1.0e-5f;
    static constexpr double kSurroundHoldSeconds = 2.0;
    static constexpr double kFadeSeconds = 0.02;
    // "Whole stream" hold: a stream that has carried real surround once
    // (a game, a movie) stays passed through until all its channels have
    // been silent this long, which is when the app has stopped playing.
    static constexpr double kReleaseSilenceSeconds = 10.0;

    // Fades the delayed input in while surround content is present (and
    // out again after it has been gone for kSurroundHoldSeconds), mixing
    // it with the decoded output already in `buffer`.
    //
    // A locked stream ("Whole stream" hold) then also drops the decoder's
    // delay: once the delayed input has fully replaced the decoded output,
    // it crossfades to the undelayed input. That skips the delay's worth
    // of audio once, at the start of the stream's surround, and from then
    // on the real surround plays without the decoder's latency.
    void applyAutoSurround(juce::AudioBuffer<float>& buffer, int numSamples)
    {
        const int inChannels = int(passRing.size());
        const int fadeSamples = juce::jmax(1, int(lastSampleRate * kFadeSeconds));
        const bool enabled = autoSurround->get();
        const bool target = enabled && (locked || surroundHold > 0);
        const bool direct = enabled && locked;
        if (!target && passGain <= 0.0f && directGain <= 0.0f) { passingThrough = false; lockedThrough = false; return; }
        const float step = 1.0f / float(fadeSamples);
        float g = passGain, d = directGain;
        for (int i = 0; i < numSamples; i++) {
            g = target ? juce::jmin(1.0f, g + step) : juce::jmax(0.0f, g - step);
            // The undelayed path only fades in over a fully passed-through
            // output, so the decoded signal is never mixed with it.
            d = (direct && g >= 1.0f) ? juce::jmin(1.0f, d + step) : (direct ? d : juce::jmax(0.0f, d - step));
            for (int c = 0; c < buffer.getNumChannels(); c++) {
                const int src = size_t(c) < passMap.size() ? passMap[size_t(c)] : -1;
                const bool valid = src >= 0 && src < inChannels;
                const float delayed = valid ? passOut[size_t(src)][size_t(i)] : 0.0f;
                const float now = valid ? directOut[size_t(src)][size_t(i)] : 0.0f;
                const float pass = delayed * (1.0f - d) + now * d;
                float* out = buffer.getWritePointer(c);
                out[i] = out[i] * (1.0f - g) + pass * g;
            }
        }
        passGain = g;
        directGain = d;
        passingThrough = target;
        lockedThrough = direct;
    }

    public:
    void releaseResources() override { adapter.reset(); }

    void processBlock(juce::AudioBuffer<float>& buffer, juce::MidiBuffer&) override
    {
        juce::ScopedNoDenormals noDenormals;
        const int numSamples = buffer.getNumSamples();

        if (int(scratchL.size()) < numSamples) {
            scratchL.assign(size_t(numSamples), 0.0f);
            scratchR.assign(size_t(numSamples), 0.0f);
            for (auto& v : scratchOut) v.assign(size_t(numSamples), 0.0f);
        }

        // Guards against requestChannelSetup() (called from the GUI/message
        // thread) reassigning `adapter` -- and hence potentially destroying
        // the very crossover filter objects this block is about to call
        // process() on -- concurrently with this audio-thread block. A real
        // data race existed here before this lock was added: bass
        // management depends on persistent filter state (the biquads'
        // internal z1/z2), which is exactly the kind of thing silent
        // corruption under a race condition would break first.
        const juce::ScopedLock sl(adapterLock);

        if (buffer.getNumChannels() < 2 || adapter == nullptr) {
            buffer.clear();
            return;
        }

        // A change to the legacy-transform toggle needs a rebuild (same
        // channel count/positions, different internal FreeSurround
        // transform) -- cheap, and only actually rebuilds when the
        // setting has changed since the last block.
        bool wantLegacy = legacyTransform->get();
        bool needRebuild = false;
        if (currentSetup == cs_5point1 || currentSetup == cs_legacy) {
            channel_setup wanted = wantLegacy ? cs_legacy : cs_5point1;
            if (wanted != currentSetup) {
                currentSetup = wanted;
                needRebuild = true;
            }
        }
        // Same for a new FFT size: the channels stay the same, only the
        // decoder is rebuilt (with a short gap while it fills again).
        const unsigned wantedBlockSize = computeInternalBlockSize(lastSampleRate, fftSize->getIndex(), lastBlockSize);
        if (wantedBlockSize != internalBlockSize) {
            internalBlockSize = wantedBlockSize;
            needRebuild = true;
        }
        if (needRebuild) {
            adapter->rebuild(currentSetup, internalBlockSize, numSamples);
            adapter->setSampleRate(lastSampleRate);
            setLatencySamples(adapter->latencySamples());
            resetPassThrough(int(passRing.size()), adapter->latencySamples(), numSamples);
        }

        applyAllParameters();

        // Auto mode reads the whole input before the decoded output
        // overwrites it. The look at the undelayed input gives the fade
        // the decoder's latency as a head start: it ends before the first
        // surround sample reaches the output.
        const int inChannels = juce::jmin(int(passRing.size()), buffer.getNumChannels());
        if (inChannels > 2) {
            if (passOut.empty() || int(passOut[0].size()) < numSamples)
                for (auto& v : passOut) v.assign(size_t(numSamples), 0.0f);
            if (directOut.size() != passOut.size() || directOut.empty() || int(directOut[0].size()) < numSamples)
                directOut.assign(passOut.size(), std::vector<float>(size_t(numSamples), 0.0f));
            auto peak = [&](int c) {
                const auto range = juce::FloatVectorOperations::findMinAndMax(buffer.getReadPointer(c), numSamples);
                return juce::jmax(-range.getStart(), range.getEnd());
            };
            bool surround = false;
            for (int c = 2; c < inChannels && !surround; c++) surround = peak(c) > kSurroundThreshold;
            if (surround) surroundHold = juce::int64(lastSampleRate * kSurroundHoldSeconds);
            else surroundHold = juce::jmax(juce::int64(0), surroundHold - numSamples);
            if (autoHold->getIndex() == 1 && autoSurround->get()) {
                if (surround) locked = true;
                bool silent = !surround;
                for (int c = 0; c < 2 && silent; c++) silent = peak(c) <= kSurroundThreshold;
                silentRun = silent ? silentRun + numSamples : 0;
                if (locked && silentRun >= juce::int64(lastSampleRate * kReleaseSilenceSeconds)) locked = false;
            } else {
                locked = false;
                silentRun = 0;
            }
            for (int c = 0; c < inChannels; c++)
                std::copy(buffer.getReadPointer(c), buffer.getReadPointer(c) + numSamples, directOut[size_t(c)].begin());
            const size_t ringSize = size_t(passDelay) + 1;
            for (int c = 0; c < inChannels; c++) {
                const float* in = buffer.getReadPointer(c);
                auto& ring = passRing[size_t(c)];
                auto& out = passOut[size_t(c)];
                size_t w = passWrite;
                for (int i = 0; i < numSamples; i++) {
                    ring[w] = in[i];
                    out[size_t(i)] = ring[(w + 1) % ringSize]; // written passDelay samples ago
                    w = (w + 1) % ringSize;
                }
            }
            passWrite = (passWrite + size_t(numSamples)) % ringSize;
        }

        const float* inL = buffer.getReadPointer(0);
        const float* inR = buffer.getReadPointer(1);
        std::copy(inL, inL + numSamples, scratchL.begin());
        std::copy(inR, inR + numSamples, scratchR.begin());

        for (unsigned c = 0; c < numOutputChannels; c++) scratchOutPtrs[c] = scratchOut[c].data();
        adapter->process(scratchL.data(), scratchR.data(), numSamples, scratchOutPtrs.data());

        for (int c = 0; c < buffer.getNumChannels(); c++) {
            const int source = size_t(c) < bufferToAdapterChannel.size() ? bufferToAdapterChannel[size_t(c)] : -1;
            if (source >= 0 && source < int(numOutputChannels))
                buffer.copyFrom(c, 0, scratchOut[size_t(source)].data(), numSamples);
            else
                buffer.clear(c, 0, numSamples);
        }

        if (inChannels > 2) applyAutoSurround(buffer, numSamples);
        else { passingThrough = false; lockedThrough = false; }
    }

    // --- Boilerplate JUCE requires ---
    juce::AudioProcessorEditor* createEditor() override;
    bool hasEditor() const override { return true; }
    const juce::String getName() const override { return "RetroSurround"; }
    bool acceptsMidi() const override { return false; }
    bool producesMidi() const override { return false; }
    double getTailLengthSeconds() const override { return 0.0; }
    int getNumPrograms() override { return 1; }
    int getCurrentProgram() override { return 0; }
    void setCurrentProgram(int) override {}
    const juce::String getProgramName(int) override { return {}; }
    void changeProgramName(int, const juce::String&) override {}
    // Serializes the selected speaker layout and every parameter to a
    // versioned binary layout. The setup hint also covers hosts that
    // preserve only a generic/discrete 8-channel bus instead of JUCE's
    // exact speaker positions.
    // This was previously an empty stub -- meaning every parameter,
    // including Bass Redirection, silently reset to its constructor
    // default (off, for that one) any time the host destroyed and
    // recreated the plugin instance. Confirmed relevant here: the
    // specific Equalizer APO VST3 fork in use is documented to recreate
    // the plugin on almost any interface interaction, which would
    // silently undo a user's "turn bass redirection on" with no visible
    // indication it happened.
    void getStateInformation(juce::MemoryBlock& destData) override
    {
        juce::MemoryOutputStream stream(destData, true);
        stream.writeInt(2); // format version
        stream.writeInt(int(currentSetup == cs_legacy ? cs_5point1 : currentSetup));
        stream.writeFloat(centerImage->get());
        stream.writeFloat(frontSeparation->get());
        stream.writeFloat(rearSeparation->get());
        stream.writeFloat(circularWrap->get());
        stream.writeFloat(shift->get());
        stream.writeFloat(depth->get());
        stream.writeFloat(focus->get());
        stream.writeFloat(lowCutoffHz->get());
        stream.writeFloat(highCutoffHz->get());
        stream.writeBool(bassRedirection->get());
        stream.writeFloat(rearCoherence->get());
        stream.writeBool(legacyTransform->get());
        // Appended to format 2: older versions stop reading before it.
        stream.writeInt(fftSize->getIndex());
        stream.writeBool(autoSurround->get());
        stream.writeInt(autoHold->getIndex());
    }

    void setStateInformation(const void* data, int sizeInBytes) override
    {
        juce::MemoryInputStream stream(data, size_t(sizeInBytes), false);
        int version = stream.readInt();
        if (version != 1 && version != 2) return; // unknown/corrupt state -- keep current values rather than guess
        if (version == 2) {
            const auto setup = static_cast<channel_setup>(stream.readInt());
            if (isSupportedSetup(setup)) {
                preferredSetup = setup;
                currentSetup = setup;
            }
        }
        *centerImage = stream.readFloat();
        *frontSeparation = stream.readFloat();
        *rearSeparation = stream.readFloat();
        *circularWrap = stream.readFloat();
        *shift = stream.readFloat();
        *depth = stream.readFloat();
        *focus = stream.readFloat();
        *lowCutoffHz = stream.readFloat();
        *highCutoffHz = stream.readFloat();
        *bassRedirection = stream.readBool();
        if (version == 2) *rearCoherence = stream.readFloat();
        *legacyTransform = stream.readBool();
        // States saved before the FFT Size parameter existed get the
        // default (4096, as in foobar2000).
        int fftChoice = kDefaultFftChoice;
        if (stream.getNumBytesRemaining() >= 4) fftChoice = stream.readInt();
        *fftSize = juce::jlimit(0, fftSize->choices.size() - 1, fftChoice);
        *autoSurround = stream.getNumBytesRemaining() >= 1 ? stream.readBool() : false;
        const int holdChoice = stream.getNumBytesRemaining() >= 4 ? stream.readInt() : 0;
        *autoHold = juce::jlimit(0, autoHold->choices.size() - 1, holdChoice);
        if (adapter && (int(numOutputChannels) == int(freesurround_decoder::num_channels(preferredSetup))
                || busCarriesSetup(getBus(false, 0)->getCurrentLayout(), preferredSetup)))
            rebuildForSetup(preferredSetup, lastSampleRate, lastBlockSize);
    }

    channel_setup getCurrentSetup() const { return currentSetup; }
    unsigned getNumOutputChannels() const { return numOutputChannels; }
    int getOutputBusChannels() const { auto* bus = getBus(false, 0); return bus ? bus->getNumberOfChannels() : 0; }
    int getInputBusChannels() const { auto* bus = getBus(true, 0); return bus ? bus->getNumberOfChannels() : 0; }
    bool isPassingThrough() const { return passingThrough.load(); }
    // True while a "Whole stream" hold plays the real surround undelayed.
    bool isLocked() const { return lockedThrough.load(); }

    juce::AudioParameterFloat* centerImage;
    juce::AudioParameterFloat* frontSeparation;
    juce::AudioParameterFloat* rearSeparation;
    juce::AudioParameterFloat* circularWrap;
    juce::AudioParameterFloat* shift;
    juce::AudioParameterFloat* depth;
    juce::AudioParameterFloat* focus;
    juce::AudioParameterFloat* lowCutoffHz;
    juce::AudioParameterFloat* highCutoffHz;
    juce::AudioParameterBool* bassRedirection;
    juce::AudioParameterFloat* rearCoherence;
    juce::AudioParameterBool* legacyTransform; // only meaningful when negotiated layout is 5.1's channel set
    juce::AudioParameterChoice* fftSize;
    juce::AudioParameterBool* autoSurround;
    juce::AudioParameterChoice* autoHold;

private:
    // Rounds to a multiple of 32 for a clean block size. Never below 1024
    // at 48 kHz: at 128 a 40 Hz tone showed about 12% sideband distortion,
    // and even 768 still distorted at 20 Hz.
    //
    // The FFT Size parameter picks 1024, 2048 or 4096 frames at 44.1 and
    // 48 kHz, scaled up at higher rates so each choice keeps the same
    // frequency resolution. 1024 is the lowest-latency option (about 21 ms
    // of FFT window), but its coarse frequency bins make the steering gains
    // fluctuate more, which is audible mainly in the surrounds as a
    // "low bitrate" quality next to foobar2000's FreeSurround component.
    // That component always uses 4096, so 4096 is the default.
    //
    // For the low-latency choice the block is instead the multiple of the
    // host block closest to that size (960 for Windows' 480-frame blocks at
    // 48 kHz, 882 for 441 at 44.1 kHz). The output queue then needs only
    // one host block of priming instead of almost a whole decoder block:
    // the delay drops from about 31 ms to 20 ms, with practically the same
    // frequency resolution.
    static unsigned computeInternalBlockSize(double sampleRate, int fftChoice, int hostBlock)
    {
        const double base = double(1024u << juce::jlimit(0, 2, fftChoice));
        const double n = base * juce::jmax(1.0, sampleRate / 48000.0);
        if (fftChoice == 0 && hostBlock >= 256 && hostBlock <= int(n)) {
            const int multiple = juce::jmax(1, int(std::round(n / double(hostBlock))));
            const int aligned = hostBlock * multiple;
            if (aligned % 2 == 0 && aligned >= int(n * 0.85)) return unsigned(aligned);
        }
        return (unsigned)(std::round(n / 32.0) * 32.0);
    }

    channel_setup detectNegotiatedSetup() const
    {
        const auto negotiated = getBus(false, 0)->getCurrentLayout();
        if (busCarriesSetup(negotiated, preferredSetup)) return preferredSetup;
        // These layouts can share a channel count while representing
        // different physical speakers. Match exact speaker identities
        // before falling back to a saved setup hint for generic host buses.
        for (auto setup : kSupportedSetups)
            if (negotiated == buildChannelSetFor(setup)) return setup;

        int n = negotiated.size();
        if (int(freesurround_decoder::num_channels(preferredSetup)) == n)
            return preferredSetup;
        switch (n) {
            case 3: return cs_stereo;
            case 5: return cs_4point1;
            case 6: return legacyTransform->get() ? cs_legacy : cs_5point1;
            case 7: return cs_6point1;
            case 8: return cs_7point1;
            default: return cs_5point1; // shouldn't happen given isBusesLayoutSupported, but a safe fallback
        }
    }

    static bool isKnownSpeaker(juce::AudioChannelSet::ChannelType type)
    {
        for (unsigned bit = 1; bit < 31; bit++) // channel_id values are single bits
            if (type != juce::AudioChannelSet::unknown && juceChannelTypeFor(channel_id(1u << bit)) == type) return true;
        return false;
    }

    // True when the bus is larger than the setup and has every one of its
    // speakers, so the setup can play on it with the extra speakers silent.
    // Only 2.1 and 4.1: they leave out speakers that come before others in
    // the Windows channel order, so a smaller bus of their own puts their
    // channels on the wrong speakers in hosts that map by index. 5.1 and up
    // keep choosing the bus by channel count (a 7.1 device still gets 7.1).
    static bool busCarriesSetup(const juce::AudioChannelSet& bus, channel_setup setup)
    {
        if (setup != cs_stereo && setup != cs_4point1) return false;
        const auto wanted = buildChannelSetFor(setup);
        if (wanted.isDisabled() || bus.size() <= wanted.size()) return false;
        for (int i = 0; i < wanted.size(); i++) {
            bool present = false;
            for (int j = 0; j < bus.size() && !present; j++)
                present = busSpeaker(bus, bus.getTypeOfChannel(j)) == wanted.getTypeOfChannel(i);
            if (!present) return false;
        }
        return true;
    }

    // JUCE names the rear pair of a VST3 7.1 bus (Ls Rs, Windows' back
    // pair) "surround rear", and the decoder calls the same speakers
    // "surround". Treat them as one when the bus has no plain surround pair.
    static juce::AudioChannelSet::ChannelType busSpeaker(const juce::AudioChannelSet& bus, juce::AudioChannelSet::ChannelType type)
    {
        using CT = juce::AudioChannelSet::ChannelType;
        if (type == CT::leftSurroundRear && bus.getChannelIndexForType(CT::leftSurround) < 0) return CT::leftSurround;
        if (type == CT::rightSurroundRear && bus.getChannelIndexForType(CT::rightSurround) < 0) return CT::rightSurround;
        return type;
    }

    static bool isSupportedSetup(channel_setup setup)
    {
        for (auto candidate : kSupportedSetups)
            if (candidate == setup) return true;
        return false;
    }

    void applyAllParameters()
    {
        if (!adapter) return;
        adapter->setCenterImage(centerImage->get());
        adapter->setFrontSeparation(frontSeparation->get());
        adapter->setRearSeparation(rearSeparation->get());
        adapter->setCircularWrap(circularWrap->get());
        adapter->setShift(shift->get());
        adapter->setDepth(depth->get());
        adapter->setFocus(focus->get());
        adapter->setLowCutoffHz(lowCutoffHz->get());
        adapter->setHighCutoffHz(highCutoffHz->get());
        adapter->setBassRedirection(bassRedirection->get());
        adapter->setRearCoherence(rearCoherence->get());
    }

    juce::CriticalSection adapterLock;
    std::unique_ptr<FreeSurroundAdapter> adapter;
    channel_setup currentSetup = cs_5point1;
    channel_setup preferredSetup = cs_5point1;
    unsigned numOutputChannels = 6;
    unsigned internalBlockSize = 4096;
    double lastSampleRate = 48000.0;
    int lastBlockSize = 512;
    std::vector<float> scratchL, scratchR;
    std::vector<std::vector<float>> scratchOut;
    std::vector<float*> scratchOutPtrs;
    std::vector<int> bufferToAdapterChannel; // per bus channel; -1 = silent

    // Auto mode (see resetPassThrough()).
    std::vector<int> passMap; // output channel -> input channel, -1 = none
    std::vector<std::vector<float>> passRing, passOut, directOut;
    size_t passWrite = 0;
    int passDelay = 0;
    juce::int64 surroundHold = 0;
    float passGain = 0.0f;
    float directGain = 0.0f;
    bool locked = false;
    juce::int64 silentRun = 0;
    std::atomic<bool> passingThrough { false };
    std::atomic<bool> lockedThrough { false };

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(RetroSurroundProcessor)
};
