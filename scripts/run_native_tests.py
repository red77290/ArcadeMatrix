#!/usr/bin/env python3
"""
Host Native C++ Test Runner for ArcadeMatrix.
Compiles and executes core business logic unit tests on the host platform
(macOS / Linux x86_64 in GitHub Actions CI) using g++ or clang++.

Guarantees 100% test execution in CI without hardware dependencies or QEMU,
with zero risk of contaminating release firmware binaries.
"""

import os
import sys
import shutil
import subprocess
import time

PROJECT_ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), ".."))
BUILD_DIR = os.path.join(PROJECT_ROOT, "build", "native_tests")
RUNNER_BIN = os.path.join(BUILD_DIR, "runner")

def find_compiler():
    for comp in ["g++", "clang++"]:
        path = shutil.which(comp)
        if path:
            return path
    return None

def ensure_arduinojson_include(include_dirs):
    for aj_path in [
        os.path.join(PROJECT_ROOT, ".pio", "libdeps", "esp32dev", "ArduinoJson", "src"),
        os.path.join(PROJECT_ROOT, ".pio", "libdeps", "esp32s3_waveshare", "ArduinoJson", "src"),
        os.path.join(PROJECT_ROOT, "build", "deps", "ArduinoJson", "src"),
    ]:
        if os.path.exists(os.path.join(aj_path, "ArduinoJson.h")):
            include_dirs.append(aj_path)
            return True

    # Try pio pkg install if available
    pio_bin = shutil.which("pio") or shutil.which("platformio")
    if pio_bin:
        try:
            print("📦 Installing PlatformIO library dependencies (ArduinoJson)...")
            subprocess.run(
                [pio_bin, "pkg", "install", "-e", "esp32dev", "--library", "bblanchon/ArduinoJson@^6.21.5", "--skip-dependencies", "--no-save"],
                cwd=PROJECT_ROOT, capture_output=True, text=True, check=False
            )
            for aj_path in [
                os.path.join(PROJECT_ROOT, ".pio", "libdeps", "esp32dev", "ArduinoJson", "src"),
                os.path.join(PROJECT_ROOT, ".pio", "libdeps", "esp32s3_waveshare", "ArduinoJson", "src"),
            ]:
                if os.path.exists(os.path.join(aj_path, "ArduinoJson.h")):
                    include_dirs.append(aj_path)
                    return True
        except Exception:
            pass

    # Fallback: Download standalone header
    try:
        import urllib.request
        fallback_dir = os.path.join(PROJECT_ROOT, "build", "deps", "ArduinoJson", "src")
        os.makedirs(fallback_dir, exist_ok=True)
        dest_file = os.path.join(fallback_dir, "ArduinoJson.h")
        if not os.path.exists(dest_file):
            print("🌐 Fetching standalone ArduinoJson.h for native host tools...")
            url = "https://github.com/bblanchon/ArduinoJson/releases/download/v6.21.5/ArduinoJson-v6.21.5.h"
            urllib.request.urlretrieve(url, dest_file)
        if os.path.exists(dest_file):
            include_dirs.append(fallback_dir)
            return True
    except Exception as e:
        print(f"⚠️ Failed to fetch ArduinoJson fallback: {e}")

    return False

