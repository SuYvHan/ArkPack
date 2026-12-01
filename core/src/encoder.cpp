#include "lzp/encoder.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <exception>
#include <fstream>
#include <limits>
#include <mutex>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "bounded_queue.hpp"
#include "lzp/compressor.hpp"
#include "lzp/ecc.hpp"
#include "lzp/format.hpp"
#include "lzp/shard_io.hpp"

namespace lzp {
namespace {

constexpr size_t kMiB = 1024u * 1024u;
constexpr size_t kQueueCapacity = 4;

std::string ToUtf8(const std::filesystem::path& path) {
  const auto text = path.u8string();
  return std::string(reinterpret_cast<const char*>(text.data()), text.size());
}

struct CompressedSegment {
  uint8_t segIndex = 0;
  uint8_t segCount = 0;
  uint32_t rawSize = 0;
  uint64_t originalSize = 0;
  CompressionAlgo algo = CompressionAlgo::Store;
  std::string packageId;
  std::vector<uint8_t> data;
};

struct ShardTask {
  LzpShardHeader header;
  std::vector<uint8_t> payload;
  std::filesystem::path path;
  bool lastInSegment = false;
};

class ProgressReporter {
 public:
  explicit ProgressReporter(
      std::function<void(float, std::string)> callback)
      : callback_(std::move(callback)) {}

  void Report(float progress, const std::string& stage) {
    if (!callback_) {
      return;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    callback_(progress, stage);
  }

 private:
  std::function<void(float, std::string)> callback_;
  std::mutex mutex_;
};

struct PipelineContext {
  BoundedQueue<CompressedSegment>& compressed;
  BoundedQueue<ShardTask>& shards;

  std::atomic<bool> failed{false};
  std::atomic<bool> cancelled{false};
  std::atomic<bool>* cancel = nullptr;
  std::mutex errorMutex;
  std::exception_ptr error;

  PipelineContext(BoundedQueue<CompressedSegment>& first,
                  BoundedQueue<ShardTask>& second)
      : compressed(first), shards(second) {}

  void Fail(std::exception_ptr exception) noexcept {
    {
      std::lock_guard<std::mutex> lock(errorMutex);
      if (!error) {
        error = std::move(exception);
      }
    }
    failed.store(true);
    compressed.Close();
    shards.Close();
  }

  // Closing both queues unblocks every producer/consumer so the join in
  // Encode() can complete promptly.
  void RequestCancel() noexcept {
    cancelled.store(true);
    compressed.Close();
    shards.Close();
  }

  bool ShouldStop() {
    if (failed.load() || cancelled.load()) {
      return true;
    }
    if (cancel != nullptr && cancel->load()) {
      RequestCancel();
      return true;
    }
    return false;
  }

