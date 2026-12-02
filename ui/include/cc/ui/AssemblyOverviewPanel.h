#pragma once
#include <functional>
#include <string>
namespace cc::ui {
class MainWindow;
void showAssemblyOverview(MainWindow*, std::function<void(const std::string&)> open,
                          std::function<void()> references);
}
