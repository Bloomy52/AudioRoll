#include "basic_pitch.hpp"

#import <CoreML/CoreML.h>
#import <Foundation/Foundation.h>

#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <mutex>

namespace audioroll::basic_pitch {

namespace {

std::mutex& modelMutex() {
    static std::mutex mutex;
    return mutex;
}

NSString* findModelPath() {
    if (const char* env = std::getenv("AUDIOROLL_BASIC_PITCH_MODEL")) {
        NSString* path = [NSString stringWithUTF8String:env];
        if ([[NSFileManager defaultManager] fileExistsAtPath:path]) return path;
    }
    if (NSURL* url = [[NSBundle mainBundle] URLForResource:@"nmp" withExtension:@"mlmodelc"]) {
        if ([[NSFileManager defaultManager] fileExistsAtPath:url.path]) return url.path;
    }
#ifdef AUDIOROLL_BASIC_PITCH_MODEL_DIR
    {
        NSString* fallback = @AUDIOROLL_BASIC_PITCH_MODEL_DIR;
        if ([[NSFileManager defaultManager] fileExistsAtPath:fallback]) return fallback;
    }
#endif
    return nil;
}

MLModel* loadModelLocked(bool& attempted) {
    static MLModel* cached = nil;
    if (attempted) return cached;
    attempted = true;

    NSString* path = findModelPath();
    if (!path) return nil;
    NSURL* url = [NSURL fileURLWithPath:path];

    const MLComputeUnits units[] = {MLComputeUnitsAll, MLComputeUnitsCPUOnly};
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

float halfToFloat(std::uint16_t h) {
    const std::uint32_t sign = std::uint32_t(h & 0x8000u) << 16;
    const std::uint32_t exp = (h >> 10) & 0x1Fu;
    const std::uint32_t mant = h & 0x03FFu;
    std::uint32_t bits = 0;
    if (exp == 0) {
        if (mant == 0) {
            bits = sign;
        } else {
            std::uint32_t m = mant;
            std::uint32_t e = 127 - 15 + 1;
            while ((m & 0x0400u) == 0) {
                m <<= 1;
                --e;
            }
            m &= 0x03FFu;
            bits = sign | (e << 23) | (m << 13);
        }
    } else if (exp == 31) {
        bits = sign | 0x7F800000u | (mant << 13);
    } else {
        bits = sign | ((exp + (127 - 15)) << 23) | (mant << 13);
    }
    float out = 0;
    std::memcpy(&out, &bits, sizeof(out));
    return out;
}

bool copyOutput2D(MLMultiArray* array, std::size_t rows, std::size_t cols, std::vector<float>& dst) {
    if (!array || array.shape.count < 3) return false;
    if (array.shape[1].unsignedLongValue != rows || array.shape[2].unsignedLongValue != cols) return false;

    const auto sRow = array.strides[1].longLongValue;
    const auto sCol = array.strides[2].longLongValue;
    dst.resize(rows * cols);

    if (array.dataType == MLMultiArrayDataTypeFloat32) {
        const auto* ptr = static_cast<const float*>(array.dataPointer);
        if (sRow == static_cast<long long>(cols) && sCol == 1) {
            std::memcpy(dst.data(), ptr, rows * cols * sizeof(float));
        } else {
            for (std::size_t r = 0; r < rows; ++r) {
                const auto* rowPtr = ptr + static_cast<std::ptrdiff_t>(r) * sRow;
                for (std::size_t c = 0; c < cols; ++c)
                    dst[r * cols + c] = rowPtr[static_cast<std::ptrdiff_t>(c) * sCol];
            }
        }
        return true;
    }
    if (array.dataType == MLMultiArrayDataTypeFloat16) {
        const auto* ptr = static_cast<const std::uint16_t*>(array.dataPointer);
        for (std::size_t r = 0; r < rows; ++r) {
            const auto* rowPtr = ptr + static_cast<std::ptrdiff_t>(r) * sRow;
            for (std::size_t c = 0; c < cols; ++c)
                dst[r * cols + c] = halfToFloat(rowPtr[static_cast<std::ptrdiff_t>(c) * sCol]);
        }
        return true;
    }
    if (array.dataType == MLMultiArrayDataTypeDouble) {
        const auto* ptr = static_cast<const double*>(array.dataPointer);
        for (std::size_t r = 0; r < rows; ++r) {
            const auto* rowPtr = ptr + static_cast<std::ptrdiff_t>(r) * sRow;
            for (std::size_t c = 0; c < cols; ++c)
                dst[r * cols + c] = static_cast<float>(rowPtr[static_cast<std::ptrdiff_t>(c) * sCol]);
        }
        return true;
    }
    return false;
}

bool attemptedLoad = false;

} // namespace

bool available() {
    std::lock_guard<std::mutex> lock(modelMutex());
    return loadModelLocked(attemptedLoad) != nil;
}

namespace detail {

bool runWindow(const float* input43844, RawWindow& out) {
    if (!input43844) return false;
    @autoreleasepool {
        std::lock_guard<std::mutex> lock(modelMutex());
        MLModel* model = loadModelLocked(attemptedLoad);
        if (!model) return false;

        NSError* error = nil;
        MLMultiArray* input = [[MLMultiArray alloc]
            initWithShape:@[@1, @(windowSamples), @1]
                 dataType:MLMultiArrayDataTypeFloat32
                    error:&error];
        if (!input || error) return false;

        const auto stride = input.strides[1].longLongValue;
        float* dst = static_cast<float*>(input.dataPointer);
        if (stride == 1) {
            std::memcpy(dst, input43844, windowSamples * sizeof(float));
        } else {
            for (std::size_t i = 0; i < windowSamples; ++i)
                dst[static_cast<std::ptrdiff_t>(i) * stride] = input43844[i];
        }

        MLDictionaryFeatureProvider* provider = [[MLDictionaryFeatureProvider alloc]
            initWithDictionary:@{@"input_2": [MLFeatureValue featureValueWithMultiArray:input]}
                         error:&error];
        if (!provider || error) return false;

        id<MLFeatureProvider> result = [model predictionFromFeatures:provider error:&error];
        if (!result || error) return false;

        MLMultiArray* note = [result featureValueForName:@"Identity_1"].multiArrayValue;
        MLMultiArray* onset = [result featureValueForName:@"Identity_2"].multiArrayValue;
        MLMultiArray* contour = [result featureValueForName:@"Identity"].multiArrayValue;

        return copyOutput2D(note, windowFrames, freqBins, out.note) &&
               copyOutput2D(onset, windowFrames, freqBins, out.onset) &&
               copyOutput2D(contour, windowFrames, contourBins, out.contour);
    }
}

} // namespace detail

} // namespace audioroll::basic_pitch
