#pragma once
#include <functional>
#include <string>
class QWidget;
namespace cc::ui {
// Nonmodal fields and buttons for a Python add-in. Widgets live on the UI
// thread; callbacks are dispatched by the host to its script thread.
void showAddinForm(QWidget* parent, const std::string& spec,
                   std::function<void(const std::string&, const std::string&)> event);
}
