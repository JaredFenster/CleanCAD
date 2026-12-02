#pragma once
#include <functional>
#include <string>
namespace cc::ui {
class MainWindow;
void showRepairGuide(MainWindow* window, std::function<void(const std::string&)> edit);
}
