#pragma once

#include <atomic>
#include <cstdint>
#include <filesystem>

#include <winrt/Windows.Foundation.h>

#include "MainWindow.g.h"

namespace winrt::ArkPack::implementation {

struct MainWindow : MainWindowT<MainWindow> {
  MainWindow();

  // XAML event handlers.
  winrt::fire_and_forget OnBrowseSource(
      winrt::Windows::Foundation::IInspectable const& sender,
      winrt::Microsoft::UI::Xaml::RoutedEventArgs const& args);
  winrt::fire_and_forget OnBrowseOutput(
      winrt::Windows::Foundation::IInspectable const& sender,
      winrt::Microsoft::UI::Xaml::RoutedEventArgs const& args);
  winrt::fire_and_forget OnStartCompress(
      winrt::Windows::Foundation::IInspectable const& sender,
      winrt::Microsoft::UI::Xaml::RoutedEventArgs const& args);
  void OnCancelCompress(
      winrt::Windows::Foundation::IInspectable const& sender,
      winrt::Microsoft::UI::Xaml::RoutedEventArgs const& args);
  void OnOpenOutput(winrt::Windows::Foundation::IInspectable const& sender,
                    winrt::Microsoft::UI::Xaml::RoutedEventArgs const& args);

  void OnZstdLevelChanged(
      winrt::Windows::Foundation::IInspectable const& sender,
      winrt::Microsoft::UI::Xaml::Controls::Primitives::
          RangeBaseValueChangedEventArgs const& args);
  void OnSegmentSizeChanged(
      winrt::Microsoft::UI::Xaml::Controls::NumberBox const& sender,
      winrt::Microsoft::UI::Xaml::Controls::NumberBoxValueChangedEventArgs const&
          args);
  void OnKChanged(
      winrt::Microsoft::UI::Xaml::Controls::NumberBox const& sender,
      winrt::Microsoft::UI::Xaml::Controls::NumberBoxValueChangedEventArgs const&
          args);
  void OnMChanged(
      winrt::Microsoft::UI::Xaml::Controls::NumberBox const& sender,
      winrt::Microsoft::UI::Xaml::Controls::NumberBoxValueChangedEventArgs const&
          args);
  void OnShardTargetChanged(
      winrt::Microsoft::UI::Xaml::Controls::NumberBox const& sender,
      winrt::Microsoft::UI::Xaml::Controls::NumberBoxValueChangedEventArgs const&
          args);
  void OnExtensionChanged(
      winrt::Windows::Foundation::IInspectable const& sender,
      winrt::Microsoft::UI::Xaml::Controls::SelectionChangedEventArgs const&
          args);

 private:
  HWND WindowHandle();
  void UpdateEstimate();
  void SetBusy(bool busy);
  void ShowStatus(
      winrt::Microsoft::UI::Xaml::Controls::InfoBarSeverity severity,
      winrt::hstring const& message);
  // Samples the beginning of the source file to refine the compression ratio
  // used by the size estimate.
  winrt::fire_and_forget SampleRatioAsync();

  winrt::Microsoft::UI::Dispatching::DispatcherQueue dispatcher_{nullptr};
  std::atomic<bool> cancel_{false};
  std::atomic<uint32_t> sampleGeneration_{0};
  bool busy_ = false;
  bool initialized_ = false;
  double sampleRatio_ = 0.62;
  std::filesystem::path sourcePath_;
  std::filesystem::path outputDir_;
  std::filesystem::path lastOutputDir_;
};

}  // namespace winrt::ArkPack::implementation

namespace winrt::ArkPack::factory_implementation {

struct MainWindow : MainWindowT<MainWindow, implementation::MainWindow> {};

}  // namespace winrt::ArkPack::factory_implementation
