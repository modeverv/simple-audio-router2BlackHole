#include <CoreAudio/CoreAudio.h>
#include <CoreFoundation/CoreFoundation.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cctype>
#include <cstddef>
#include <cmath>
#include <csignal>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iomanip>
#include <iostream>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

namespace {

std::atomic<bool> g_shouldStop{false};

void handleSignal(int) {
    g_shouldStop.store(true);
}

struct Options {
    bool listDevices = false;
    std::string inputDevice;
    UInt32 inputChannel = 0;
    std::string outputDevice;
    double sampleRate = 48000.0;
    UInt32 bufferSize = 256;
    float gain = 1.0f;
    bool monoToStereo = true;
};

struct DeviceInfo {
    AudioDeviceID id = kAudioObjectUnknown;
    std::string name;
    UInt32 inputChannels = 0;
    UInt32 outputChannels = 0;
};

struct RingBuffer {
    explicit RingBuffer(size_t capacityFrames)
        : capacity(capacityFrames + 1), data(capacity, 0.0f) {}

    size_t write(const float *src, size_t frames) {
        size_t written = 0;
        while (written < frames) {
            const size_t w = writeIndex.load(std::memory_order_relaxed);
            const size_t r = readIndex.load(std::memory_order_acquire);
            const size_t next = (w + 1) % capacity;
            if (next == r) {
                break;
            }
            data[w] = src[written++];
            writeIndex.store(next, std::memory_order_release);
        }
        return written;
    }

    size_t read(float *dst, size_t frames) {
        size_t read = 0;
        while (read < frames) {
            const size_t r = readIndex.load(std::memory_order_relaxed);
            const size_t w = writeIndex.load(std::memory_order_acquire);
            if (r == w) {
                break;
            }
            dst[read++] = data[r];
            readIndex.store((r + 1) % capacity, std::memory_order_release);
        }
        return read;
    }

    size_t capacity;
    std::vector<float> data;
    std::atomic<size_t> writeIndex{0};
    std::atomic<size_t> readIndex{0};
};

struct RouterState {
    AudioDeviceID inputDevice = kAudioObjectUnknown;
    AudioDeviceID outputDevice = kAudioObjectUnknown;
    AudioDeviceIOProcID inputProc = nullptr;
    AudioDeviceIOProcID outputProc = nullptr;
    UInt32 inputChannel = 0;
    float gain = 1.0f;
    bool monoToStereo = true;
    RingBuffer ring;
    std::vector<float> inputScratch;
    std::vector<float> outputScratch;
    std::atomic<float> peak{0.0f};
    std::atomic<uint64_t> underruns{0};
    std::atomic<uint64_t> overruns{0};

