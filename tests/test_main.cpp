#define UNIT_TEST
#include "../src/main.cpp"

#include <iostream>
#include <sstream>

namespace {

int failures = 0;

void expect(bool condition, const char *message) {
    if (!condition) {
        std::cerr << "FAIL: " << message << "\n";
        ++failures;
    }
}

template <typename F>
void expectThrows(F fn, const char *message) {
    try {
        fn();
        std::cerr << "FAIL: " << message << "\n";
        ++failures;
    } catch (const std::exception &) {
    }
}

template <typename F>
void withSuppressedCerr(F fn) {
    std::ostringstream sink;
    std::streambuf *old = std::cerr.rdbuf(sink.rdbuf());
    fn();
    std::cerr.rdbuf(old);
}

Options parse(std::initializer_list<const char *> args) {
    std::vector<char *> argv;
    argv.reserve(args.size());
    for (const char *arg : args) {
        argv.push_back(const_cast<char *>(arg));
    }
    return parseArgs(static_cast<int>(argv.size()), argv.data());
}

void testDefaultArgs() {
    Options options = parse({"router"});
    expect(!options.listDevices, "list-devices defaults to false");
    expect(options.sampleRate == 48000.0, "sample-rate defaults to 48000");
    expect(options.bufferSize == 256, "buffer-size defaults to 256");
    expect(options.gain == 1.0f, "gain defaults to 1.0");
    expect(options.monoToStereo, "mono-to-stereo defaults to true");
}

void testFullArgs() {
    Options options = parse({
        "router",
        "--input-device", "Fireface",
        "--input-channel", "7",
        "--output-device", "BlackHole",
        "--sample-rate", "48000",
        "--buffer-size", "128",
        "--gain", "0.5",
        "--mono-to-stereo", "false",
    });

    expect(options.inputDevice == "Fireface", "input-device is parsed");
    expect(options.inputChannel == 7, "input-channel is parsed as 1-based value");
    expect(options.outputDevice == "BlackHole", "output-device is parsed");
    expect(options.bufferSize == 128, "buffer-size is parsed");
    expect(options.gain == 0.5f, "gain is parsed");
    expect(!options.monoToStereo, "mono-to-stereo false is parsed");
}

void testArgErrors() {
    expectThrows([] { parse({"router", "--input-device"}); }, "missing value throws");
    expectThrows([] { parse({"router", "--nope"}); }, "unknown flag throws");
}

void testFindDevice() {
    std::vector<DeviceInfo> all = {
        DeviceInfo{1, "BlackHole 2ch", 2, 2},
        DeviceInfo{2, "Fireface UCX II", 20, 20},
        DeviceInfo{3, "Built-in Output", 0, 2},
    };

    DeviceInfo input = findDevice(all, "fire", true);
    expect(input.id == 2, "findDevice matches input by case-insensitive substring");

    DeviceInfo inputByID = findDevice(all, "2", true);
    expect(inputByID.id == 2, "findDevice matches input by exact id");

    DeviceInfo output = findDevice(all, "built", false);
    expect(output.id == 3, "findDevice respects output direction");

    DeviceInfo outputByID = findDevice(all, "3", false);
    expect(outputByID.id == 3, "findDevice matches output by exact id");

    expectThrows([&] { findDevice(all, "built", true); }, "findDevice rejects wrong direction");
    expectThrows([&] { findDevice(all, "3", true); }, "findDevice rejects id with wrong direction");
    expectThrows([&] { findDevice(all, "missing", false); }, "findDevice rejects missing device");

    all.push_back(DeviceInfo{4, "Fireface Aggregate", 2, 2});
    withSuppressedCerr([&] {
        expectThrows([&] { findDevice(all, "fire", true); }, "findDevice rejects ambiguous matches");
    });
}

void testRingBuffer() {
    RingBuffer ring(3);
    float in[] = {0.1f, 0.2f, 0.3f, 0.4f};
    float out[] = {0.0f, 0.0f, 0.0f, 0.0f};

    expect(ring.write(in, 4) == 3, "ring writes up to capacity");
    expect(ring.read(out, 2) == 2, "ring reads requested frames");
    expect(out[0] == 0.1f && out[1] == 0.2f, "ring preserves FIFO order");
    expect(ring.write(in + 3, 1) == 1, "ring accepts data after read");
    expect(ring.read(out, 4) == 2, "ring reports remaining frames");
    expect(out[0] == 0.3f && out[1] == 0.4f, "ring wraps correctly");
}

void testAudioBufferHelpers() {
    float interleaved[] = {
        0.1f, 1.1f,
        0.2f, 1.2f,
        0.3f, 1.3f,
    };
    AudioBufferList input{};
    input.mNumberBuffers = 1;
    input.mBuffers[0].mNumberChannels = 2;
    input.mBuffers[0].mDataByteSize = sizeof(interleaved);
    input.mBuffers[0].mData = interleaved;

    expect(readInputSample(&input, 0, 1) == 0.2f, "readInputSample reads channel 1");
    expect(readInputSample(&input, 1, 2) == 1.3f, "readInputSample reads channel 2");

    float outputData[] = {9.0f, 9.0f, 9.0f, 9.0f};
    AudioBufferList output{};
    output.mNumberBuffers = 1;
    output.mBuffers[0].mNumberChannels = 2;
    output.mBuffers[0].mDataByteSize = sizeof(outputData);
    output.mBuffers[0].mData = outputData;

    clearOutput(&output);
    expect(outputData[0] == 0.0f && outputData[3] == 0.0f, "clearOutput zeros buffer");
    writeOutputSample(&output, 0, 1, 0.7f);
    writeOutputSample(&output, 1, 1, 0.8f);
    expect(outputData[2] == 0.7f && outputData[3] == 0.8f, "writeOutputSample writes interleaved channels");
}

} // namespace

int main() {
    testDefaultArgs();
    testFullArgs();
    testArgErrors();
    testFindDevice();
    testRingBuffer();
    testAudioBufferHelpers();

    if (failures != 0) {
        std::cerr << failures << " test(s) failed\n";
        return 1;
    }
    std::cout << "All tests passed\n";
    return 0;
}
