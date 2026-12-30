#include "spatialaudio.hpp"

#include "level.hpp"

#import <AVFAudio/AVFAudio.h>
#import <AVFoundation/AVFoundation.h>
#import <Availability.h>
#import <CoreAudio/CoreAudio.h>
#import <CoreMedia/CoreMedia.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstring>
#include <deque>
#include <mutex>
#include <optional>
#include <utility>
#include <vector>

namespace audioroll::gui {
namespace {

constexpr AVAudioChannelCount liveSurroundChannels = 6; // 5.1 (L, R, C, LFE, Ls, Rs)
constexpr AVAudioChannelCount lfeOutputChannel = 3;     // LFE slot in kAudioChannelLayoutTag_MPEG_5_1_A

enum class GraphOutput {
    Surround51, // 5.1 speaker feed (live playback via AVSampleBufferAudioRenderer).
    Binaural,   // HRTF stereo (exports).
};
constexpr AVAudioFrameCount liveChunkFrames = 1024;

struct QuantumSlice {
    std::uint64_t cycle = 0;
    std::uint64_t startPos = 0;
    std::uint32_t frameCount = 0;
    bool repeat = false;
};

struct SharedPlaybackState {
    std::shared_ptr<const LoadedSound> sound;
    std::uint64_t totalFrames = 0;
    unsigned rate = 44100;
    std::optional<SampleLoop> loop;

    std::mutex mutex;
    std::uint64_t masterCycle = 0;
    std::uint64_t masterPos = 0;
    std::uint64_t seekFrame = 0;
    std::uint64_t served = 0;
    std::uint64_t endSilenceFrames = 0;
    std::deque<std::pair<std::uint64_t, std::uint64_t>> wraps;
    std::array<QuantumSlice, 16> history{};
    std::vector<std::uint64_t> nodeCycles;

    std::atomic<bool> repeat{false};
    std::atomic<float> gain{1.0f};
    std::atomic<float> guard{1.0f};

    struct SourceMeta {
        std::shared_ptr<const std::vector<std::int16_t>> stem; // Keeps `samples` alive where the sound does not.
        const std::int16_t* samples = nullptr;
        std::uint64_t frames = 0;
        unsigned stride = 1;
        unsigned offset = 0;
        std::atomic<bool> muted{false};
    };
    std::vector<std::unique_ptr<SourceMeta>> metas;

    void resetCursor(std::uint64_t frame) {
        std::lock_guard lock(mutex);
        seekFrame = std::min(frame, totalFrames);
        masterPos = seekFrame;
        masterCycle = 0;
        served = 0;
        endSilenceFrames = 0;
        wraps.clear();
        history.fill({});
        std::fill(nodeCycles.begin(), nodeCycles.end(), 0);
    }

    QuantumSlice acquireSlice(std::size_t nodeIndex, std::uint32_t frameCount) {
        std::lock_guard lock(mutex);
        auto& nodeCycle = nodeCycles[nodeIndex];
        if (nodeCycle == masterCycle) {
            const std::uint64_t nextCycle = ++masterCycle;
            QuantumSlice slice;
            slice.cycle = nextCycle;
            slice.startPos = masterPos;
            slice.frameCount = frameCount;
            slice.repeat = repeat.load(std::memory_order_relaxed);
            history[nextCycle % history.size()] = slice;

            const std::uint64_t loopStart = loop ? loop->start : 0;
            const std::uint64_t loopEnd = std::min<std::uint64_t>(loop ? loop->end : totalFrames, totalFrames);
            const bool canLoop = slice.repeat && loopEnd > loopStart;

            std::uint64_t remaining = frameCount;
            std::uint64_t advanced = 0;
            while (remaining > 0) {
                if (canLoop && masterPos >= loopEnd) {
                    wraps.emplace_back(served + advanced, loopStart);
                    masterPos = loopStart;
                }
                if (masterPos >= totalFrames) {
                    endSilenceFrames += remaining;
                    break;
                }
                const std::uint64_t limit = (canLoop && masterPos < loopEnd) ? loopEnd : totalFrames;
                const std::uint64_t chunk = std::min<std::uint64_t>(limit - masterPos, remaining);
                masterPos += chunk;
                advanced += chunk;
                remaining -= chunk;
            }
            served += advanced;
            if (advanced > 0) endSilenceFrames = 0;
            constexpr std::uint64_t maxHistory = 1 << 18;
            while (wraps.size() > 1 && wraps[1].first + maxHistory < served) wraps.pop_front();
        } else if (masterCycle - nodeCycle >= history.size()) {
            nodeCycle = masterCycle - 1;
        }
        const std::uint64_t targetCycle = ++nodeCycle;
        return history[targetCycle % history.size()];
    }