    RouterState(UInt32 sampleRate, UInt32 bufferSize)
        : ring(static_cast<size_t>(sampleRate) * 2),
          inputScratch(std::max<UInt32>(bufferSize * 4, 4096), 0.0f),
          outputScratch(std::max<UInt32>(bufferSize * 4, 4096), 0.0f) {}
};

void check(OSStatus status, const char *what) {
    if (status == noErr) {
        return;
    }
    char code[5] = {};
    *reinterpret_cast<UInt32 *>(code) = CFSwapInt32HostToBig(static_cast<UInt32>(status));
    if (std::isprint(static_cast<unsigned char>(code[0])) &&
        std::isprint(static_cast<unsigned char>(code[1])) &&
        std::isprint(static_cast<unsigned char>(code[2])) &&
        std::isprint(static_cast<unsigned char>(code[3]))) {
        throw std::runtime_error(std::string(what) + " failed: '" + code + "'");
    }
    throw std::runtime_error(std::string(what) + " failed: " + std::to_string(status));
}

AudioObjectPropertyAddress prop(AudioObjectPropertySelector selector,
                                AudioObjectPropertyScope scope,
                                AudioObjectPropertyElement element = kAudioObjectPropertyElementMain) {
    return AudioObjectPropertyAddress{selector, scope, element};
}

std::string cfStringToStd(CFStringRef str) {
    if (!str) {
        return {};
    }
    char buffer[512];
    if (CFStringGetCString(str, buffer, sizeof(buffer), kCFStringEncodingUTF8)) {
        return buffer;
    }
    return {};
}

std::string getDeviceName(AudioDeviceID id) {
    CFStringRef name = nullptr;
    UInt32 size = sizeof(name);
    auto address = prop(kAudioObjectPropertyName, kAudioObjectPropertyScopeGlobal);
    check(AudioObjectGetPropertyData(id, &address, 0, nullptr, &size, &name), "AudioObjectGetPropertyData(name)");
    std::string result = cfStringToStd(name);
    if (name) {
        CFRelease(name);
    }
    return result;
}

UInt32 channelCount(AudioDeviceID id, AudioObjectPropertyScope scope) {
    auto address = prop(kAudioDevicePropertyStreamConfiguration, scope);
    UInt32 size = 0;
    OSStatus status = AudioObjectGetPropertyDataSize(id, &address, 0, nullptr, &size);
    if (status != noErr || size == 0) {
        return 0;
    }

    std::vector<std::byte> storage(size);
    auto *list = reinterpret_cast<AudioBufferList *>(storage.data());
    check(AudioObjectGetPropertyData(id, &address, 0, nullptr, &size, list),
          "AudioObjectGetPropertyData(stream configuration)");

    UInt32 channels = 0;
    for (UInt32 i = 0; i < list->mNumberBuffers; ++i) {
        channels += list->mBuffers[i].mNumberChannels;
    }
    return channels;
}

std::vector<DeviceInfo> devices() {
    auto address = prop(kAudioHardwarePropertyDevices, kAudioObjectPropertyScopeGlobal);
    UInt32 size = 0;
    check(AudioObjectGetPropertyDataSize(kAudioObjectSystemObject, &address, 0, nullptr, &size),
          "AudioObjectGetPropertyDataSize(devices)");

    std::vector<AudioDeviceID> ids(size / sizeof(AudioDeviceID));
    check(AudioObjectGetPropertyData(kAudioObjectSystemObject, &address, 0, nullptr, &size, ids.data()),
          "AudioObjectGetPropertyData(devices)");

    std::vector<DeviceInfo> result;
    result.reserve(ids.size());
    for (AudioDeviceID id : ids) {
        DeviceInfo info;
        info.id = id;
        info.name = getDeviceName(id);
        info.inputChannels = channelCount(id, kAudioDevicePropertyScopeInput);
        info.outputChannels = channelCount(id, kAudioDevicePropertyScopeOutput);
        result.push_back(info);
    }
    std::sort(result.begin(), result.end(), [](const DeviceInfo &a, const DeviceInfo &b) {
        return a.name < b.name;
    });
    return result;
}

std::string lower(std::string value) {
    std::transform(value.begin(), value.end(), value.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    return value;
}

bool isUnsignedInteger(const std::string &value) {
    return !value.empty() &&
           std::all_of(value.begin(), value.end(), [](unsigned char c) {
               return std::isdigit(c);
           });
}

DeviceInfo findDevice(const std::vector<DeviceInfo> &all,
                      const std::string &needle,
                      bool input) {
    std::vector<DeviceInfo> matches;
    if (isUnsignedInteger(needle)) {
        const AudioDeviceID requestedID = static_cast<AudioDeviceID>(std::stoul(needle));
        for (const auto &device : all) {
            const bool hasDirection = input ? device.inputChannels > 0 : device.outputChannels > 0;
            if (hasDirection && device.id == requestedID) {
                matches.push_back(device);
            }
        }
    } else {
        const std::string query = lower(needle);
        for (const auto &device : all) {
            const bool hasDirection = input ? device.inputChannels > 0 : device.outputChannels > 0;
            if (hasDirection && lower(device.name).find(query) != std::string::npos) {
                matches.push_back(device);
            }
        }
    }

    if (matches.empty()) {
        const std::string kind = isUnsignedInteger(needle) ? "id" : "name";
        throw std::runtime_error("No " + std::string(input ? "input" : "output") +
                                 " device matches " + kind + ": " + needle);
    }
    if (matches.size() > 1) {
        std::cerr << "Ambiguous " << (input ? "input" : "output") << " device: " << needle << "\n";
        for (const auto &match : matches) {
            std::cerr << "  - " << match.name << " [id " << match.id << "]"
                      << " (in " << match.inputChannels
                      << "ch, out " << match.outputChannels << "ch)\n";
        }
        throw std::runtime_error("Please use a more specific device substring or the exact device id");
    }
    return matches.front();
}

double nominalSampleRate(AudioDeviceID id) {
    Float64 rate = 0;
    UInt32 size = sizeof(rate);
    auto address = prop(kAudioDevicePropertyNominalSampleRate, kAudioObjectPropertyScopeGlobal);
    check(AudioObjectGetPropertyData(id, &address, 0, nullptr, &size, &rate),
          "AudioObjectGetPropertyData(nominal sample rate)");
    return rate;
}

void requireSampleRate(AudioDeviceID id, const std::string &name, double expected) {
    const double actual = nominalSampleRate(id);
    if (std::fabs(actual - expected) > 1.0) {
        throw std::runtime_error(name + " sample rate is " + std::to_string(actual) +
                                 " Hz; expected " + std::to_string(expected) +
                                 " Hz. Set the device to 48 kHz in Audio MIDI Setup.");
    }
}

void setBufferSize(AudioDeviceID id, UInt32 frames) {
    UInt32 value = frames;
    auto address = prop(kAudioDevicePropertyBufferFrameSize, kAudioObjectPropertyScopeGlobal);
    OSStatus status = AudioObjectSetPropertyData(id, &address, 0, nullptr, sizeof(value), &value);
    if (status != noErr) {
        std::cerr << "warning: could not set buffer size on device " << id
                  << " to " << frames << " frames\n";
    }
}

float readInputSample(const AudioBufferList *input, UInt32 channel, UInt32 frame) {
    UInt32 baseChannel = 0;
    for (UInt32 i = 0; i < input->mNumberBuffers; ++i) {
        const AudioBuffer &buffer = input->mBuffers[i];
        if (channel >= baseChannel && channel < baseChannel + buffer.mNumberChannels) {
            const UInt32 channelInBuffer = channel - baseChannel;
            const float *samples = static_cast<const float *>(buffer.mData);
            if (buffer.mNumberChannels == 1) {
                return samples[frame];
            }
            return samples[frame * buffer.mNumberChannels + channelInBuffer];
        }
        baseChannel += buffer.mNumberChannels;
    }
    return 0.0f;
}

OSStatus inputCallback(AudioDeviceID,
                       const AudioTimeStamp *,
                       const AudioBufferList *inInputData,
                       const AudioTimeStamp *,
                       AudioBufferList *,
                       const AudioTimeStamp *,
                       void *clientData) {
    auto *state = static_cast<RouterState *>(clientData);
    if (!inInputData || inInputData->mNumberBuffers == 0) {
        return noErr;
    }

    UInt32 frames = 0;
    for (UInt32 i = 0; i < inInputData->mNumberBuffers; ++i) {
        const AudioBuffer &buffer = inInputData->mBuffers[i];
        if (buffer.mData && buffer.mNumberChannels > 0) {
            frames = std::max(frames, buffer.mDataByteSize / static_cast<UInt32>(sizeof(float) * buffer.mNumberChannels));
        }
    }
    if (frames == 0) {
        return noErr;
    }
    if (state->inputScratch.size() < frames) {
        frames = static_cast<UInt32>(state->inputScratch.size());
        state->overruns.fetch_add(1, std::memory_order_relaxed);
    }

    float localPeak = 0.0f;
    for (UInt32 frame = 0; frame < frames; ++frame) {
        const float sample = readInputSample(inInputData, state->inputChannel, frame) * state->gain;
        state->inputScratch[frame] = sample;
        localPeak = std::max(localPeak, std::fabs(sample));
    }

    const size_t written = state->ring.write(state->inputScratch.data(), frames);
    if (written < frames) {
        state->overruns.fetch_add(1, std::memory_order_relaxed);
    }

    float oldPeak = state->peak.load(std::memory_order_relaxed);
    while (localPeak > oldPeak &&
           !state->peak.compare_exchange_weak(oldPeak, localPeak, std::memory_order_relaxed)) {}
    return noErr;
}

void clearOutput(AudioBufferList *output) {
    if (!output) {
        return;
    }
    for (UInt32 i = 0; i < output->mNumberBuffers; ++i) {
        std::memset(output->mBuffers[i].mData, 0, output->mBuffers[i].mDataByteSize);
    }
}

void writeOutputSample(AudioBufferList *output, UInt32 channel, UInt32 frame, float value) {
    UInt32 baseChannel = 0;
    for (UInt32 i = 0; i < output->mNumberBuffers; ++i) {
        AudioBuffer &buffer = output->mBuffers[i];
        if (channel >= baseChannel && channel < baseChannel + buffer.mNumberChannels) {
            const UInt32 channelInBuffer = channel - baseChannel;
            float *samples = static_cast<float *>(buffer.mData);
            if (buffer.mNumberChannels == 1) {
                samples[frame] = value;
            } else {
                samples[frame * buffer.mNumberChannels + channelInBuffer] = value;
            }
            return;
        }
        baseChannel += buffer.mNumberChannels;
    }
}

OSStatus outputCallback(AudioDeviceID,
                        const AudioTimeStamp *,
                        const AudioBufferList *,
                        const AudioTimeStamp *,
                        AudioBufferList *outOutputData,
                        const AudioTimeStamp *,
                        void *clientData) {
    auto *state = static_cast<RouterState *>(clientData);
    if (!outOutputData || outOutputData->mNumberBuffers == 0) {
        return noErr;
    }

    UInt32 frames = 0;
    for (UInt32 i = 0; i < outOutputData->mNumberBuffers; ++i) {
        const AudioBuffer &buffer = outOutputData->mBuffers[i];
        if (buffer.mData && buffer.mNumberChannels > 0) {
            frames = std::max(frames, buffer.mDataByteSize / static_cast<UInt32>(sizeof(float) * buffer.mNumberChannels));
        }
    }
    if (frames == 0) {
        return noErr;
    }
    if (state->outputScratch.size() < frames) {
        frames = static_cast<UInt32>(state->outputScratch.size());
        state->underruns.fetch_add(1, std::memory_order_relaxed);
    }

    clearOutput(outOutputData);
    const size_t got = state->ring.read(state->outputScratch.data(), frames);
    if (got < frames) {
        std::fill(state->outputScratch.begin() + static_cast<std::ptrdiff_t>(got),
                  state->outputScratch.begin() + static_cast<std::ptrdiff_t>(frames),
                  0.0f);
        state->underruns.fetch_add(1, std::memory_order_relaxed);
    }

    for (UInt32 frame = 0; frame < frames; ++frame) {
        const float value = state->outputScratch[frame];
        writeOutputSample(outOutputData, 0, frame, value);
        if (state->monoToStereo) {
            writeOutputSample(outOutputData, 1, frame, value);
        }
    }
    return noErr;
}

void usage(const char *argv0) {
    std::cerr
        << "Usage:\n"
        << "  " << argv0 << " --list-devices\n"
        << "  " << argv0 << " --input-device <name substring> --input-channel <1-based index> "
        << "--output-device <name substring> [--sample-rate 48000] [--buffer-size 256] "
        << "[--gain 1.0] [--mono-to-stereo true|false]\n";
}

Options parseArgs(int argc, char **argv) {
    Options options;
    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        auto needValue = [&](const char *name) -> std::string {
            if (i + 1 >= argc) {
                throw std::runtime_error(std::string("Missing value for ") + name);
            }
            return argv[++i];
        };

        if (arg == "--list-devices") {
            options.listDevices = true;
        } else if (arg == "--input-device") {
            options.inputDevice = needValue("--input-device");
        } else if (arg == "--input-channel") {
            options.inputChannel = static_cast<UInt32>(std::stoul(needValue("--input-channel")));
        } else if (arg == "--output-device") {
            options.outputDevice = needValue("--output-device");
        } else if (arg == "--sample-rate") {
            options.sampleRate = std::stod(needValue("--sample-rate"));
        } else if (arg == "--buffer-size") {
            options.bufferSize = static_cast<UInt32>(std::stoul(needValue("--buffer-size")));
        } else if (arg == "--gain") {
            options.gain = std::stof(needValue("--gain"));
        } else if (arg == "--mono-to-stereo") {
            const std::string value = lower(needValue("--mono-to-stereo"));
            options.monoToStereo = !(value == "false" || value == "0" || value == "no");
        } else if (arg == "--help" || arg == "-h") {
            usage(argv[0]);
            std::exit(0);
        } else {
            throw std::runtime_error("Unknown argument: " + arg);
        }
    }
    return options;
}

void printDevices() {
    for (const auto &device : devices()) {
        std::cout << device.name
                  << " [id " << device.id << "]"
                  << " input=" << device.inputChannels << "ch"
                  << " output=" << device.outputChannels << "ch\n";
    }
}

void run(const Options &options) {
    if (options.inputDevice.empty() || options.outputDevice.empty() || options.inputChannel == 0) {
        usage("simple-audio-router2BlackHole");
        throw std::runtime_error("--input-device, --input-channel, and --output-device are required");
    }

    const auto allDevices = devices();
    const DeviceInfo input = findDevice(allDevices, options.inputDevice, true);
    const DeviceInfo output = findDevice(allDevices, options.outputDevice, false);

    if (options.inputChannel > input.inputChannels) {
        throw std::runtime_error("Input channel " + std::to_string(options.inputChannel) +
                                 " is outside " + input.name + "'s " +
                                 std::to_string(input.inputChannels) + " input channels");
    }
    if (output.outputChannels < 2) {
        throw std::runtime_error(output.name + " has fewer than 2 output channels");
    }

    requireSampleRate(input.id, input.name, options.sampleRate);
    requireSampleRate(output.id, output.name, options.sampleRate);
    setBufferSize(input.id, options.bufferSize);
    setBufferSize(output.id, options.bufferSize);

    RouterState state(static_cast<UInt32>(options.sampleRate), options.bufferSize);
    state.inputDevice = input.id;
    state.outputDevice = output.id;
    state.inputChannel = options.inputChannel - 1;
    state.gain = options.gain;
    state.monoToStereo = options.monoToStereo;

    check(AudioDeviceCreateIOProcID(input.id, inputCallback, &state, &state.inputProc),
          "AudioDeviceCreateIOProcID(input)");
    check(AudioDeviceCreateIOProcID(output.id, outputCallback, &state, &state.outputProc),
          "AudioDeviceCreateIOProcID(output)");

    try {
        check(AudioDeviceStart(input.id, state.inputProc), "AudioDeviceStart(input)");
        check(AudioDeviceStart(output.id, state.outputProc), "AudioDeviceStart(output)");

        std::cout << "Routing " << input.name << " ch" << options.inputChannel
                  << " -> " << output.name << " ch1/ch2"
                  << " @ " << static_cast<int>(options.sampleRate) << " Hz, "
                  << options.bufferSize << " frames. Press Ctrl-C to stop.\n";

        while (!g_shouldStop.load()) {
            std::this_thread::sleep_for(std::chrono::seconds(1));
            const float peak = state.peak.exchange(0.0f, std::memory_order_relaxed);
            const int bars = std::min(40, static_cast<int>(peak * 40.0f));
            std::cout << "peak "
                      << std::fixed << std::setprecision(3) << peak << " [";
            for (int i = 0; i < 40; ++i) {
                std::cout << (i < bars ? '#' : ' ');
            }
            std::cout << "] underruns=" << state.underruns.load()
                      << " overruns=" << state.overruns.load() << "\r" << std::flush;
        }
        std::cout << "\nStopping...\n";
    } catch (...) {
        AudioDeviceStop(input.id, state.inputProc);
        AudioDeviceStop(output.id, state.outputProc);
        AudioDeviceDestroyIOProcID(input.id, state.inputProc);
        AudioDeviceDestroyIOProcID(output.id, state.outputProc);
        throw;
    }

    AudioDeviceStop(input.id, state.inputProc);
    AudioDeviceStop(output.id, state.outputProc);
    AudioDeviceDestroyIOProcID(input.id, state.inputProc);
    AudioDeviceDestroyIOProcID(output.id, state.outputProc);
}

} // namespace

#ifndef UNIT_TEST
int main(int argc, char **argv) {
    try {
        std::signal(SIGINT, handleSignal);
        Options options = parseArgs(argc, argv);
        if (options.listDevices) {
            printDevices();
            return 0;
        }
        run(options);
        return 0;
    } catch (const std::exception &error) {
        std::cerr << "error: " << error.what() << "\n";
        return 1;
    }
}
#endif