  void RethrowIfFailed() {
    std::lock_guard<std::mutex> lock(errorMutex);
    if (error) {
      std::rethrow_exception(error);
    }
  }
};

struct Settings {
  size_t segmentBytes = 0;
  size_t payloadLimit = 0;
  int k = 0;
  int m = 0;
  int segmentCount = 0;
  int compressWorkers = 1;
};

int HardwareThreads() {
  const unsigned value = std::thread::hardware_concurrency();
  return value == 0 ? 1 : static_cast<int>(value);
}

Settings MakeSettings(const EncodeOptions& opt, uint64_t fileSize) {
  if (opt.segmentSizeMB <= 0) {
    throw std::invalid_argument("ArkPack: segmentSizeMB must be > 0");
  }
  if (opt.shardTargetMB <= 0 || opt.shardTargetMB > 100) {
    throw std::invalid_argument("ArkPack: shardTargetMB must be in [1, 100]");
  }
  if (opt.k < 1) {
    throw std::invalid_argument("ArkPack: k must be >= 1");
  }
  if (opt.m < 0 || opt.m >= 255) {
    throw std::invalid_argument("ArkPack: m must be in [0, 254]");
  }

  Settings settings;
  settings.m = opt.m;
  settings.k = std::min(opt.k, 255 - opt.m);

  settings.segmentBytes =
      static_cast<size_t>(opt.segmentSizeMB) * kMiB;
  const uint64_t segments =
      (fileSize + settings.segmentBytes - 1) / settings.segmentBytes;
  if (segments == 0) {
    throw std::invalid_argument("ArkPack: source file is empty");
  }
  if (segments > kMaxSegments) {
    throw std::invalid_argument(
        "ArkPack: " + std::to_string(segments) +
        " segments exceed the 255 limit; increase segmentSizeMB");
  }
  settings.segmentCount = static_cast<int>(segments);

  const size_t shardLimit = static_cast<size_t>(opt.shardTargetMB) * kMiB;
  if (shardLimit <= kHeaderSize + kTrailerSize) {
    throw std::invalid_argument("ArkPack: shardTargetMB is too small");
  }
  settings.payloadLimit = std::min<size_t>(
      shardLimit - kHeaderSize - kTrailerSize, kMaxShardPayload);
  if (settings.payloadLimit == 0) {
    throw std::invalid_argument("ArkPack: shardTargetMB leaves no payload room");
  }

  const int automatic = std::min(HardwareThreads(), 8);
  const int requested =
      opt.compressWorkers > 0 ? opt.compressWorkers : automatic;
  settings.compressWorkers =
      std::clamp(requested, 1, settings.segmentCount);
  return settings;
}

size_t ChooseBlockSize(size_t compressedSize, int k, size_t payloadLimit) {
  if (compressedSize == 0) {
    throw std::runtime_error("ArkPack: empty compressed segment");
  }
  const size_t stripeCapacity =
      payloadLimit * static_cast<size_t>(k);
  size_t stripes = 1;
  if (compressedSize > stripeCapacity) {
    stripes = (compressedSize + stripeCapacity - 1) / stripeCapacity;
  }
  const size_t denominator = stripes * static_cast<size_t>(k);
  size_t blockSize =
      (compressedSize + denominator - 1) / denominator;
  if (blockSize == 0) {
    blockSize = 1;
  }
  return std::min(blockSize, payloadLimit);
}

void CompressWorker(int workerId, int workerCount,
                    const std::filesystem::path& src, uint64_t fileSize,
                    const EncodeOptions& opt, const Settings& settings,
                    const std::string& packageId,
                    BoundedQueue<CompressedSegment>& output,
                    PipelineContext& context, ProgressReporter& progress,
                    std::atomic<int>& completed) {
  try {
    std::ifstream input(src, std::ios::binary);
    if (!input) {
      throw std::runtime_error("ArkPack: cannot open source file: " +
                               src.string());
    }

    for (int seg = workerId; seg < settings.segmentCount;
         seg += workerCount) {
      if (context.ShouldStop()) {
        return;
      }

      const uint64_t offset =
          static_cast<uint64_t>(seg) * settings.segmentBytes;
      const size_t rawSize = static_cast<size_t>(
          std::min<uint64_t>(settings.segmentBytes, fileSize - offset));

      std::vector<uint8_t> raw(rawSize);
      input.seekg(static_cast<std::streamoff>(offset), std::ios::beg);
      input.read(reinterpret_cast<char*>(raw.data()),
                 static_cast<std::streamsize>(rawSize));
      if (input.gcount() != static_cast<std::streamsize>(rawSize)) {
        throw std::runtime_error("ArkPack: short read from source file");
      }

      CompressionAlgo algo = CompressionAlgo::Store;
      std::vector<uint8_t> payload;
      if (Compressor::ShouldSkipCompression(raw)) {
        payload = std::move(raw);
      } else {
        payload = Compressor::Compress(raw, opt.zstdLevel, 0);
        if (payload.empty()) {
          throw std::runtime_error("ArkPack: zstd compression failed");
        }
        if (payload.size() >= raw.size()) {
          payload = std::move(raw);
        } else {
          algo = CompressionAlgo::Zstd;
        }
      }

      CompressedSegment item;
      item.segIndex = static_cast<uint8_t>(seg);
      item.segCount = static_cast<uint8_t>(settings.segmentCount);
      item.rawSize = static_cast<uint32_t>(rawSize);
      item.originalSize = fileSize;
      item.algo = algo;
      item.packageId = packageId;
      item.data = std::move(payload);

      if (!output.Push(std::move(item))) {
        return;
      }
      const int done = ++completed;
      progress.Report(static_cast<float>(done) / settings.segmentCount,
                      "compress");
    }
  } catch (...) {
    context.Fail(std::current_exception());
  }
}

void ProcessSegment(CompressedSegment segment, const EncodeOptions& opt,
                    const Settings& settings,
                    const std::filesystem::path& outDir,
                    BoundedQueue<ShardTask>& output,
                    PipelineContext& context) {
  const size_t compressedSize = segment.data.size();
  if (compressedSize >
      static_cast<size_t>(std::numeric_limits<uint32_t>::max())) {
    throw std::runtime_error("ArkPack: compressed segment exceeds 4 GiB");
  }

  const size_t blockSize =
      ChooseBlockSize(compressedSize, settings.k, settings.payloadLimit);
  const uint64_t dataBlocksTotal =
      (compressedSize + blockSize - 1) / blockSize;
  const uint64_t stripes =
      (dataBlocksTotal + static_cast<uint64_t>(settings.k) - 1) /
      static_cast<uint64_t>(settings.k);

  const int k = settings.k;
  const int m = settings.m;
  const uint32_t stride = static_cast<uint32_t>(k + m);
  if (stripes >
      std::numeric_limits<uint32_t>::max() / static_cast<uint64_t>(stride)) {
    throw std::runtime_error("ArkPack: too many blocks in one segment");
  }

  for (uint64_t stripe = 0; stripe < stripes; ++stripe) {
    if (context.ShouldStop()) {
      return;
    }

    std::vector<std::vector<uint8_t>> data(
        static_cast<size_t>(k), std::vector<uint8_t>(blockSize, 0));
    for (int i = 0; i < k; ++i) {
      const size_t sourceOffset =
          (static_cast<size_t>(stripe) * static_cast<size_t>(k) +
           static_cast<size_t>(i)) *
          blockSize;
      if (sourceOffset >= compressedSize) {
        break;
      }
      const size_t count =
          std::min(blockSize, compressedSize - sourceOffset);
      std::memcpy(data[static_cast<size_t>(i)].data(),
                  segment.data.data() + sourceOffset, count);
    }

    const auto encoded = EccEncoder::Encode(data, m);

    for (int local = 0; local < k + m; ++local) {
      const uint32_t blockIndex =
          static_cast<uint32_t>(stripe) * stride +
          static_cast<uint32_t>(local);

      LzpShardHeader header;
      header.SegmentIndex = segment.segIndex;
      header.SegmentCount = segment.segCount;
      header.BlockIndex = blockIndex;
      header.K = static_cast<uint16_t>(k);
      header.M = static_cast<uint16_t>(m);
      header.IsParity = local >= k ? 1 : 0;
      header.CompressionAlgo = static_cast<uint8_t>(segment.algo);
      header.OriginalSize = segment.originalSize;
      header.SegmentRawSize = segment.rawSize;
      header.Reserved1 = static_cast<uint32_t>(compressedSize);

      ShardTask task;
      task.header = header;
      task.payload =
          std::move(encoded[static_cast<size_t>(local)]);
      task.path = outDir / ShardFileName(segment.packageId,
                                         segment.segIndex, blockIndex,
                                         opt.fakeExtension);
      task.lastInSegment = (stripe + 1 == stripes) &&
                           (local + 1 == k + m);
      if (!output.Push(std::move(task))) {
        return;
      }
    }
  }
}

void EccWorker(BoundedQueue<CompressedSegment>& input,
               BoundedQueue<ShardTask>& output,
               const EncodeOptions& opt, const Settings& settings,
               const std::filesystem::path& outDir,
               PipelineContext& context, ProgressReporter& progress,
               std::atomic<int>& completed) {
  try {
    while (true) {
      auto segment = input.Pop();
      if (!segment) {
        break;
      }
      if (context.ShouldStop()) {
        break;
      }
      ProcessSegment(std::move(*segment), opt, settings, outDir, output,
                     context);
      const int done = ++completed;
      progress.Report(static_cast<float>(done) / settings.segmentCount,
                      "ecc");
    }
  } catch (...) {
    context.Fail(std::current_exception());
  }
}

void WriteWorker(BoundedQueue<ShardTask>& input, PipelineContext& context,
                 ProgressReporter& progress,
                 std::atomic<int>& completedSegments,
                 int segmentCount) {
  try {
    while (true) {
      auto task = input.Pop();
      if (!task) {
        break;
      }
      if (context.ShouldStop()) {
        break;
      }

      std::string error;
      if (!WriteShardFile(task->path, task->header, task->payload, &error)) {
        throw std::runtime_error("ArkPack: cannot write shard " +
                                 task->path.string() + ": " + error);
      }

      if (task->lastInSegment) {
        const int done = ++completedSegments;
        progress.Report(static_cast<float>(done) / segmentCount, "write");
      }
    }
  } catch (...) {
    context.Fail(std::current_exception());
  }
}

}  // namespace

void Encode(const std::filesystem::path& src,
            const std::filesystem::path& outDir, const EncodeOptions& opt,
            std::function<void(float progress, std::string stage)> onProgress) {
  std::error_code ec;
  if (!std::filesystem::exists(src, ec) || ec) {
    throw std::invalid_argument("ArkPack: source does not exist: " +
                                src.string());
  }
  if (!std::filesystem::is_regular_file(src, ec) || ec) {
    throw std::invalid_argument("ArkPack: source is not a regular file: " +
                                src.string());
  }

  const uint64_t fileSize = std::filesystem::file_size(src, ec);
  if (ec) {
    throw std::runtime_error("ArkPack: cannot stat source file: " +
                             ec.message());
  }

  const Settings settings = MakeSettings(opt, fileSize);

  std::filesystem::create_directories(outDir, ec);
  if (ec) {
    throw std::runtime_error("ArkPack: cannot create output directory: " +
                             ec.message());
  }

  const auto timestamp = std::chrono::duration_cast<std::chrono::seconds>(
                             std::chrono::system_clock::now()
                                 .time_since_epoch())
                             .count();
  const std::string packageId = MakePackageId(
      ToUtf8(src.filename()), fileSize,
      static_cast<uint64_t>(timestamp));

  ProgressReporter progress(std::move(onProgress));
  BoundedQueue<CompressedSegment> compressedQueue(kQueueCapacity);
  BoundedQueue<ShardTask> shardQueue(kQueueCapacity);
  PipelineContext context(compressedQueue, shardQueue);
  context.cancel = opt.cancelFlag;

  std::atomic<int> compressDone{0};
  std::atomic<int> eccDone{0};
  std::atomic<int> writeDone{0};
  std::atomic<int> compressRemaining{settings.compressWorkers};
  std::atomic<int> eccRemaining{1};

  const int hardware = HardwareThreads();
  const int eccWorkers = std::max(1, std::min(hardware / 2, 4));
  const int writeWorkers = std::max(1, std::min(hardware / 2, 4));
  eccRemaining.store(eccWorkers);

  std::vector<std::jthread> threads;
  threads.reserve(static_cast<size_t>(settings.compressWorkers + eccWorkers +
                                      writeWorkers));

  for (int i = 0; i < settings.compressWorkers; ++i) {
    threads.emplace_back([&, i] {
      CompressWorker(i, settings.compressWorkers, src, fileSize, opt,
                     settings, packageId, compressedQueue, context, progress,
                     compressDone);
      if (--compressRemaining == 0) {
        compressedQueue.Close();
      }
    });
  }

  for (int i = 0; i < eccWorkers; ++i) {
    threads.emplace_back([&] {
      EccWorker(compressedQueue, shardQueue, opt, settings, outDir, context,
                progress, eccDone);
      if (--eccRemaining == 0) {
        shardQueue.Close();
      }
    });
  }

  for (int i = 0; i < writeWorkers; ++i) {
    threads.emplace_back([&] {
      WriteWorker(shardQueue, context, progress, writeDone,
                  settings.segmentCount);
    });
  }

  for (auto& thread : threads) {
    thread.join();
  }

  context.RethrowIfFailed();
  if (context.cancelled.load()) {
    throw std::runtime_error("ArkPack: encode cancelled");
  }
  progress.Report(1.0f, "done");
}

}  // namespace lzp
