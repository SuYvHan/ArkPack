#include "pch.h"

#include "MainWindow.xaml.h"

#if __has_include("MainWindow.g.cpp")
#include "MainWindow.g.cpp"
#endif

using namespace winrt;
using namespace Microsoft::UI::Xaml;
using namespace Microsoft::UI::Xaml::Controls;
using namespace Windows::Foundation;
using namespace Windows::Storage;
using namespace Windows::Storage::Pickers;

namespace winrt::ArkPack::implementation {
namespace {

constexpr uint64_t kMiB = 1024ull * 1024ull;
constexpr uint64_t kMaxSegments = 255;

hstring StageLabel(std::string_view stage) {
  if (stage == "compress") {
    return L"压缩中…";
  }
  if (stage == "ecc") {
    return L"纠错编码中…";
  }
  if (stage == "write") {
    return L"写入分片中…";
  }
  if (stage == "done") {
    return L"完成";
  }
  return L"处理中…";
}

// Maps per-stage progress onto a single overall bar. The pipeline runs its
// stages concurrently, so the UI also clamps the value to be monotonic.
float StageWeighted(std::string_view stage, float progress) {
  if (stage == "compress") {
    return 0.60f * progress;
  }
  if (stage == "ecc") {
    return 0.60f + 0.25f * progress;
  }
  if (stage == "write") {
    return 0.85f + 0.15f * progress;
  }
  return 1.0f;
}

double NumberOr(NumberBox const& box, double fallback) {
  const double value = box.Value();
  return std::isnan(value) ? fallback : value;
}

hstring FormatPercent(double fraction) {
  wchar_t buffer[32];
  swprintf(buffer, 32, L"%.1f%%", fraction * 100.0);
  return hstring(buffer);
}

hstring FormatBytes(uint64_t bytes) {
  static const wchar_t* const kUnits[] = {L"B", L"KB", L"MB", L"GB", L"TB"};
  double value = static_cast<double>(bytes);
  int unit = 0;
  while (value >= 1024.0 && unit < 4) {
    value /= 1024.0;
    ++unit;
  }
  wchar_t buffer[64];
  if (unit == 0) {
    swprintf(buffer, 64, L"%.0f %s", value, kUnits[unit]);
  } else {
    swprintf(buffer, 64, L"%.2f %s", value, kUnits[unit]);
  }
  return hstring(buffer);
}

std::string SelectedExtension(ComboBox const& combo) {
  static const char* const kExtensions[] = {".zip", ".jpg", ".mp3", ".bin"};
  const int index = combo.SelectedIndex();
  if (index < 0 || index >= 4) {
    return ".zip";
  }
  return kExtensions[index];
}

}  // namespace

MainWindow::MainWindow() {
  InitializeComponent();

  Title(L"ArkPack 分片压缩工具");
  dispatcher_ = winrt::Microsoft::UI::Dispatching::DispatcherQueue::
      GetForCurrentThread();

  ExtensionCombo().SelectedIndex(0);
  initialized_ = true;
  UpdateEstimate();
}

HWND MainWindow::WindowHandle() {
  return winrt::Microsoft::UI::GetWindowFromWindowId(AppWindow().Id());
}

winrt::fire_and_forget MainWindow::OnBrowseSource(
    IInspectable const&, RoutedEventArgs const&) {
  auto lifetime = get_strong();
  try {
    FileOpenPicker picker;
    picker.SuggestedStartLocation(PickerLocationId::ComputerFolder);
    picker.FileTypeFilter().Append(L"*");
    picker.as<::IInitializeWithWindow>()->Initialize(WindowHandle());

    const auto file = co_await picker.PickSingleFileAsync();
    if (!file) {
      co_return;
    }
    sourcePath_ = std::filesystem::path(file.Path().c_str());
    SourcePathBox().Text(file.Path());
    StatusInfoBar().IsOpen(false);
    UpdateEstimate();
    SampleRatioAsync();
  } catch (const hresult_error& error) {
    ShowStatus(InfoBarSeverity::Error, error.message());
  }
}

winrt::fire_and_forget MainWindow::OnBrowseOutput(
    IInspectable const&, RoutedEventArgs const&) {
  auto lifetime = get_strong();
  try {
    FolderPicker picker;
    picker.SuggestedStartLocation(PickerLocationId::ComputerFolder);
    picker.FileTypeFilter().Append(L"*");
    picker.as<::IInitializeWithWindow>()->Initialize(WindowHandle());

    const auto folder = co_await picker.PickSingleFolderAsync();
    if (!folder) {
      co_return;
    }
    outputDir_ = std::filesystem::path(folder.Path().c_str());
    OutputDirBox().Text(folder.Path());
    StatusInfoBar().IsOpen(false);
  } catch (const hresult_error& error) {
    ShowStatus(InfoBarSeverity::Error, error.message());
  }
}

winrt::fire_and_forget MainWindow::SampleRatioAsync() {
  auto lifetime = get_strong();
  const uint32_t generation = ++sampleGeneration_;
  const std::filesystem::path path = sourcePath_;
  const int level = static_cast<int>(ZstdLevelSlider().Value());
  if (path.empty()) {
    co_return;
  }

  auto uiContext = winrt::apartment_context();
  co_await winrt::resume_background();

  double ratio = sampleRatio_;
  try {
    std::ifstream input(path, std::ios::binary);
    if (input) {
      constexpr size_t kSampleBytes = 4u << 20;
      std::vector<uint8_t> sample(kSampleBytes);
      input.read(reinterpret_cast<char*>(sample.data()),
                 static_cast<std::streamsize>(sample.size()));
      const auto count = input.gcount();
      if (count > 0) {
        sample.resize(static_cast<size_t>(count));
        if (lzp::Compressor::ShouldSkipCompression(sample)) {
          ratio = 1.0;
        } else {
          const auto packed = lzp::Compressor::Compress(sample, level, 0);
          if (!packed.empty()) {
            ratio = static_cast<double>(packed.size()) /
                    static_cast<double>(sample.size());
            ratio = std::clamp(ratio, 0.02, 1.0);
          }
        }
      }
    }
  } catch (...) {
    // Keep the previous heuristic; estimation is best effort.
  }

  co_await uiContext;

  if (generation == sampleGeneration_.load()) {
    sampleRatio_ = ratio;
    UpdateEstimate();
  }
}

winrt::fire_and_forget MainWindow::OnStartCompress(
    IInspectable const&, RoutedEventArgs const&) {
  auto lifetime = get_strong();
  if (busy_) {
    co_return;
  }
  if (sourcePath_.empty()) {
    ShowStatus(InfoBarSeverity::Error, L"请先选择原始文件。");
    co_return;
  }
  if (outputDir_.empty()) {
    ShowStatus(InfoBarSeverity::Error, L"请先选择分片输出目录。");
    co_return;
  }

  std::error_code ec;
  if (!std::filesystem::is_regular_file(sourcePath_, ec) || ec) {
    ShowStatus(InfoBarSeverity::Error, L"原始文件不存在或无法访问。");
    co_return;
  }

  const int k = static_cast<int>(NumberOr(KBox(), 8));
  const int m = static_cast<int>(NumberOr(MBox(), 2));
  const int segmentMB = static_cast<int>(NumberOr(SegmentSizeBox(), 64));
  const int shardMB = static_cast<int>(NumberOr(ShardTargetBox(), 90));
  if (k < 1 || m < 0 || k + m > 255) {
    ShowStatus(InfoBarSeverity::Error,
               L"纠错参数无效：K ≥ 1，M ≥ 0，且 K + M ≤ 255。");
    co_return;
  }
  if (segmentMB < 1 || shardMB < 1 || shardMB > 100) {
    ShowStatus(InfoBarSeverity::Error,
               L"分段大小需 ≥ 1 MB，单片大小上限需在 1–100 MB 之间。");
    co_return;
  }

  lzp::EncodeOptions options;
  options.zstdLevel = static_cast<int>(ZstdLevelSlider().Value());
  options.segmentSizeMB = segmentMB;
  options.k = k;
  options.m = m;
  options.shardTargetMB = shardMB;
  options.fakeExtension = SelectedExtension(ExtensionCombo());
  options.compressWorkers = 0;
  options.cancelFlag = &cancel_;

  cancel_.store(false);
  SetBusy(true);
  ProgressBarControl().Value(0);
  StageText().Text(L"准备中…");
  StatusInfoBar().IsOpen(false);
  OpenOutputButton().IsEnabled(false);
  lastOutputDir_.clear();

  const std::filesystem::path source = sourcePath_;
  const std::filesystem::path outDir = outputDir_;
  const auto dispatcher = dispatcher_;
  auto self = get_strong();

  auto uiContext = winrt::apartment_context();
  co_await winrt::resume_background();

  std::exception_ptr failure;
  bool cancelled = false;
  try {
    lzp::Encode(
        source, outDir, options,
        [dispatcher, self](float progress, std::string stage) {
          dispatcher.TryEnqueue([self, progress, stage = std::move(stage)]() {
            const float mapped = StageWeighted(stage, progress);
            if (mapped > self->ProgressBarControl().Value()) {
              self->ProgressBarControl().Value(mapped);
            }
            self->StageText().Text(StageLabel(stage));
          });
        });
  } catch (...) {
    failure = std::current_exception();
    cancelled = cancel_.load();
  }

  co_await uiContext;

  busy_ = false;
  SetBusy(false);

  if (failure) {
    if (cancelled) {
      StageText().Text(L"已取消");
      ProgressBarControl().Value(0);
      ShowStatus(InfoBarSeverity::Warning,
                 L"压缩已取消。已写入的分片文件保留在输出目录中。");
    } else {
      std::string message = "unknown error";
      try {
        std::rethrow_exception(failure);
      } catch (const std::exception& exception) {
        message = exception.what();
      } catch (...) {
      }
      StageText().Text(L"失败");
      ShowStatus(InfoBarSeverity::Error, to_hstring(message));
    }
    co_return;
  }

  StageText().Text(L"完成");
  ProgressBarControl().Value(1.0);
  lastOutputDir_ = outDir;
  OpenOutputButton().IsEnabled(true);
  ShowStatus(InfoBarSeverity::Success, L"压缩完成，分片已写入输出目录。");
}

void MainWindow::OnCancelCompress(IInspectable const&, RoutedEventArgs const&) {
  if (!busy_) {
    return;
  }
  cancel_.store(true);
  CancelButton().IsEnabled(false);
  StageText().Text(L"正在取消…");
}

void MainWindow::OnOpenOutput(IInspectable const&, RoutedEventArgs const&) {
  if (lastOutputDir_.empty()) {
    return;
  }
  ShellExecuteW(nullptr, L"open", lastOutputDir_.c_str(), nullptr, nullptr,
                SW_SHOWNORMAL);
}

void MainWindow::OnZstdLevelChanged(
    IInspectable const&, Primitives::RangeBaseValueChangedEventArgs const& args) {
  if (!initialized_) {
    return;
  }
  const int level = static_cast<int>(std::lround(args.NewValue()));
  ZstdLevelText().Text(to_hstring(level));
  UpdateEstimate();
}

void MainWindow::OnSegmentSizeChanged(
    NumberBox const&, NumberBoxValueChangedEventArgs const&) {
  if (!initialized_) {
    return;
  }
  UpdateEstimate();
}

void MainWindow::OnKChanged(NumberBox const&,
                            NumberBoxValueChangedEventArgs const&) {
  if (!initialized_) {
    return;
  }
  UpdateEstimate();
}

void MainWindow::OnMChanged(NumberBox const&,
                            NumberBoxValueChangedEventArgs const&) {
  if (!initialized_) {
    return;
  }
  UpdateEstimate();
}

void MainWindow::OnShardTargetChanged(
    NumberBox const&, NumberBoxValueChangedEventArgs const&) {
  if (!initialized_) {
    return;
  }
  UpdateEstimate();
}

void MainWindow::OnExtensionChanged(
    IInspectable const&, SelectionChangedEventArgs const&) {
  if (!initialized_) {
    return;
  }
  UpdateEstimate();
}

void MainWindow::UpdateEstimate() {
  if (!initialized_ || !EstimateText()) {
    return;
  }
  if (sourcePath_.empty()) {
    EstimateText().Text(L"选择原始文件后显示预估。");
    return;
  }

  std::error_code ec;
  const uint64_t size = std::filesystem::file_size(sourcePath_, ec);
  if (ec) {
    EstimateText().Text(L"无法读取原始文件大小。");
    return;
  }
  if (size == 0) {
    EstimateText().Text(L"原始文件为空，ArkPack 无法压缩空文件。");
    return;
  }

  const int segmentMB =
      std::max(1, static_cast<int>(NumberOr(SegmentSizeBox(), 64)));
  const int shardMB = std::clamp(
      static_cast<int>(NumberOr(ShardTargetBox(), 90)), 1, 100);
  const int k = std::max(1, static_cast<int>(NumberOr(KBox(), 8)));
  const int m = std::max(0, static_cast<int>(NumberOr(MBox(), 2)));
  if (k + m > 255) {
    EstimateText().Text(L"K + M 不能超过 255，请调小 K 或 M。");
    return;
  }

  const uint64_t segmentBytes = static_cast<uint64_t>(segmentMB) * kMiB;
  const uint64_t segments = (size + segmentBytes - 1) / segmentBytes;
  if (segments > kMaxSegments) {
    EstimateText().Text(L"预计分段数超过 255，请增大“分段大小”。");
    return;
  }

  const uint64_t payloadLimit =
      static_cast<uint64_t>(shardMB) * kMiB - lzp::kHeaderSize -
      lzp::kTrailerSize;
  if (payloadLimit == 0) {
    EstimateText().Text(L"单片大小上限过小。");
    return;
  }

  uint64_t shardCount = 0;
  uint64_t totalBytes = 0;
  for (uint64_t index = 0; index < segments; ++index) {
    const uint64_t raw =
        std::min<uint64_t>(segmentBytes, size - index * segmentBytes);
    const uint64_t compressed = std::max<uint64_t>(
        1, static_cast<uint64_t>(static_cast<double>(raw) * sampleRatio_));

    const uint64_t stripeCapacity = payloadLimit * static_cast<uint64_t>(k);
    uint64_t stripes = compressed > stripeCapacity
                           ? (compressed + stripeCapacity - 1) / stripeCapacity
                           : 1;
    uint64_t blockSize =
        (compressed + stripes * static_cast<uint64_t>(k) - 1) /
        (stripes * static_cast<uint64_t>(k));
    if (blockSize == 0) {
      blockSize = 1;
    }
    blockSize = std::min<uint64_t>(blockSize, payloadLimit);

    const uint64_t dataBlocks = (compressed + blockSize - 1) / blockSize;
    stripes = (dataBlocks + static_cast<uint64_t>(k) - 1) /
              static_cast<uint64_t>(k);
    shardCount += stripes * static_cast<uint64_t>(k + m);
    totalBytes += stripes * static_cast<uint64_t>(k + m) *
                  (blockSize + lzp::kHeaderSize + lzp::kTrailerSize);
  }

  const double overhead =
      static_cast<double>(k + m) / static_cast<double>(k) - 1.0;

  std::wstring message = L"预计分片：" + std::to_wstring(shardCount) +
                         L" 个   ·   总大小：" +
                         std::wstring(FormatBytes(totalBytes).c_str()) +
                         L"   ·   冗余开销：" +
                         std::wstring(FormatPercent(overhead).c_str());
  message += L"\n共 " + std::to_wstring(segments) +
             L" 段，按采样压缩率 " +
             std::wstring(FormatPercent(sampleRatio_).c_str()) +
             L" 估算，实际大小以压缩结果为准。";
  EstimateText().Text(hstring(message));
}

void MainWindow::SetBusy(bool busy) {
  busy_ = busy;
  StartButton().IsEnabled(!busy);
  CancelButton().IsEnabled(busy);
  SourceBrowseButton().IsEnabled(!busy);
  OutputBrowseButton().IsEnabled(!busy);
  ZstdLevelSlider().IsEnabled(!busy);
  SegmentSizeBox().IsEnabled(!busy);
  KBox().IsEnabled(!busy);
  MBox().IsEnabled(!busy);
  ShardTargetBox().IsEnabled(!busy);
  ExtensionCombo().IsEnabled(!busy);
}

void MainWindow::ShowStatus(InfoBarSeverity severity,
                            hstring const& message) {
  StatusInfoBar().Severity(severity);
  StatusInfoBar().Message(message);
  StatusInfoBar().IsOpen(true);
}

}  // namespace winrt::ArkPack::implementation