    double audibleFrameAtHeard(double heardFrames) {
        std::lock_guard lock(mutex);
        const double heard = std::max(0.0, heardFrames);
        double from = double(seekFrame);
        double at = 0.0;
        for (auto it = wraps.rbegin(); it != wraps.rend(); ++it) {
            if (double(it->first) <= heard) {
                at = double(it->first);
                from = double(it->second);
                break;
            }
        }
        return std::min(from + (heard - at), double(totalFrames));
    }
};

// Renders source `nodeIndex` into a deinterleaved `format`. Channel 0 receives the signal; with `channelGains`,
// each output channel c receives signal * channelGains[c] instead (used to route LFE into specific outputs).
AVAudioSourceNode* makeSourceNode(AVAudioFormat* format,
                                  std::shared_ptr<SharedPlaybackState> state,
                                  std::size_t nodeIndex,
                                  std::vector<float> channelGains = {}) {
    std::shared_ptr<SharedPlaybackState> ownedState = std::move(state);
    return [[AVAudioSourceNode alloc]
        initWithFormat:format
           renderBlock:^OSStatus(BOOL* isSilence, const AudioTimeStamp*, AVAudioFrameCount frameCount,
                                 AudioBufferList* outputData) {
               const QuantumSlice slice = ownedState->acquireSlice(nodeIndex, frameCount);
               float* out = static_cast<float*>(outputData->mBuffers[0].mData);
               if (!out || frameCount == 0) return noErr;

               const auto silenceExtraBuffers = [&] {
                   for (UInt32 b = 1; b < outputData->mNumberBuffers; ++b) {
                       if (outputData->mBuffers[b].mData) {
                           std::memset(outputData->mBuffers[b].mData, 0, frameCount * sizeof(float));
                       }
                   }
               };

               const auto& meta = *ownedState->metas[nodeIndex];
               if (meta.muted.load(std::memory_order_relaxed) || !meta.samples || meta.frames == 0) {
                   *isSilence = YES;
                   std::memset(out, 0, frameCount * sizeof(float));
                   silenceExtraBuffers();
                   return noErr;
               }

               const std::uint64_t totalFrames = ownedState->totalFrames;
               const std::uint64_t loopStart = ownedState->loop ? ownedState->loop->start : 0;
               const std::uint64_t loopEnd =
                   std::min<std::uint64_t>(ownedState->loop ? ownedState->loop->end : totalFrames, totalFrames);
               const bool canLoop = slice.repeat && loopEnd > loopStart;

               std::uint64_t pos = slice.startPos;
               if (!canLoop && pos >= totalFrames) {
                   *isSilence = YES;
                   std::memset(out, 0, frameCount * sizeof(float));
                   silenceExtraBuffers();
                   return noErr;
               }

               const float gain = ownedState->gain.load(std::memory_order_relaxed);
               const float currentGuard = ownedState->guard.load(std::memory_order_relaxed);
               const float scale = gain * currentGuard / 32768.0f;

               float peak = 0.0f;
               std::uint32_t written = 0;
               while (written < frameCount) {
                   if (canLoop && pos >= loopEnd) pos = loopStart;
                   if (pos >= totalFrames) {
                       std::memset(out + written, 0, (frameCount - written) * sizeof(float));
                       break;
                   }
                   const std::uint64_t limit = (canLoop && pos < loopEnd) ? loopEnd : totalFrames;
                   const std::uint32_t count = static_cast<std::uint32_t>(
                       std::min<std::uint64_t>(limit - pos, frameCount - written));
                   const std::uint64_t sourceLimit = meta.frames;
                   for (std::uint32_t i = 0; i < count; ++i) {
                       const std::uint64_t srcFrame = pos + i;
                       const float s = srcFrame < sourceLimit
                                           ? static_cast<float>(meta.samples[srcFrame * meta.stride + meta.offset]) * scale
                                           : 0.0f;
                       peak = std::max(peak, std::abs(s));
                       out[written + i] = s;
                   }
                   pos += count;
                   written += count;
               }
               if (peak > 0.98f && peak > 0.0f) {
                   const float nextGuard = currentGuard * (0.96f / peak);
                   if (nextGuard < currentGuard) ownedState->guard.store(nextGuard, std::memory_order_relaxed);
               }
               if (channelGains.empty()) {
                   silenceExtraBuffers();
               } else {
                   // Fan the signal (rendered into buffer 0) out to every channel by its gain; buffer 0 last.
                   for (UInt32 b = outputData->mNumberBuffers; b-- > 0;) {
                       auto* dst = static_cast<float*>(outputData->mBuffers[b].mData);
                       if (!dst) continue;
                       const float g = b < channelGains.size() ? channelGains[b] : 0.0f;
                       for (AVAudioFrameCount i = 0; i < frameCount; ++i) dst[i] = out[i] * g;
                   }
               }
               *isSilence = (peak == 0.0f) ? YES : NO;
               return noErr;
           }];
}

float reverbBlendFor(SpatialRoom room) {
    switch (room) {
    case SpatialRoom::Dry: return 0.0f;
    case SpatialRoom::Room: return 0.30f;
    case SpatialRoom::Hall: return 0.45f;
    case SpatialRoom::Cathedral: return 0.62f;
    }
    return 0.30f;
}

void configureEnvironment(AVAudioEnvironmentNode* env,
                          NSArray<AVAudioSourceNode*>* nodes,
                          const std::vector<SpatialSource>& sources,
                          const SpatialSettings& settings,
                          GraphOutput output) {
    // Surround mode renders a 5.1 speaker feed into AVSampleBufferAudioRenderer so macOS Spatial Audio virtualises it
    // natively. Binaural mode renders HRTFHQ stereo directly into WAV/MP4 exports.
    const bool binaural = output == GraphOutput::Binaural;
    env.outputType = binaural ? AVAudioEnvironmentOutputTypeHeadphones : AVAudioEnvironmentOutputTypeExternalSpeakers;
    env.listenerPosition = AVAudioMake3DPoint(0.0f, 0.0f, 0.0f);
    env.listenerVectorOrientation =
        AVAudioMake3DVectorOrientation(AVAudioMake3DVector(0.0f, 0.0f, -1.0f), AVAudioMake3DVector(0.0f, 1.0f, 0.0f));
    env.distanceAttenuationParameters.distanceAttenuationModel = AVAudioEnvironmentDistanceAttenuationModelInverse;
    // Unity gain at the bed radius: a 5.1/7.1 bed keeps its mixed levels, matching the unattenuated LFE bypass.
    env.distanceAttenuationParameters.referenceDistance = static_cast<float>(spatialBedRadius);
    env.distanceAttenuationParameters.rolloffFactor = 0.55f;

    switch (settings.room) {
    case SpatialRoom::Dry:
        env.reverbParameters.enable = NO;
        break;
    case SpatialRoom::Room:
        env.reverbParameters.enable = YES;
        [env.reverbParameters loadFactoryReverbPreset:AVAudioUnitReverbPresetMediumRoom];
        env.reverbParameters.level = -10.0f;
        break;
    case SpatialRoom::Hall:
        env.reverbParameters.enable = YES;
        [env.reverbParameters loadFactoryReverbPreset:AVAudioUnitReverbPresetMediumHall];
        env.reverbParameters.level = -6.0f;
        break;
    case SpatialRoom::Cathedral:
        env.reverbParameters.enable = YES;
        [env.reverbParameters loadFactoryReverbPreset:AVAudioUnitReverbPresetCathedral];
        env.reverbParameters.level = -3.0f;
        break;
    }

    const float blend = reverbBlendFor(settings.room);
    // Surround output must use Auto (vector-based amplitude panning across the 5.1 speakers): a source at a speaker
    // angle lands only in that speaker, so a 5.1 bed passes through with its original panning intact. SoundField
    // renders no direct sound at all into a 5.1 layout (only the reverb send survives), which smeared every mix
    // into a diffuse, directionless wash.
    const auto algo = binaural ? AVAudio3DMixingRenderingAlgorithmHRTFHQ : AVAudio3DMixingRenderingAlgorithmAuto;
    const NSUInteger count = std::min<NSUInteger>(nodes.count, sources.size());
    for (NSUInteger i = 0; i < count; ++i) {
        if (sources[i].lfe) continue; // Routed directly to the main mixer, not through the environment.
        AVAudioSourceNode* node = nodes[i];
        const auto cart = toCartesian(sources[i].position, settings.spread);
        node.position = AVAudioMake3DPoint(cart.x, cart.y, cart.z);
        node.sourceMode = AVAudio3DMixingSourceModePointSource;
        node.renderingAlgorithm = algo;
        node.reverbBlend = blend;
    }
}

QString nsErrorString(NSError* err) {
    if (!err) return QStringLiteral("unknown AVFoundation error");
    return QString::fromNSString(err.localizedDescription);
}

bool connectNodes(AVAudioEngine* engine,
                  AVAudioNode* src,
                  AVAudioNode* dst,
                  AVAudioNodeBus srcBus,
                  AVAudioNodeBus dstBus,
                  AVAudioFormat* format,
                  [[maybe_unused]] QString& error) {
#if __MAC_OS_X_VERSION_MAX_ALLOWED >= 270000
    if (@available(macOS 27.0, *)) {
        NSError* nsErr = nil;
        if (![engine connect:src to:dst fromBus:srcBus toBus:dstBus format:format error:&nsErr]) {
            error = nsErrorString(nsErr);
            return false;
        }
        return true;
    }
#endif
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
    [engine connect:src to:dst fromBus:srcBus toBus:dstBus format:format];
#pragma clang diagnostic pop
    return true;
}

bool connectNodes(AVAudioEngine* engine, AVAudioNode* src, AVAudioNode* dst, AVAudioFormat* format,
                  [[maybe_unused]] QString& error) {
#if __MAC_OS_X_VERSION_MAX_ALLOWED >= 270000
    if (@available(macOS 27.0, *)) {
        NSError* nsErr = nil;
        if (![engine connect:src to:dst format:format error:&nsErr]) {
            error = nsErrorString(nsErr);
            return false;
        }
        return true;
    }
#endif
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
    [engine connect:src to:dst format:format];
#pragma clang diagnostic pop
    return true;
}

// Attaches one node per source: positional sources feed `env`, LFE sources bypass it and feed the main mixer
// directly (the LFE output slot for 5.1, both ears at -3 dB for binaural). Connects env -> mainMixer -> output.
NSMutableArray<AVAudioSourceNode*>* buildSpatialGraph(AVAudioEngine* engine,
                                                      AVAudioEnvironmentNode* env,
                                                      const std::shared_ptr<SharedPlaybackState>& state,
                                                      const std::vector<SpatialSource>& sources,
                                                      AVAudioFormat* outputFormat,
                                                      AVAudioFormat* monoFormat,
                                                      GraphOutput output,
                                                      QString& error) {
    NSMutableArray<AVAudioSourceNode*>* nodes = [NSMutableArray arrayWithCapacity:sources.size()];
    for (std::size_t i = 0; i < sources.size(); ++i) {
        AVAudioSourceNode* node = nil;
        if (sources[i].lfe) {
            std::vector<float> gains(outputFormat.channelCount, 0.0f);
            if (output == GraphOutput::Surround51) {
                if (lfeOutputChannel < gains.size()) gains[lfeOutputChannel] = 1.0f;
            } else {
                for (auto& g : gains) g = 0.70710678f;
            }
            node = makeSourceNode(outputFormat, state, i, std::move(gains));
            [engine attachNode:node];
            if (!connectNodes(engine, node, engine.mainMixerNode, 0, engine.mainMixerNode.nextAvailableInputBus,
                              outputFormat, error)) {
                return nil;
            }
        } else {
            node = makeSourceNode(monoFormat, state, i);
            [engine attachNode:node];
            if (!connectNodes(engine, node, env, 0, env.nextAvailableInputBus, monoFormat, error)) {
                return nil;
            }
        }
        [nodes addObject:node];
    }
    if (!connectNodes(engine, env, engine.mainMixerNode, 0, engine.mainMixerNode.nextAvailableInputBus, outputFormat,
                      error) ||
        !connectNodes(engine, engine.mainMixerNode, engine.outputNode, outputFormat, error)) {
        return nil;
    }
    return nodes;
}

constexpr AudioObjectPropertyAddress defaultOutputAddress{
    kAudioHardwarePropertyDefaultOutputDevice, kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain};
constexpr AudioObjectPropertyAddress deviceRunningAddress{
    kAudioDevicePropertyDeviceIsRunning, kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain};

std::optional<UInt32> audioProperty(AudioObjectID object, const AudioObjectPropertyAddress& address) {
    UInt32 value = 0, size = sizeof(value);
    if (AudioObjectGetPropertyData(object, &address, 0, nullptr, &size, &value) != noErr) return std::nullopt;
    return value;
}

struct LiveSession {
    AVAudioEngine* engine = nil;
    AVAudioEnvironmentNode* environment = nil;
    NSMutableArray<AVAudioSourceNode*>* sourceNodes = nil;
    AVAudioEngineManualRenderingBlock manualRenderBlock = nil;
    AVAudioPCMBuffer* renderBuffer = nil;
    CMAudioFormatDescriptionRef cmFormatDesc = nullptr;

