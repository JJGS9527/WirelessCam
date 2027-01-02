// Small modal dialogs drawn in the window's popup layer.
#pragma once

#include "ui/Controls.h"
#include "ui/TextEdit.h"
#include "ui/Window.h"

#include <functional>
#include <string>

namespace app {

void showShortcuts(ui::Window& window, bool screen = false);

struct InputDialogOptions {
  std::wstring title;
  std::wstring message;
  std::wstring placeholder;
  std::wstring initial;
  std::wstring okText = L"确定";
  std::wstring error;  // shown in red under the field
  bool digitsOnly = false;
  std::function<bool(wchar_t)> allowChar;  // characters that may be typed (overrides digitsOnly)
  size_t maxLength = 0;
};

// Shows a dialog with one text field. onOk gets the text and returns true to close the dialog;
// to keep it open it returns false and may set `error` (shown under the field).
void showInputDialog(ui::Window& window, InputDialogOptions options,
                     std::function<bool(const std::wstring& text, std::wstring& error)> onOk,
                     std::function<void()> onCancel = {});

}  // namespace app
