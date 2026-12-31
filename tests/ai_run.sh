#!/usr/bin/env bash
# Builds tests/AiRun.cpp (the assistant's engine on the development machine, optimized) and runs it with the arguments given.
#   tests/ai_run.sh build/models/some-model.gguf "Hello"        on the GPU through the host's Vulkan driver (--cpu: on the CPU)
#   tests/ai_run.sh --chat build/models/some-model.gguf "Hello"  through the whole assistant, with its tools (see tests/AiChat.cpp)
#   tests/ai_run.sh --measure-iq ...                             works out the tables of the IQ weight types (see tests/AiMeasureIq.cpp)
set -euo pipefail
cd "$(dirname "$0")/.."
out=${TMPDIR:-build}/ai-run
mkdir -p "$out"
flags="-std=c++20 -O2 -g ${SANITIZE:+-fsanitize=$SANITIZE} -I src -I src/Vulkan/khronos -I tests -Wall -Wextra -Wno-unused-parameter"
main="tests/AiRun.cpp tests/AiGpuCheck.cpp" program=AiRun more=""
media="src/Ai/MediaEncoder.cpp src/Ai/MediaInput.cpp"
if [ "${1:-}" = --chat ]; then
  shift
  main=tests/AiChat.cpp program=AiChat
  more="$(ls src/Ai/{NpuTensorDevice,Compute,Chat,ChatStore,Template,Tools,Assistant,ModelName,ModelStore,ModelDownload,Value}.cpp) src/Script/Number.cpp src/Crypto/Crypto.cpp src/Desktop/AppMan/InstallFiles.cpp src/FileSystem/FileSystemTypes.cpp $(ls src/FileSystem/Ram/*.cpp) src/FileSystem/ChangeWatch.cpp"
fi
if [ "${1:-}" = --measure-iq ]; then
  shift
  main=tests/AiMeasureIq.cpp program=AiMeasureIq
fi
objects=()
for f in $(ls src/Ai/{TensorType,IqBlocks,Gguf,VectorMath,VectorMathAvx2,WorkerPool,CpuTensorDevice,Tokenizer,ModelShape,WeightStore,Engine,Sampler,GpuShaders,GpuTensorDevice}.cpp) src/Graphics/Graphics3D/Venus/{TgsiText,TgsiSpirv,Spirv}.cpp src/Math/FloatMath.cpp tests/HostThreads.cpp $main $more $media; do
  o="$out/$(basename "$f" .cpp)${SANITIZE:+-san}.o"
  extra=""; [ "$(basename "$f")" = VectorMathAvx2.cpp ] && extra="-mavx2 -mfma -mf16c"
  if [ ! -f "$o" ] || [ -n "$(find src/Ai tests/AiHostGpu.hpp src/Graphics/Graphics3D/IGraphicsDevice.hpp "$f" -newer "$o" 2>/dev/null | head -1)" ]; then rm -f "$o"; g++ $flags $extra -c "$f" -o "$o" & fi      # (no old one is left to run if it does not compile)
  objects+=("$o")
done
wait
for o in "${objects[@]}"; do [ -f "$o" ] || exit 1; done
# What reads pictures and recordings, as a library (the linker takes what is needed), made once: remove it to have it made anew.
library="$out/media${SANITIZE:+-san}.a"
if [ ! -f "$library" ]; then
  mkdir -p "$library.d"
  ls src/Media/*.cpp src/Media/Audio/*.cpp src/Media/Audio/Speex/*.cpp src/Media/Image/*.cpp src/Midi/*.cpp src/Crypto/*.cpp src/Audio/*.cpp src/Hardware/VideoCodec/*.cpp src/Hardware/VideoCodec/Software/*.cpp | grep -v "CabinetService\|Windows" |
    xargs -P "$(nproc)" -I{} sh -c 'g++ '"$flags"' -c {} -o "'"$library.d"'/$(echo {} | tr / _).o" 2>/dev/null || echo "(left out: {})"'
  ar rcs "$library" "$library.d"/*.o && rm -rf "$library.d"
fi
g++ $flags -o "$out/$program${SANITIZE:+-san}" "${objects[@]}" "$library" -pthread -ldl
exec "$out/$program${SANITIZE:+-san}" "$@"