    AVSampleBufferRenderSynchronizer* synchronizer = nil;
    AVSampleBufferAudioRenderer* audioRenderer = nil;
    dispatch_queue_t feederQueue = nullptr;
    id flushObserver = nil;

    // The device being played on, and whether it stopped under a running clock. Feeder queue only.
    AudioObjectID outputDevice = kAudioObjectUnknown;
    // Core Audio's IO thread waits for a listener to return, and stopping a device waits for that thread. Listeners
    // must therefore never wait for the feeder queue: they have a queue of their own and only pass the news on.
    dispatch_queue_t listenerQueue = nullptr;
    AudioObjectPropertyListenerBlock outputChanged = nil, runningChanged = nil;
    CMTime stalledAt = kCMTimeInvalid;

    std::shared_ptr<SharedPlaybackState> state;
    std::mutex renderMutex;
    std::atomic<bool> alive{true};
    std::atomic<bool> feeding{false};
    std::atomic<bool> endQueued{false};
    std::atomic<std::int64_t> basePtsSample{0};
    std::int64_t nextPtsSample = 0;

    // Guards `playing` together with the synchronizer's rate. Never held while waiting for the feeder queue.
    std::mutex transportMutex;
    bool playing = false;

    ~LiveSession() { shutdown(); }

    // Must not run on the feeder queue, which it waits for.
    void shutdown() {
        if (!alive.exchange(false, std::memory_order_acq_rel)) return;
        if (flushObserver) {
            [[NSNotificationCenter defaultCenter] removeObserver:flushObserver];
            flushObserver = nil;
        }
        if (synchronizer) {
            [synchronizer setRate:0.0f time:kCMTimeInvalid];
        }
        feeding.store(false, std::memory_order_release);
        if (audioRenderer) {
            [audioRenderer stopRequestingMediaData];
        }
        if (feederQueue) {
            dispatch_sync(feederQueue, ^{ unwatchOutput(); });
        }
        if (audioRenderer) {
            [audioRenderer flush];
            if (synchronizer) {
                [synchronizer removeRenderer:audioRenderer atTime:kCMTimeInvalid completionHandler:nil];
            }
        }
        if (engine) {
            [engine stop];
            [engine reset];
        }
        if (cmFormatDesc) {
            CFRelease(cmFormatDesc);
            cmFormatDesc = nullptr;
        }
        audioRenderer = nil;
        synchronizer = nil;
        feederQueue = nullptr;
        renderBuffer = nil;
        manualRenderBlock = nil;
        sourceNodes = nil;
        environment = nil;
        engine = nil;
        state.reset();
    }

