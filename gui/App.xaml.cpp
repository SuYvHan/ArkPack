#include "pch.h"

#include "App.xaml.h"
#include "MainWindow.xaml.h"

using namespace winrt;
using namespace Microsoft::UI::Xaml;

namespace winrt::ArkPack::implementation {

App::App() {
  InitializeComponent();

#if defined _DEBUG && !defined DISABLE_XAML_GENERATED_BREAK_ON_UNHANDLED_EXCEPTION
  UnhandledException([](IInspectable const&, UnhandledExceptionEventArgs const& args) {
    if (IsDebuggerPresent()) {
      auto message = args.Message();
      OutputDebugStringW(message.c_str());
      __debugbreak();
    }
  });
#endif
}

void App::OnLaunched(LaunchActivatedEventArgs const&) {
  window_ = make<MainWindow>();
  window_.Activate();
}

}  // namespace winrt::ArkPack::implementation
