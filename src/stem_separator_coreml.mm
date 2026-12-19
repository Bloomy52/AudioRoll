#include "stem_separator.hpp"

#import <CoreML/CoreML.h>
#import <Foundation/Foundation.h>

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <mutex>

namespace audioroll::stems::detail {

namespace {

std::mutex& modelMutex() {
    static std::mutex mutex;
    return mutex;
}

NSString* findModelPath() {
    if (const char* env = std::getenv("AUDIOROLL_STEM_MODEL")) {
        NSString* path = [NSString stringWithUTF8String:env];
        if ([[NSFileManager defaultManager] fileExistsAtPath:path]) return path;
    }
    if (NSURL* url = [[NSBundle mainBundle] URLForResource:@"htdemucs_core" withExtension:@"mlmodelc"]) {
        if ([[NSFileManager defaultManager] fileExistsAtPath:url.path]) return url.path;
    }
#ifdef AUDIOROLL_STEM_MODEL_DIR
    {
        NSString* fallback = @AUDIOROLL_STEM_MODEL_DIR;
        if ([[NSFileManager defaultManager] fileExistsAtPath:fallback]) return fallback;
    }
#endif
    return nil;
}

bool attemptedLoad = false;

MLModel* loadModelLocked() {
    static MLModel* cached = nil;
    if (attemptedLoad) return cached;
    attemptedLoad = true;

    NSString* path = findModelPath();
    if (!path) return nil;
    NSURL* url = [NSURL fileURLWithPath:path];

    // The GPU runs this network fastest; the Neural Engine and the CPU alone are both about 2.4 times slower.
    const MLComputeUnits units[] = {MLComputeUnitsCPUAndGPU, MLComputeUnitsAll, MLComputeUnitsCPUOnly};
    for (MLComputeUnits computeUnits : units) {
        MLModelConfiguration* config = [[MLModelConfiguration alloc] init];
        config.computeUnits = computeUnits;
        NSError* error = nil;
        MLModel* model = [MLModel modelWithContentsOfURL:url configuration:config error:&error];
        if (model && !error) {
            cached = model;
            return cached;
        }
    }
    return nil;
}

MLMultiArray* makeInput(NSArray<NSNumber*>* shape, const float* data, std::size_t count) {
    NSError* error = nil;
    MLMultiArray* array = [[MLMultiArray alloc] initWithShape:shape dataType:MLMultiArrayDataTypeFloat32 error:&error];
    if (!array || error) return nil;
    std::memcpy(array.dataPointer, data, count * sizeof(float));
    return array;
}

// Copies one slice of an output array into a dense float buffer, whatever its strides and precision. The leading axes
// are fixed at `fixed` (the batch and the source), and `dims` are the extents of the axes that remain.
bool copyOut(MLMultiArray* array, const std::vector<std::size_t>& fixed, const std::vector<std::size_t>& dims,
             float* dst) {
    if (!array) return false;
    const auto rank = array.shape.count;
    if (rank != fixed.size() + dims.size()) return false;
    std::ptrdiff_t base = 0;
    for (std::size_t i = 0; i < fixed.size(); ++i) base += std::ptrdiff_t(fixed[i]) * array.strides[i].longLongValue;
    std::vector<std::ptrdiff_t> strides(dims.size());
    for (std::size_t i = 0; i < dims.size(); ++i) strides[i] = array.strides[fixed.size() + i].longLongValue;

    const bool half = array.dataType == MLMultiArrayDataTypeFloat16;
    if (!half && array.dataType != MLMultiArrayDataTypeFloat32) return false;
    const auto read = [&](std::ptrdiff_t at) -> float {
        if (half) return float(static_cast<const _Float16*>(array.dataPointer)[at]);
        return static_cast<const float*>(array.dataPointer)[at];
    };

    std::size_t inner = dims.back(), outer = 1;
    for (std::size_t i = 0; i + 1 < dims.size(); ++i) outer *= dims[i];
    const auto innerStride = strides.back();
    std::vector<std::size_t> counter(dims.size() - 1, 0);
    for (std::size_t o = 0; o < outer; ++o) {
        std::ptrdiff_t at = base;
        for (std::size_t i = 0; i < counter.size(); ++i) at += std::ptrdiff_t(counter[i]) * strides[i];
        float* row = dst + o * inner;
        if (!half && innerStride == 1) {
            std::memcpy(row, static_cast<const float*>(array.dataPointer) + at, inner * sizeof(float));
        } else {
            for (std::size_t i = 0; i < inner; ++i) row[i] = read(at + std::ptrdiff_t(i) * innerStride);
        }
        for (std::size_t i = counter.size(); i-- > 0;) {
            if (++counter[i] < dims[i]) break;
            counter[i] = 0;
        }
    }
    return true;
}

} // namespace

bool modelAvailable() {
    std::lock_guard<std::mutex> lock(modelMutex());
    return loadModelLocked() != nil;
}

bool runCore(const float* mag, const float* mix, float* vocalSpec, float* vocalTime) {
    if (!mag || !mix || !vocalSpec || !vocalTime) return false;
    @autoreleasepool {
        std::lock_guard<std::mutex> lock(modelMutex());
        MLModel* model = loadModelLocked();
        if (!model) return false;

        MLMultiArray* magArray =
            makeInput(@[@1, @4, @(freqBins), @(segmentFrames)], mag, 4 * freqBins * segmentFrames);
        MLMultiArray* mixArray = makeInput(@[@1, @2, @(segmentSamples)], mix, 2 * segmentSamples);
        if (!magArray || !mixArray) return false;

        NSError* error = nil;
        MLDictionaryFeatureProvider* features = [[MLDictionaryFeatureProvider alloc]
            initWithDictionary:@{@"mag": magArray, @"mix": mixArray}
                         error:&error];
        if (!features || error) return false;
        id<MLFeatureProvider> result = [model predictionFromFeatures:features error:&error];
        if (!result || error) return false;

        MLMultiArray* x = [result featureValueForName:@"x"].multiArrayValue;     // [1, sources, 4, freqBins, frames]
        MLMultiArray* xt = [result featureValueForName:@"xt"].multiArrayValue;   // [1, sources, 2, samples]
        return copyOut(x, {0, vocalSource}, {4, freqBins, segmentFrames}, vocalSpec) &&
               copyOut(xt, {0, vocalSource}, {2, segmentSamples}, vocalTime);
    }
}

} // namespace audioroll::stems::detail