    void enqueueChunk(AVAudioFrameCount gotFrames) {
        if (gotFrames == 0 || !cmFormatDesc || !audioRenderer) return;
        const std::size_t byteCount = std::size_t(gotFrames) * liveSurroundChannels * sizeof(float);
        CMBlockBufferRef blockBuf = nullptr;
        if (CMBlockBufferCreateWithMemoryBlock(kCFAllocatorDefault, nullptr, byteCount, kCFAllocatorDefault, nullptr, 0,
                                               byteCount, kCMBlockBufferAssureMemoryNowFlag, &blockBuf) != noErr ||
            !blockBuf) {
            return;
        }
        char* dst = nullptr;
        if (CMBlockBufferGetDataPointer(blockBuf, 0, nullptr, nullptr, &dst) == noErr && dst) {
            auto* out = reinterpret_cast<float*>(dst);
            float* const* ch = renderBuffer.floatChannelData;
            for (AVAudioFrameCount i = 0; i < gotFrames; ++i) {
                const std::size_t base = std::size_t(i) * liveSurroundChannels;
                for (AVAudioChannelCount c = 0; c < liveSurroundChannels; ++c) {
                    out[base + c] = ch[c][i];
                }
            }
            CMSampleBufferRef sbuf = nullptr;
            const CMTime pts = CMTimeMake(nextPtsSample, static_cast<int32_t>(state->rate));
            const OSStatus sbErr = CMAudioSampleBufferCreateReadyWithPacketDescriptions(
                kCFAllocatorDefault, blockBuf, cmFormatDesc, static_cast<CMItemCount>(gotFrames), pts, nullptr, &sbuf);
            if (sbErr == noErr && sbuf) {
                [audioRenderer enqueueSampleBuffer:sbuf];
                if (audioRenderer.status == AVQueuedSampleBufferRenderingStatusFailed) {
                    NSLog(@"AudioRoll SpatialAudio renderer failed: %@", audioRenderer.error);
                    feeding.store(false, std::memory_order_release);
                    [audioRenderer stopRequestingMediaData];
                }
                CFRelease(sbuf);
                nextPtsSample += gotFrames;
            } else {
                NSLog(@"AudioRoll CMAudioSampleBufferCreate failed: %d", (int)sbErr);
            }
        }
        CFRelease(blockBuf);
    }

    void feedWhileReady() {
        if (!alive.load(std::memory_order_acquire) || !feeding.load(std::memory_order_acquire)) return;
        while (alive.load(std::memory_order_acquire) && feeding.load(std::memory_order_acquire) &&
               audioRenderer.readyForMoreMediaData) {
            if (!state->repeat.load(std::memory_order_relaxed)) {
                std::lock_guard lock(state->mutex);
                if (state->masterPos >= state->totalFrames) {
                    endQueued.store(true, std::memory_order_release);
                    feeding.store(false, std::memory_order_release);
                    [audioRenderer stopRequestingMediaData];
                    break;
                }
            }

            renderBuffer.frameLength = liveChunkFrames;
            AVAudioEngineManualRenderingStatus status = AVAudioEngineManualRenderingStatusError;
            OSStatus osErr = noErr;
            {
                std::lock_guard renderLock(renderMutex);
                status = manualRenderBlock(liveChunkFrames, renderBuffer.mutableAudioBufferList, &osErr);
            }
            if (status == AVAudioEngineManualRenderingStatusCannotDoInCurrentContext) {
                continue;
            }
            if (status != AVAudioEngineManualRenderingStatusSuccess &&
                status != AVAudioEngineManualRenderingStatusInsufficientDataFromInputNode) {
                NSLog(@"AudioRoll manualRenderBlock failed status=%ld osErr=%d", (long)status, (int)osErr);
                feeding.store(false, std::memory_order_release);
                [audioRenderer stopRequestingMediaData];
                break;
            }

            const auto* abl = renderBuffer.audioBufferList;
            const AVAudioFrameCount got =
                abl && abl->mNumberBuffers > 0
                    ? static_cast<AVAudioFrameCount>(abl->mBuffers[0].mDataByteSize / sizeof(float))
                    : renderBuffer.frameLength;
            if (got == 0) break;
            enqueueChunk(got);
        }
    }

    void startFeeder(const std::shared_ptr<LiveSession>& self) {
        if (feeding.exchange(true, std::memory_order_acq_rel)) return;
        endQueued.store(false, std::memory_order_release);
        std::weak_ptr<LiveSession> weakSelf = self;
        [audioRenderer requestMediaDataWhenReadyOnQueue:feederQueue
                                             usingBlock:^{
                                                 if (auto locked = weakSelf.lock()) {
                                                     locked->feedWhileReady();
                                                 }
                                             }];
    }

