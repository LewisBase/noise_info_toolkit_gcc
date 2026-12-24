// Compile separately against only the installed SDK.
#include <noise_version.hpp>
#include <noise_processor.hpp>
#include <cstring>

int main(int argc, char** argv) {
    noise_toolkit::NoiseProcessor processor(48000);
    float data[480]{};
    auto result = processor.process_segment(data, data + 480);
    return argc == 2 && std::strcmp(noise_toolkit::version(), argv[1]) == 0
           && result.n_samples == 480 ? 0 : 1;
}
