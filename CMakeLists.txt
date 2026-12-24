cmake_minimum_required(VERSION 3.14)
project(noise_info_toolkit_gcc VERSION 4.0.0 LANGUAGES CXX)

configure_file(include/noise_version.hpp.in generated/noise_version.hpp @ONLY)
install(FILES "${CMAKE_CURRENT_BINARY_DIR}/generated/noise_version.hpp" DESTINATION include)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# Options
option(BUILD_TESTS "Build tests" ON)
option(BUILD_EXAMPLES "Build examples" ON)

# Find packages
find_package(Threads REQUIRED)
find_package(SQLite3 QUIET)  # Optional - not needed for core library

# Include directories
include_directories(${CMAKE_SOURCE_DIR}/include)

# Core source files (only noise calculation modules)
set(CORE_SOURCES
    src/noise_processor.cpp
    src/dose_calculator.cpp
    src/signal_utils.cpp
    src/iir_filter.cpp
    src/event_detector.cpp
)

# Create library
add_library(noise_toolkit STATIC ${CORE_SOURCES})

target_include_directories(noise_toolkit PUBLIC
    "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>"
    "$<BUILD_INTERFACE:${CMAKE_CURRENT_BINARY_DIR}/generated>"
    "$<INSTALL_INTERFACE:include>")
target_link_libraries(noise_toolkit
    Threads::Threads
    ${CMAKE_DL_LIBS}
)

# Tests
if(BUILD_TESTS)
    enable_testing()
    # Test assertions must also run in optimized builds.
    if(MSVC)
        add_compile_options(/UNDEBUG)
    else()
        add_compile_options(-UNDEBUG)
    endif()
    add_executable(test_streaming_metrics tests/test_streaming_metrics.cpp)
    target_link_libraries(test_streaming_metrics noise_toolkit)
    add_test(NAME streaming_metrics COMMAND test_streaming_metrics)

    
    # Noise processor unit tests
    add_executable(test_noise_processor tests/test_noise_processor.cpp)
    target_link_libraries(test_noise_processor noise_toolkit)
    add_test(NAME test_noise_processor COMMAND test_noise_processor)
    
    # Event detector unit tests
    add_executable(test_event_detector tests/test_event_detector.cpp)
    target_link_libraries(test_event_detector noise_toolkit)
    add_test(NAME test_event_detector COMMAND test_event_detector)

    # Dose state unit tests (v3.1.3)
    add_executable(test_dose_state tests/test_dose_state.cpp)
    target_link_libraries(test_dose_state noise_toolkit)
    add_test(NAME test_dose_state COMMAND test_dose_state)

    # A/C weighting regression tests (v3.2.1)
    add_executable(test_weighting_response tests/test_weighting_response.cpp)
    target_link_libraries(test_weighting_response noise_toolkit)
    add_test(NAME test_weighting_response COMMAND test_weighting_response)

    # Class 1 precision verification (v3.3.0 matched-z)
    add_executable(test_class1_precision tests/test_class1_precision.cpp)
    target_link_libraries(test_class1_precision noise_toolkit)
    add_test(NAME test_class1_precision COMMAND test_class1_precision)

    # v3.3.3: LAF/LAS-based event detection tests
    add_executable(test_event_detector_v3.3.3 tests/test_event_detector_v3.3.3.cpp)
    target_link_libraries(test_event_detector_v3.3.3 noise_toolkit)
    add_test(NAME test_event_detector_v3.3.3 COMMAND test_event_detector_v3.3.3)

    # v3.3.3: 设备侧 buf/end 接口一致性测试（需 WAV 参数，默认跳过）
    add_executable(test_event_buf_api_v3.3.3 tests/test_event_buf_api_v3.3.3.cpp)
    target_link_libraries(test_event_buf_api_v3.3.3 noise_toolkit)
    # 注：需 WAV 路径入参，不做 ctest 自动注册（手动运行）

    # End-to-end validation: LAeq, LCeq, Dose on known signals
    add_executable(test_end_to_end tests/test_end_to_end.cpp)
    target_link_libraries(test_end_to_end noise_toolkit)
    add_test(NAME test_end_to_end COMMAND test_end_to_end)

    # Kurtosis WAV bug reproduction test (v3.3.1)
    add_executable(test_kurtosis_wav tests/test_kurtosis_wav.cpp)
    target_link_libraries(test_kurtosis_wav noise_toolkit)
    add_test(NAME test_kurtosis_wav COMMAND test_kurtosis_wav)

    # Dose calculator unit tests (standalone, no library needed)
    add_executable(dose_validator dose_validator.cpp)
    target_link_libraries(dose_validator Threads::Threads)
    add_test(NAME dose_validator COMMAND dose_validator)
endif()

# Examples
if(BUILD_EXAMPLES)
    add_executable(noise_toolkit_example examples/main.cpp)
    target_link_libraries(noise_toolkit_example noise_toolkit)
endif()

# Install
install(FILES LICENSE NOTICE DESTINATION share/doc/noise_toolkit)
install(TARGETS noise_toolkit
    LIBRARY DESTINATION lib
    ARCHIVE DESTINATION lib
    RUNTIME DESTINATION bin
)

install(DIRECTORY include/ DESTINATION include FILES_MATCHING PATTERN "*.hpp")