    void stopFeederAndWait() {
        feeding.store(false, std::memory_order_release);
        if (audioRenderer) [audioRenderer stopRequestingMediaData];
        if (feederQueue) dispatch_sync(feederQueue, ^{});
    }

    void setPlaying(bool play) {
        std::lock_guard lock(transportMutex);
        playing = play;
        [synchronizer setRate:play ? 1.0f : 0.0f time:kCMTimeInvalid];
    }

    // Drops everything queued and continues the source at `frame`, at `sample` on the timeline. Feeder queue only.
    void requeueFrom(std::uint64_t frame, std::int64_t sample) {
        [audioRenderer flush];
        {
            std::lock_guard renderLock(renderMutex);
            [engine reset];
        }
        state->resetCursor(frame);
        basePtsSample.store(sample, std::memory_order_relaxed);
        nextPtsSample = sample;
        endQueued.store(false, std::memory_order_release);
        stalledAt = kCMTimeInvalid;
    }

    // Picks up again from what was last heard, no later than `heardUntil`, after the output lost its queue. The clock
    // is held until the queue is filled: refilled against a running clock, every buffer is late, and the renderer
    // keeps discarding and flushing without ever catching up. Feeder queue only.
    void resynchronise(const std::shared_ptr<LiveSession>& self, CMTime heardUntil) {
        CMTime at = [synchronizer currentTime];
        // A time from before a seek lies on the old timeline, later than now on this one.
        if (CMTIME_IS_NUMERIC(heardUntil) && (!CMTIME_IS_NUMERIC(at) || CMTimeCompare(heardUntil, at) < 0)) {
            at = heardUntil;
        }
        const double seconds = CMTIME_IS_NUMERIC(at) ? std::max(0.0, CMTimeGetSeconds(at)) : 0.0;
        const auto sample = static_cast<std::int64_t>(std::llround(seconds * state->rate));
        {
            std::lock_guard lock(transportMutex);
            [synchronizer setRate:0.0f time:kCMTimeInvalid];
        }
        const double heard = double(sample - basePtsSample.load(std::memory_order_relaxed));
        requeueFrom(static_cast<std::uint64_t>(std::llround(state->audibleFrameAtHeard(heard))), sample);

        bool resume = false;
        {
            std::lock_guard lock(transportMutex);
            resume = playing;
        }
        // Everything may have been queued already, with the feeder done.
        if (resume) startFeeder(self);
        feedWhileReady();

        std::lock_guard lock(transportMutex);
        [synchronizer setRate:playing ? 1.0f : 0.0f time:CMTimeMake(sample, static_cast<int32_t>(state->rate))];
    }

    // AirPods taking over from another device stop for about half a second just after they start. The renderer is not
    // flushed for it and its clock runs on, but its queue is late from then on and never recovers by itself.
    // Pausing and flushing stop the device too, only not under a running clock. Feeder queue only.
    void checkRunning(const std::shared_ptr<LiveSession>& self) {
        const auto running = audioProperty(outputDevice, deviceRunningAddress);
        if (!running) return;
        if (*running == 0) {
            if (CMTimebaseGetRate(synchronizer.timebase) > 0 && !CMTIME_IS_VALID(stalledAt)) {
                stalledAt = [synchronizer currentTime];
            }
        } else if (CMTIME_IS_VALID(stalledAt)) {
            NSLog(@"AudioRoll SpatialAudio output stopped for %.3f s; resynchronising",
                  CMTimeGetSeconds(CMTimeSubtract([synchronizer currentTime], stalledAt)));
            resynchronise(self, stalledAt);
        }
    }

    // Feeder queue only.
    void watchDefaultDevice() {
        if (outputDevice != kAudioObjectUnknown) {
            AudioObjectRemovePropertyListenerBlock(outputDevice, &deviceRunningAddress, listenerQueue, runningChanged);
        }
        stalledAt = kCMTimeInvalid;
        outputDevice = audioProperty(kAudioObjectSystemObject, defaultOutputAddress).value_or(kAudioObjectUnknown);
        if (outputDevice != kAudioObjectUnknown) {
            AudioObjectAddPropertyListenerBlock(outputDevice, &deviceRunningAddress, listenerQueue, runningChanged);
        }
    }

    void watchOutput(const std::shared_ptr<LiveSession>& self) {
        std::weak_ptr<LiveSession> weakSelf = self;
        dispatch_queue_t feeder = feederQueue;
        listenerQueue = dispatch_queue_create("dev.audioroll.spatial.output", DISPATCH_QUEUE_SERIAL);
        runningChanged = ^(UInt32, const AudioObjectPropertyAddress*) {
            dispatch_async(feeder, ^{
                auto locked = weakSelf.lock();
                if (locked && locked->alive.load(std::memory_order_acquire)) locked->checkRunning(locked);
            });
        };
        outputChanged = ^(UInt32, const AudioObjectPropertyAddress*) {
            dispatch_async(feeder, ^{
                auto locked = weakSelf.lock();
                if (locked && locked->alive.load(std::memory_order_acquire)) locked->watchDefaultDevice();
            });
        };
        AudioObjectAddPropertyListenerBlock(kAudioObjectSystemObject, &defaultOutputAddress, listenerQueue,
                                            outputChanged);
        dispatch_sync(feederQueue, ^{ watchDefaultDevice(); });
    }

    // Feeder queue only.
    void unwatchOutput() {
        if (!outputChanged) return;
        AudioObjectRemovePropertyListenerBlock(kAudioObjectSystemObject, &defaultOutputAddress, listenerQueue,
                                               outputChanged);
        if (outputDevice != kAudioObjectUnknown) {
            AudioObjectRemovePropertyListenerBlock(outputDevice, &deviceRunningAddress, listenerQueue, runningChanged);
        }
        outputDevice = kAudioObjectUnknown;
        outputChanged = runningChanged = nil;
    }
};

} // namespace

struct SpatialAudioEngine::Impl {
    std::shared_ptr<LiveSession> session;
    std::vector<SpatialSource> sources;
    SpatialSettings settings;
    double volume = 0.8;
    double gain = 1.0;
    bool repeat = false;
    bool running = false;

    void teardown() {
        // Here rather than on the last release, which can happen on the feeder queue.
        if (session) session->shutdown();
        session.reset();
        sources.clear();
        running = false;
    }