def main():
    compiler = find_compiler()
    if not compiler:
        print("❌ ERROR: Neither g++ nor clang++ was found on PATH.")
        sys.exit(1)

    print(f"🔧 Using C++ compiler: {compiler}")
    os.makedirs(BUILD_DIR, exist_ok=True)

    sources = [
        os.path.join(PROJECT_ROOT, "test", "native", "unity", "unity.c"),
        os.path.join(PROJECT_ROOT, "test", "native", "mock", "Serial.cpp"),
        os.path.join(PROJECT_ROOT, "src", "core", "DisplayArbiter.cpp"),
        os.path.join(PROJECT_ROOT, "src", "core", "EngineRegistry.cpp"),
        os.path.join(PROJECT_ROOT, "src", "core", "I18n.cpp"),
        os.path.join(PROJECT_ROOT, "src", "engines", "mqttdata", "GraphPayload.cpp"),
        os.path.join(PROJECT_ROOT, "src", "engines", "mqttdata", "FeedPayloads.cpp"),
        os.path.join(PROJECT_ROOT, "src", "engines", "mqttdata", "DataSession.cpp"),
        os.path.join(PROJECT_ROOT, "src", "core", "CompatibilityEvaluator.cpp"),
        os.path.join(PROJECT_ROOT, "src", "core", "drawing", "CanvasBufferedSurface.cpp"),
        os.path.join(PROJECT_ROOT, "src", "core", "drawing", "Hub75BulkEncoder.cpp"),
        os.path.join(PROJECT_ROOT, "src", "core", "drawing", "PipelineSelectionPolicy.cpp"),
        os.path.join(PROJECT_ROOT, "src", "core", "drawing", "DmdzStreamDecoder.cpp"),
        os.path.join(PROJECT_ROOT, "src", "core", "drawing", "DmdMediaMeta.cpp"),
        os.path.join(PROJECT_ROOT, "src", "core", "drawing", "LitePngDecoder.cpp"),
        os.path.join(PROJECT_ROOT, "src", "core", "net", "DmdzStreamClient.cpp"),
        os.path.join(PROJECT_ROOT, "src", "core", "net", "RawMqttSocket.cpp"),
        os.path.join(PROJECT_ROOT, "src", "core", "net", "ShowcaseDiscovery.cpp"),
        os.path.join(PROJECT_ROOT, "src", "engines", "showcase", "ShowcaseStreamPlayer.cpp"),
        os.path.join(PROJECT_ROOT, "src", "engines", "clocks", "ClockSpriteBank.cpp"),
        os.path.join(PROJECT_ROOT, "src", "engines", "AgendaIcsParser.cpp"),
        os.path.join(PROJECT_ROOT, "src", "engines", "AgendaEngine.cpp"),
        os.path.join(PROJECT_ROOT, "src", "engines", "PixelcadeArtResolver.cpp"),
        os.path.join(PROJECT_ROOT, "src", "engines", "WebUiSyncEngine.cpp"),
        os.path.join(PROJECT_ROOT, "src", "engines", "renderers", "VsgSignRenderer.cpp"),
        os.path.join(PROJECT_ROOT, "src", "engines", "renderers", "WeatherIcon.cpp"),
        os.path.join(PROJECT_ROOT, "src", "engines", "renderers", "WeatherLayout.cpp"),
        os.path.join(PROJECT_ROOT, "src", "engines", "SignEngine.cpp"),
        os.path.join(PROJECT_ROOT, "src", "api", "CoinGeckoProvider.cpp"),
        os.path.join(PROJECT_ROOT, "src", "api", "YahooFinanceProvider.cpp"),
        os.path.join(PROJECT_ROOT, "src", "services", "IconService.cpp"),
        os.path.join(PROJECT_ROOT, "src", "services", "ArtworkService.cpp"),
        os.path.join(PROJECT_ROOT, "test", "native", "test_native_core.cpp"),
    ]

    for src in sources:
        if not os.path.exists(src):
            print(f"❌ ERROR: Source file not found: {src}")
            sys.exit(1)

    include_dirs = [
        os.path.join(PROJECT_ROOT, "test", "native", "unity"),
        os.path.join(PROJECT_ROOT, "test", "native", "mock"),
        os.path.join(PROJECT_ROOT, "include"),
        os.path.join(PROJECT_ROOT, "src"),
    ]

    ensure_arduinojson_include(include_dirs)

    cmd = [
        compiler,
        "-std=c++17",
        "-O2",
        "-Wall",
        "-Wextra",
        "-Wno-unused-parameter",
    ]

    for inc in include_dirs:
        cmd.extend(["-I", inc])

    cmd.extend(sources)
    cmd.extend(["-o", RUNNER_BIN])

    print("🔨 Compiling native test runner...")
    t0 = time.time()
    compile_proc = subprocess.run(cmd, capture_output=True, text=True)
    if compile_proc.returncode != 0:
        print("❌ Compilation failed!")
        print(compile_proc.stderr)
        sys.exit(1)

    compile_time = time.time() - t0
    print(f"✅ Compilation succeeded in {compile_time:.2f}s -> {RUNNER_BIN}")

    print("🚀 Executing native unit test suite...\n" + "=" * 60)
    t0 = time.time()
    run_proc = subprocess.run([RUNNER_BIN], text=True)
    exec_time = time.time() - t0
    print("=" * 60)

    if run_proc.returncode == 0:
        print(f"🎉 All native tests passed successfully in {exec_time:.3f}s!")
        sys.exit(0)
    else:
        print(f"❌ Native tests failed with return code {run_proc.returncode}!")
        sys.exit(run_proc.returncode)

if __name__ == "__main__":
    main()