    ~Impl() { teardown(); }
};

bool SpatialAudioEngine::isSupported() noexcept { return true; }

bool SpatialAudioEngine::isHeadTrackingSupported() noexcept {
    if (@available(macOS 15.0, *)) return true;
    return false;
}

SpatialAudioEngine::SpatialAudioEngine() : impl_(std::make_unique<Impl>()) {}
SpatialAudioEngine::~SpatialAudioEngine() = default;

bool SpatialAudioEngine::prepare(const std::shared_ptr<const LoadedSound>& sound,
                                 std::vector<SpatialSource> sources,
                                 const SpatialSettings& settings,
                                 QString& error) {
    impl_->teardown();
    if (!sound || sound->rate == 0 || sources.empty()) {
        error = QStringLiteral("no audio sources available for spatial playback");
        return false;
    }

    @autoreleasepool {
        auto state = std::make_shared<SharedPlaybackState>();
        state->sound = sound;
        state->rate = sound->rate;
        state->loop = sound->loop;
        state->totalFrames = sources.front().frames;
        for (const auto& s : sources) state->totalFrames = std::max(state->totalFrames, s.frames);
        if (state->totalFrames == 0) {
            error = QStringLiteral("audio has zero frames");
            return false;
        }
        state->repeat.store(impl_->repeat, std::memory_order_relaxed);
        state->gain.store(static_cast<float>(impl_->gain), std::memory_order_relaxed);
        state->nodeCycles.assign(sources.size(), 0);
        state->metas.reserve(sources.size());
        for (const auto& s : sources) {
            auto meta = std::make_unique<SharedPlaybackState::SourceMeta>();
            meta->stem = s.stem;
            meta->samples = s.samples;
            meta->frames = s.frames;
            meta->stride = s.stride;
            meta->offset = s.offset;
            meta->muted.store(s.muted);
            state->metas.push_back(std::move(meta));
        }

        AVAudioChannelLayout* layout51 = [AVAudioChannelLayout layoutWithLayoutTag:kAudioChannelLayoutTag_MPEG_5_1_A];
        AVAudioFormat* deinterleaved51 = [[AVAudioFormat alloc] initStandardFormatWithSampleRate:sound->rate
                                                                                   channelLayout:layout51];
        AVAudioFormat* interleaved51 = [[AVAudioFormat alloc] initWithCommonFormat:AVAudioPCMFormatFloat32
                                                                        sampleRate:sound->rate
                                                                       interleaved:YES
                                                                     channelLayout:layout51];
        AVAudioFormat* monoFormat = [[AVAudioFormat alloc] initStandardFormatWithSampleRate:sound->rate channels:1];
        if (!layout51 || !deinterleaved51 || !interleaved51 || !monoFormat || !interleaved51.formatDescription) {
            error = QStringLiteral("failed to create 5.1 surround AVAudioFormat");
            return false;
        }

        AVAudioEngine* engine = [[AVAudioEngine alloc] init];
        NSError* nsErr = nil;
        if (![engine enableManualRenderingMode:AVAudioEngineManualRenderingModeRealtime
                                        format:deinterleaved51
                             maximumFrameCount:liveChunkFrames
                                         error:&nsErr]) {
            error = nsErrorString(nsErr);
            return false;
        }

        AVAudioEnvironmentNode* env = [[AVAudioEnvironmentNode alloc] init];
        [engine attachNode:env];

        NSMutableArray<AVAudioSourceNode*>* nodes = buildSpatialGraph(engine, env, state, sources, deinterleaved51,
                                                                      monoFormat, GraphOutput::Surround51, error);
        if (!nodes) return false;

        configureEnvironment(env, nodes, sources, settings, GraphOutput::Surround51);
        env.outputVolume = 1.0f;
        [engine prepare];
        if (![engine startAndReturnError:&nsErr]) {
            error = nsErrorString(nsErr);
            return false;
        }

        AVAudioPCMBuffer* renderBuffer = [[AVAudioPCMBuffer alloc] initWithPCMFormat:deinterleaved51
                                                                       frameCapacity:liveChunkFrames];
        if (!renderBuffer) {
            [engine stop];
            error = QStringLiteral("failed to allocate 5.1 render buffer");
            return false;
        }

        AVSampleBufferRenderSynchronizer* sync = [[AVSampleBufferRenderSynchronizer alloc] init];
        AVSampleBufferAudioRenderer* renderer = [[AVSampleBufferAudioRenderer alloc] init];
        if (!sync || !renderer) {
            [engine stop];
            error = QStringLiteral("AVSampleBufferAudioRenderer is unavailable in this environment");
            return false;
        }
        renderer.allowedAudioSpatializationFormats = AVAudioSpatializationFormatMonoStereoAndMultichannel;
        renderer.volume = static_cast<float>(impl_->volume);
        [sync addRenderer:renderer];
        [sync setRate:0.0f time:kCMTimeZero];

        auto session = std::make_shared<LiveSession>();
        session->engine = engine;
        session->environment = env;
        session->sourceNodes = nodes;
        session->manualRenderBlock = engine.manualRenderingBlock;
        session->renderBuffer = renderBuffer;
        session->cmFormatDesc =
            static_cast<CMAudioFormatDescriptionRef>(CFRetain(interleaved51.formatDescription));
        session->synchronizer = sync;
        session->audioRenderer = renderer;
        session->feederQueue = dispatch_queue_create("dev.audioroll.spatial.feeder", DISPATCH_QUEUE_SERIAL);
        session->state = state;

        // The queue is flushed when the output moves to another device, such as AirPods connecting.
        std::weak_ptr<LiveSession> weakSession = session;
        dispatch_queue_t feederQueue = session->feederQueue;
        session->flushObserver = [[NSNotificationCenter defaultCenter]
            addObserverForName:AVSampleBufferAudioRendererWasFlushedAutomaticallyNotification
                        object:renderer
                         queue:nil
                    usingBlock:^(NSNotification* note) {
                        NSValue* flushTime = note.userInfo[AVSampleBufferAudioRendererFlushTimeKey];
                        const CMTime heardUntil = flushTime ? flushTime.CMTimeValue : kCMTimeInvalid;
                        dispatch_async(feederQueue, ^{
                            auto locked = weakSession.lock();
                            if (!locked || !locked->alive.load(std::memory_order_acquire)) return;
                            locked->resynchronise(locked, heardUntil);
                        });
                    }];

        session->watchOutput(session);

        impl_->session = std::move(session);
        impl_->sources = std::move(sources);
        impl_->settings = settings;
        impl_->running = false;
    }
    return true;
}

bool SpatialAudioEngine::start() {
    if (!impl_->session || !impl_->session->synchronizer || !impl_->session->audioRenderer) return false;
    if (impl_->running) return true;
    @autoreleasepool {
        if (impl_->session->audioRenderer.status == AVQueuedSampleBufferRenderingStatusFailed) {
            return false;
        }
        impl_->session->startFeeder(impl_->session);
        impl_->session->setPlaying(true);
        impl_->running = true;
    }
    return true;
}

void SpatialAudioEngine::pause() {
    if (!impl_->session || !impl_->session->synchronizer) return;
    @autoreleasepool {
        impl_->session->setPlaying(false);
        impl_->running = false;
    }
}

void SpatialAudioEngine::stop() {
    if (!impl_->session) return;
    seek(0);
}

void SpatialAudioEngine::seek(std::uint64_t frame) {
    if (!impl_->session) return;
    @autoreleasepool {
        auto& s = *impl_->session;
        s.setPlaying(false);
        s.stopFeederAndWait();
        // On the feeder queue, so that it cannot interleave with a resynchronisation.
        LiveSession* session = &s;
        dispatch_sync(s.feederQueue, ^{
            {
                std::lock_guard lock(session->transportMutex);
                [session->synchronizer setRate:0.0f time:kCMTimeZero];
            }
            session->requeueFrom(frame, 0);
        });
        impl_->running = false;
    }
}

void SpatialAudioEngine::setRepeat(bool repeat) {
    impl_->repeat = repeat;
    if (impl_->session && impl_->session->state) {
        impl_->session->state->repeat.store(repeat, std::memory_order_relaxed);
        if (repeat && impl_->running && impl_->session->endQueued.load(std::memory_order_acquire)) {
            impl_->session->startFeeder(impl_->session);
        }
    }
}

void SpatialAudioEngine::setGain(double gain) {
    impl_->gain = gain;
    if (impl_->session && impl_->session->state) {
        impl_->session->state->gain.store(static_cast<float>(gain), std::memory_order_relaxed);
    }
}

void SpatialAudioEngine::setVolume(double volume) {
    impl_->volume = std::clamp(volume, 0.0, 1.0);
    if (impl_->session && impl_->session->audioRenderer) {
        impl_->session->audioRenderer.volume = static_cast<float>(impl_->volume);
    }
}

void SpatialAudioEngine::updateSettings(const SpatialSettings& settings) {
    impl_->settings = settings;
    if (impl_->session && impl_->session->environment && impl_->session->sourceNodes) {
        @autoreleasepool {
            std::lock_guard renderLock(impl_->session->renderMutex);
            configureEnvironment(impl_->session->environment, impl_->session->sourceNodes, impl_->sources, settings,
                                 GraphOutput::Surround51);
        }
    }
}

void SpatialAudioEngine::updateSourcePosition(int index, const SpatialPosition& position) {
    if (index < 0 || static_cast<std::size_t>(index) >= impl_->sources.size()) return;
    impl_->sources[static_cast<std::size_t>(index)].position = position;
    if (impl_->sources[static_cast<std::size_t>(index)].lfe) return; // LFE is non-directional.
    if (impl_->session && impl_->session->sourceNodes &&
        static_cast<NSUInteger>(index) < impl_->session->sourceNodes.count) {
        const auto cart = toCartesian(position, impl_->settings.spread);
        std::lock_guard renderLock(impl_->session->renderMutex);
        impl_->session->sourceNodes[static_cast<NSUInteger>(index)].position =
            AVAudioMake3DPoint(cart.x, cart.y, cart.z);
    }
}

void SpatialAudioEngine::updateSourceMuted(int index, bool muted) {
    if (index < 0 || static_cast<std::size_t>(index) >= impl_->sources.size()) return;
    const auto idx = static_cast<std::size_t>(index);
    impl_->sources[idx].muted = muted;
    if (impl_->session && impl_->session->state && idx < impl_->session->state->metas.size()) {
        impl_->session->state->metas[idx]->muted.store(muted, std::memory_order_relaxed);
    }
}

bool SpatialAudioEngine::isRunning() const noexcept { return impl_->running; }

bool SpatialAudioEngine::atEnd() const noexcept {
    if (!impl_->session || !impl_->session->state || !impl_->session->synchronizer) return false;
    if (impl_->session->state->repeat.load(std::memory_order_relaxed)) return false;
    if (!impl_->session->endQueued.load(std::memory_order_acquire)) return false;

    const CMTime now = [impl_->session->synchronizer currentTime];
    if (CMTIME_IS_INVALID(now)) return false;
    const double nowSamples = std::max(0.0, CMTimeGetSeconds(now) * impl_->session->state->rate);
    const std::int64_t base = impl_->session->basePtsSample.load(std::memory_order_relaxed);
    const double heard = nowSamples - double(base);
    std::lock_guard lock(impl_->session->state->mutex);
    return impl_->session->state->masterPos >= impl_->session->state->totalFrames &&
           heard >= double(impl_->session->state->served);
}

std::uint64_t SpatialAudioEngine::frames() const noexcept {
    return impl_->session && impl_->session->state ? impl_->session->state->totalFrames : 0;
}

std::uint64_t SpatialAudioEngine::position() const noexcept {
    if (!impl_->session || !impl_->session->state) return 0;
    std::lock_guard lock(impl_->session->state->mutex);
    return impl_->session->state->masterPos;
}

double SpatialAudioEngine::audibleFrame() const noexcept {
    if (!impl_->session || !impl_->session->state || !impl_->session->synchronizer) return 0.0;
    const CMTime now = [impl_->session->synchronizer currentTime];
    const double nowSamples = CMTIME_IS_VALID(now) ? std::max(0.0, CMTimeGetSeconds(now) * impl_->session->state->rate)
                                                   : 0.0;
    const std::int64_t base = impl_->session->basePtsSample.load(std::memory_order_relaxed);
    return impl_->session->state->audibleFrameAtHeard(nowSamples - double(base));
}

double SpatialAudioEngine::guard() const noexcept {
    return impl_->session && impl_->session->state
               ? static_cast<double>(impl_->session->state->guard.load(std::memory_order_relaxed))
               : 1.0;
}

namespace {

// Renders `sources` offline through the same graph live playback uses, into interleaved float frames.
bool renderGraphOffline(const LoadedSound& sound,
                        const std::vector<SpatialSource>& sources,
                        const SpatialSettings& settings,
                        double gain,
                        GraphOutput output,
                        std::vector<float>& rendered,
                        QString& error,
                        const std::atomic<bool>* cancel = nullptr) {
    rendered.clear();
    if (sound.rate == 0 || sources.empty()) {
        error = QStringLiteral("no spatial audio sources to render");
        return false;
    }

    auto state = std::make_shared<SharedPlaybackState>();
    state->rate = sound.rate;
    state->loop = std::nullopt;
    state->totalFrames = sources.front().frames;
    for (const auto& s : sources) state->totalFrames = std::max(state->totalFrames, s.frames);
    if (state->totalFrames == 0) {
        error = QStringLiteral("audio has zero frames");
        return false;
    }
    state->gain.store(static_cast<float>(gain), std::memory_order_relaxed);
    state->nodeCycles.assign(sources.size(), 0);
    state->metas.reserve(sources.size());
    for (const auto& s : sources) {
        auto meta = std::make_unique<SharedPlaybackState::SourceMeta>();
        meta->stem = s.stem;
        meta->samples = s.samples;
        meta->frames = s.frames;
        meta->stride = s.stride;
        meta->offset = s.offset;
        meta->muted.store(s.muted);
        state->metas.push_back(std::move(meta));
    }

    AVAudioEngine* engine = [[AVAudioEngine alloc] init];
    AVAudioFormat* outputFormat = nil;
    if (output == GraphOutput::Surround51) {
        AVAudioChannelLayout* layout51 = [AVAudioChannelLayout layoutWithLayoutTag:kAudioChannelLayoutTag_MPEG_5_1_A];
        outputFormat = [[AVAudioFormat alloc] initStandardFormatWithSampleRate:sound.rate channelLayout:layout51];
    } else {
        outputFormat = [[AVAudioFormat alloc] initStandardFormatWithSampleRate:sound.rate channels:2];
    }
    AVAudioFormat* monoFormat = [[AVAudioFormat alloc] initStandardFormatWithSampleRate:sound.rate channels:1];
    if (!outputFormat || !monoFormat) {
        error = QStringLiteral("failed to create AVAudioFormat for offline render");
        return false;
    }
    const AVAudioChannelCount channels = outputFormat.channelCount;

    constexpr AVAudioFrameCount maxFramesPerSlice = 4096;
    NSError* nsErr = nil;
    if (![engine enableManualRenderingMode:AVAudioEngineManualRenderingModeOffline
                                    format:outputFormat
                         maximumFrameCount:maxFramesPerSlice
                                     error:&nsErr]) {
        error = nsErrorString(nsErr);
        return false;
    }

    AVAudioEnvironmentNode* env = [[AVAudioEnvironmentNode alloc] init];
    [engine attachNode:env];
    NSMutableArray<AVAudioSourceNode*>* nodes =
        buildSpatialGraph(engine, env, state, sources, outputFormat, monoFormat, output, error);
    if (!nodes) return false;

    configureEnvironment(env, nodes, sources, settings, output);
    env.outputVolume = 1.0f;
    [engine prepare];

    if (![engine startAndReturnError:&nsErr]) {
        error = nsErrorString(nsErr);
        return false;
    }

    AVAudioPCMBuffer* buffer = [[AVAudioPCMBuffer alloc] initWithPCMFormat:outputFormat frameCapacity:maxFramesPerSlice];
    if (!buffer) {
        error = QStringLiteral("failed to allocate offline render buffer");
        [engine stop];
        return false;
    }

    rendered.reserve(static_cast<std::size_t>(state->totalFrames) * channels);
    std::uint64_t remaining = state->totalFrames;
    while (remaining > 0) {
        if (cancel && cancel->load()) {
            error = QStringLiteral("cancelled");
            [engine stop];
            return false;
        }
        const AVAudioFrameCount toRender =
            static_cast<AVAudioFrameCount>(std::min<std::uint64_t>(remaining, maxFramesPerSlice));
        const auto status = [engine renderOffline:toRender toBuffer:buffer error:&nsErr];
        if (status == AVAudioEngineManualRenderingStatusError) {
            error = nsErrorString(nsErr);
            [engine stop];
            return false;
        }
        if (status == AVAudioEngineManualRenderingStatusInsufficientDataFromInputNode) {
            break;
        }
        const AVAudioFrameCount got = buffer.frameLength;
        if (got == 0) break;
        float* const* data = buffer.floatChannelData;
        for (AVAudioFrameCount i = 0; i < got; ++i) {
            for (AVAudioChannelCount c = 0; c < channels; ++c) rendered.push_back(data[c][i]);
        }
        remaining -= std::min<std::uint64_t>(remaining, got);
    }
    [engine stop];
    return true;
}

} // namespace

bool SpatialAudioEngine::renderOffline(const LoadedSound& sound,
                                       const std::vector<SpatialSource>& sources,
                                       const SpatialSettings& settings,
                                       double gain,
                                       std::vector<std::int16_t>& outStereo,
                                       QString& error,
                                       const std::atomic<bool>* cancel) {
    outStereo.clear();
    @autoreleasepool {
        std::vector<float> rendered;
        if (!renderGraphOffline(sound, sources, settings, gain, GraphOutput::Binaural, rendered, error, cancel))
            return false;

        float peak = 0.0f;
        for (const float s : rendered) peak = std::max(peak, std::abs(s));
        const double clipScale = peak > 0.99f ? 0.99 / peak : 1.0;

        outStereo.resize(rendered.size());
        for (std::size_t i = 0; i < rendered.size(); ++i) {
            outStereo[i] = scaleTo16(static_cast<double>(rendered[i]) * 32767.0, clipScale);
        }
    }
    return true;
}

bool SpatialAudioEngine::renderOfflineSurround(const LoadedSound& sound,
                                               const std::vector<SpatialSource>& sources,
                                               const SpatialSettings& settings,
                                               double gain,
                                               std::vector<float>& out51,
                                               QString& error) {
    @autoreleasepool {
        return renderGraphOffline(sound, sources, settings, gain, GraphOutput::Surround51, out51, error);
    }
}

}
